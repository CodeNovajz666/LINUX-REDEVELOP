#include "novix.h"
#include "isr.h"
#include "syscall.h"
#include "task.h"
#include "sched.h"
#include "timer.h"
#include "keyboard.h"
#include "console.h"
#include "shell.h"
#include "smp.h"
#include "klog.h"
#include "elf.h"
#include "vfs.h"
#include "pmm.h"
#include "paging.h"
#include "mm.h"
#include "signal.h"
#include "pic.h"
#include "net.h"
#include "lib.h"

/* Syscall ABI (v0.3.0, x86_64): int 0x80 with rax = syscall number,
 * rdi/rsi/rdx = up to three arguments, result in rax. The kernel side
 * runs on the caller's page tables (the kernel low map is shared into
 * every user directory), so user pointers are dereferenced directly --
 * but only after validation (v1.0.1): every page a syscall will touch
 * must sit in a VMA of the caller granting the access performed (see
 * user_page_ok / user_span_ok below). Not-yet-resident pages still #PF
 * and resolve through isr.c's demand/COW path; a pointer NO VMA covers
 * would fault straight into the ring-0 panic path, so it is rejected
 * here instead. */

/* ---- syscall helpers ---- */

/* v1.0.1: can this task access `addr`'s page with the given direction?
 * VMA_R for a read, additionally VMA_W for a write. Resident-ness is
 * deliberately not required: a non-resident page faults and resolves
 * through the normal demand/COW path in isr.c. */
static int user_page_ok(struct task *t, uint64_t addr, int write) {
    struct vma *v = vma_find(t->mm, addr & ~(uint64_t)(PAGE_SIZE - 1));
    return v && (v->prot & VMA_R) && (!write || (v->prot & VMA_W));
}

/* every page of [buf, buf+len) must be VMA-covered (and writable when
 * write). The bounds are overflow-safe; len 0 touches nothing. */
static int user_span_ok(struct task *t, uint64_t buf, uint64_t len, int write) {
    if (!t || !t->mm) return 0;
    if (len > 65536) return 0;
    if (buf < USER_CODE_BASE || len > USER_STACK_TOP - buf) return 0;
    if (len == 0) return 1;
    uint64_t last = (buf + len - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    for (uint64_t page = buf & ~(uint64_t)(PAGE_SIZE - 1); ; page += PAGE_SIZE) {
        if (!user_page_ok(t, page, write)) return 0;
        if (page == last) return 1;
    }
}

/* copy a NUL-terminated string out of user memory, validating each new
 * page against the caller's VMA list before the first byte on it is read
 * (a string running off into an unmapped page is rejected, not faulted) */
static int copy_str_from_user(struct task *t, char *dst, uint64_t usrc, size_t max) {
    if (!t || !t->mm) return -1;
    if (usrc < USER_CODE_BASE || usrc >= USER_STACK_TOP) return -1;
    uint64_t page = 1;                  /* not a page base: forces check #1 */
    for (size_t i = 0; i < max - 1; i++) {
        uint64_t addr = usrc + i;
        if ((addr & ~(uint64_t)(PAGE_SIZE - 1)) != page) {
            page = addr & ~(uint64_t)(PAGE_SIZE - 1);
            if (!user_page_ok(t, page, 0)) return -1;
        }
        dst[i] = *(volatile char *)(uintptr_t)addr;
        if (!dst[i]) return 0;
    }
    dst[max - 1] = 0;
    return 0;
}

/* copy a NULL-terminated pointer vector (argv or envp) out of user memory.
 * Every string is NUL-scanned with per-page VMA validation and the
 * ARG_MAX_LEN cap; the count is capped at `max_slots`. The pointers are
 * kept AS USER POINTERS on success -- elf_load re-reads the strings on
 * this same CR3 (synchronously, before the space switch), so a validated
 * extent here makes those dereferences safe too. */
static int copy_vec_from_user(struct task *t, uint64_t uvec, int max_slots,
                              const char *kvec[], int *count_out) {
    if (!t || !t->mm) return -1;
    if (uvec < USER_CODE_BASE || uvec >= USER_STACK_TOP) return -1;
    int n = 0;
    for (;;) {
        if (n >= max_slots) return -1;
        if (!user_span_ok(t, uvec + 8u * (uint64_t)n, 8, 0)) return -1;
        uint64_t p = *(volatile uint64_t *)(uintptr_t)(uvec + 8u * (uint64_t)n);
        if (p == 0) break;                      /* the NULL terminator */
        if (p < USER_CODE_BASE || p >= USER_STACK_TOP) return -1;
        uint64_t page = 1;
        size_t len;
        for (len = 0; len < ARG_MAX_LEN; len++) {
            uint64_t addr = p + len;
            if ((addr & ~(uint64_t)(PAGE_SIZE - 1)) != page) {
                page = addr & ~(uint64_t)(PAGE_SIZE - 1);
                if (!user_page_ok(t, page, 0)) return -1;
            }
            if (!*(volatile char *)(uintptr_t)addr) break;
        }
        if (len == ARG_MAX_LEN) return -1;      /* unterminated: out of budget */
        kvec[n++] = (const char *)(uintptr_t)p;
    }
    *count_out = n;
    return 0;
}

static long sys_write(uint64_t fd, uint64_t buf, uint64_t len) {
    if (!user_span_ok(current_task(), buf, len, 0)) return -1;
    struct file *f = fd_get((int)fd);
    if (!f) return -1;
    return vfs_write(f, (const void *)(uintptr_t)buf, (uint32_t)len);
}

static long sys_read(uint64_t fd, uint64_t buf, uint64_t len) {
    if (!user_span_ok(current_task(), buf, len, 1)) return -1;
    struct file *f = fd_get((int)fd);
    if (!f) return -1;
    return vfs_read(f, (void *)(uintptr_t)buf, (uint32_t)len);
}

static long sys_open(uint64_t upath, uint64_t flags) {
    char path[80];
    if (copy_str_from_user(current_task(), path, upath, sizeof(path)) != 0) return -1;
    struct file *f = vfs_open(path, (uint16_t)flags);
    if (!f) return -1;
    int fd = fd_alloc();
    if (fd < 0) { vfs_close(f); return -1; }
    fd_install(fd, f);
    return fd;
}

static long sys_close(uint64_t fd) {
    struct file *f = fd_get((int)fd);
    if (!f) return -1;
    fd_close((int)fd);
    return 0;
}

static long sys_lseek(uint64_t fd, uint64_t off, uint64_t whence) {
    struct file *f = fd_get((int)fd);
    if (!f) return -1;
    return vfs_lseek(f, (int32_t)off, (int32_t)whence);
}

static long sys_stat(uint64_t upath, uint64_t ustat) {
    char path[80];
    struct task *cur = current_task();
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    if (!user_span_ok(cur, ustat, sizeof(struct stat), 1)) return -1;
    struct stat st;
    if (vfs_stat(path, &st) != 0) return -1;
    memcpy((void *)(uintptr_t)ustat, &st, sizeof(st));
    return 0;
}

static long sys_spawn(uint64_t uname, uint64_t uargv, uint64_t uargc) {
    struct task *cur = current_task();
    char name[64];
    if (copy_str_from_user(cur, name, uname, sizeof(name)) != 0) return -1;
    if (!name[0]) return -1;
    /* bare names resolve under /bin -- "hello" -> "/bin/hello" */
    char path[80];
    if (name[0] == '/') {
        strncpy(path, name, sizeof(path) - 1);
        path[sizeof(path) - 1] = 0;
    } else {
        strcpy(path, "/bin/");
        strncpy(path + 5, name, sizeof(path) - 6);
        path[sizeof(path) - 1] = 0;
    }
    /* v0.9.0: argv rides along (rsi = char** argv, rdx = argc; the pair
     * (0, 0) means "no arguments" and argv[0] defaults to the path) */
    struct task *t;
    if (uargv == 0) {
        if (uargc != 0) return -1;
        t = task_spawn_path(path);
    } else {
        const char *kargv[TASK_MAX_ARGV];
        int argc = 0;
        /* v1.1.5: the vector wire format is NULL-terminated everywhere */
        if (copy_vec_from_user(cur, uargv, TASK_MAX_ARGV, kargv, &argc) != 0)
            return -1;
        t = task_spawn_argv(path, kargv, argc);
    }
    return t ? t->pid : -1;
}

/* v1.1.5 ABI: rsi = NULL-terminated argv, rdx = NULL-terminated envp
 * (0 = empty environment). argc/envc are derived by the scan -- the
 * count-in-rdx form is retired (an envp and a count cannot share a
 * register, and Unix vectors terminate with NULL anyway). */
static long sys_exec(struct pt_regs *r, uint64_t upath, uint64_t uargv, uint64_t uenvp) {
    struct task *cur = current_task();
    /* v1.2.0: exec replaces the (mm, page_dir) pair -- a thread whose
     * address space is shared with siblings may not exec (the siblings'
     * CR3 would dangle). POSIX kills the other threads here; the teaching
     * kernel refuses instead and the caller sees -1. */
    if (cur->mm && cur->mm->refs > 1) return -1;
    char path[80];
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    if (!path[0]) return -1;
    /* bare names resolve under /bin, same rule as spawn */
    char full[96];
    if (path[0] == '/') {
        strncpy(full, path, sizeof(full) - 1);
        full[sizeof(full) - 1] = 0;
    } else {
        strcpy(full, "/bin/");
        strncpy(full + 5, path, sizeof(full) - 6);
        full[sizeof(full) - 1] = 0;
    }
    const char *kargv[TASK_MAX_ARGV];
    int argc = 0;
    if (uargv != 0 &&
        copy_vec_from_user(cur, uargv, TASK_MAX_ARGV, kargv, &argc) != 0)
        return -1;
    const char *kenvp[TASK_MAX_ENVP];
    int envc = 0;
    if (uenvp != 0 &&
        copy_vec_from_user(cur, uenvp, TASK_MAX_ENVP, kenvp, &envc) != 0)
        return -1;
    /* on success this never "returns": the frame is replaced and the
     * pending iretq enters the new image (rax ends up 0, harmless) */
    return task_exec(r, full, kargv, argc, kenvp, envc);
}

/* ---- v0.5.0: sbrk / signals / pipes ---- */

static long sys_sbrk(struct pt_regs *r) {
    (void)r;
    struct task *cur = current_task();
    if (!cur || !cur->is_user || !cur->brk || !cur->mm) return -1;
    long inc = (long)(int64_t)r->rdi;

    uint64_t old = cur->brk;
    uint64_t want = inc >= 0 ? old + (uint64_t)inc : old - (uint64_t)(-inc);
    if (want > USER_HEAP_LIMIT) return -1;
    if (want < USER_CODE_BASE) return -1;

    /* v0.6.0: brk moves only register/trim an anon VMA; the pages
     * themselves fault in on first touch (mm_brk_grow returns -1 as
     * uint64_t on failure -- checked via the cast) */
    if (want > old) {
        if (mm_brk_grow(cur, old, want) == (uint64_t)-1) return -1;
    } else if (want < old) {
        mm_brk_shrink(cur, old, want);
    }
    cur->brk = want;
    return (long)old;
}

/* anonymous mmap: the kernel picks the address (always page-aligned,
 * grown up from USER_HEAP_LIMIT); pages fault in zeroed. */
static long sys_mmap(struct pt_regs *r) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    uint64_t va = mm_mmap(cur, r->rdi);
    return va ? (long)va : -1;
}

static long sys_munmap(struct pt_regs *r) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    return mm_munmap(cur, r->rdi, r->rsi);
}

/* v1.0.1: generation is permission-checked at the boundary. Root may
 * signal anything; a mortal only tasks sharing its uid -- which also
 * keeps kernel threads and the idle tasks (both uid 0) out of mortal
 * reach. ESRCH and EPERM both return -1: the ABI has no errno. */
static long sys_kill(int pid, int sig) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (sig < SIG_MIN || sig > SIG_MAX) return -1;
    struct task *t = task_find(pid);
    if (!t) return -1;
    if (cur->uid != 0 && t->uid != cur->uid) return -1;
    return signal_send(t, sig);
}

/* v1.2.0 clone(2): threads. rdi = flags (CLONE_VM required, any other bit
 * rejected -- the teaching scope), rsi = usp (stack the ulib trampoline
 * prepared; the child iretqs straight onto it). Returns the child's tid in
 * the parent; the child's own frame carries rax = 0. The 16 bytes the
 * trampoline touches ([usp]=fn, [usp+8]=arg, the call's push at usp+8)
 * must be writable now; fn's own frames fault in below like any stack. */
static long sys_clone(struct pt_regs *r) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if ((r->rdi & ~(uint64_t)CLONE_VM) != 0 || !(r->rdi & CLONE_VM)) return -1;
    if (!r->rsi || !user_span_ok(cur, r->rsi, 16, 1)) return -1;
    struct task *t = task_clone(r, r->rdi, r->rsi);
    return t ? t->pid : -1;
}

/* v1.2.0 setpgid(2), teaching scope: a task may join/make a group for
 * itself or for one of its own children; the new group is either the
 * target's own pid (new group) or an existing live group. The exec'd-child
 * EACCES rule is not tracked -- every osh child execs immediately, and the
 * double-call (parent + child both setpgid) closes the classic race. */
static long sys_setpgid(uint64_t upid, uint64_t upgid) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    int pid = (int)(int32_t)upid, pgid = (int)(int32_t)upgid;
    if (pid < 0 || pgid < 0) return -1;

    irq_flags_t f;
    spin_lock_irqsave(&sched_lock, &f);
    struct task *target = pid == 0 ? cur : task_find(pid);
    if (!target || !target->is_user ||
        (target != cur && target->ppid != cur->pid)) {
        spin_unlock_irqrestore(&sched_lock, f);
        return -1;
    }
    int npg = pgid ? pgid : target->pid;
    if (npg != target->pid) {
        struct task *g = task_find(npg);        /* join an existing group */
        if (!g || g->pgid != npg) {
            spin_unlock_irqrestore(&sched_lock, f);
            return -1;
        }
    }
    target->pgid = npg;
    spin_unlock_irqrestore(&sched_lock, f);
    return 0;
}

static long sys_getpgrp(void) {
    struct task *cur = current_task();
    return cur ? cur->pgid : -1;
}

static long sys_sigaction(int sig, uint64_t handler, uint64_t restorer) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (sig < SIG_MIN || sig > SIG_MAX || sig == SIGKILL) return -1;
    if (handler && (handler < USER_CODE_BASE || handler >= USER_STACK_TOP))
        return -1;
    if (restorer < USER_CODE_BASE || restorer >= USER_STACK_TOP)
        return -1;
    cur->sighandlers[sig] = handler;         /* 0 restores the default */
    if (handler) cur->sigrestorer = restorer;
    return 0;
}

/* sigprocmask(2) teaching scale: a u32 bitmask, SIGKILL forced off.
 * Either pointer may be null. Unblocking a pending signal delivers it on
 * the way out of this very syscall (the interrupt return path checks
 * sigpending & ~sigblocked). */
static long sys_sigprocmask(uint64_t how, uint64_t uset, uint64_t uold) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK) return -1;

    uint32_t old = cur->sigblocked;
    if (uset) {
        if (!user_span_ok(cur, uset, 4, 0)) return -1;
        uint32_t set = *(volatile uint32_t *)(uintptr_t)uset;
        if (how == SIG_BLOCK)      cur->sigblocked |= set;
        else if (how == SIG_UNBLOCK) cur->sigblocked &= ~set;
        else                       cur->sigblocked = set;
        cur->sigblocked &= ~(1u << (SIGKILL - 1));   /* SIGKILL: unblockable */
    }
    if (uold) {
        if (!user_span_ok(cur, uold, 4, 1)) return -1;
        *(volatile uint32_t *)(uintptr_t)uold = old;
    }
    return 0;
}

/* the handler returned into the user-space trampoline, which invoked this
 * syscall; the saved frame starts exactly at the trampoline's rsp (the
 * handler's `ret` already consumed the 8-byte return address) */
static long sys_sigreturn(struct pt_regs *r) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    uint64_t uframe = r->rsp;
    uint64_t stack_bot = USER_STACK_TOP - USER_STACK_PAGES * PAGE_SIZE;
    if (uframe < stack_bot || uframe + sizeof(struct pt_regs) > USER_STACK_TOP)
        return -1;
    if (!user_span_ok(cur, uframe, sizeof(struct pt_regs), 0)) return -1;

    struct pt_regs saved;
    memcpy(&saved, (const void *)(uintptr_t)uframe, sizeof(saved));
    /* Security: the frame is user-writable, so it must never be trusted to
     * describe a ring-0 continuation.  Only a genuine ring-3 frame is
     * accepted; a forged cs=SEL_KCODE would turn iretq into a privilege
     * escalation. */
    if (saved.cs != SEL_UCODE || saved.ss != SEL_UDATA) return -1;
    if (saved.rip < USER_CODE_BASE || saved.rip >= USER_STACK_TOP) return -1;
    if (saved.rsp < USER_CODE_BASE || saved.rsp >= USER_STACK_TOP) return -1;
    /* strip IOPL/NT/VM/RF/TF; bit 1 is architecturally always set */
    saved.rflags &= ~(0x3000ull | 0x4000ull | 0x10000ull | 0x20000ull | 0x100ull);
    saved.rflags |= 0x2ull;
    memcpy(r, &saved, sizeof(*r));
    /* dispatch overwrites rax with our return value: hand back the saved
     * rax so the interrupted syscall's result survives the signal */
    return (long)saved.rax;
}

static long sys_pipe(uint64_t ufd) {
    if (!user_span_ok(current_task(), ufd, sizeof(int) * 2, 1)) return -1;
    int fds[2];
    if (pipe_create(&fds[0], &fds[1]) != 0) return -1;
    memcpy((void *)(uintptr_t)ufd, fds, sizeof(fds));
    return 0;
}

/* ---- v0.9.0: users, working directory, terminal, power ---- */

static long sys_getuid(void) {
    struct task *cur = current_task();
    return cur ? cur->uid : 0;
}

static long sys_getruid(void) {
    struct task *cur = current_task();
    return cur ? cur->ruid : 0;
}

static long sys_getgid(void) {
    struct task *cur = current_task();
    return cur ? cur->gid : 0;
}

/* setuid(2), POSIX-shaped (v1.1.7): root sets real AND effective; a
 * mortal may only pick one of its current pair (the drop-back after a
 * SUID binary is the interesting case -- passwd could disarm itself).
 * login drops privilege through this call, never raises it. */
static long sys_setuid(uint64_t uid) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (uid > 0xFFFFull) return -1;      /* no 16-bit truncation aliasing */
    uint16_t u = (uint16_t)uid;
    if (cur->uid == 0) {
        cur->uid = cur->ruid = u;
        return 0;
    }
    if (u != cur->uid && u != cur->ruid) return -1;
    cur->uid = u;
    return 0;
}

/* setgid(2): the egid twin of setuid (root sets both, mortal picks from
 * its own pair). */
static long sys_setgid(uint64_t gid) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (gid > 0xFFFFull) return -1;      /* no 16-bit truncation aliasing */
    uint16_t g = (uint16_t)gid;
    if (cur->uid == 0) {
        cur->gid = cur->rgid = g;
        return 0;
    }
    if (g != cur->gid && g != cur->rgid) return -1;
    cur->gid = g;
    return 0;
}

/* v1.1.7 setreuid(ruid, euid): -1 leaves a side unchanged. Root may set
 * anything; a mortal may only choose values already in its (ruid, euid)
 * pair -- enough to swap privileges down and (for a root-real process)
 * back up, never to gain new ones. */
static long sys_setreuid(uint64_t ruid, uint64_t euid) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    int64_t r = (int64_t)ruid, e = (int64_t)euid;
    if (r != -1 && (r < 0 || r > 0xFFFF)) return -1;
    if (e != -1 && (e < 0 || e > 0xFFFF)) return -1;
    if (r != -1) {
        uint16_t v = (uint16_t)r;
        if (cur->uid != 0 && v != cur->ruid && v != cur->uid) return -1;
        cur->ruid = v;
    }
    if (e != -1) {
        uint16_t v = (uint16_t)e;
        if (cur->uid != 0 && v != cur->ruid && v != cur->uid) return -1;
        cur->uid = v;
    }
    return 0;
}

static long sys_setregid(uint64_t rgid, uint64_t egid) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    int64_t r = (int64_t)rgid, e = (int64_t)egid;
    if (r != -1 && (r < 0 || r > 0xFFFF)) return -1;
    if (e != -1 && (e < 0 || e > 0xFFFF)) return -1;
    if (r != -1) {
        uint16_t v = (uint16_t)r;
        if (cur->uid != 0 && v != cur->rgid && v != cur->gid) return -1;
        cur->rgid = v;
    }
    if (e != -1) {
        uint16_t v = (uint16_t)e;
        if (cur->uid != 0 && v != cur->rgid && v != cur->gid) return -1;
        cur->gid = v;
    }
    return 0;
}

/* v1.1.7 access(2): "could the REAL me do this?" -- the permission
 * decision with ruid/rgid instead of the effective pair, exactly the
 * question a SUID binary asks before trusting its caller. */
static long sys_access(uint64_t upath, uint64_t mode) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (mode > 7) return -1;
    char path[80];
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    struct inode *ino = namei(path);
    if (!ino) return -1;
    return vfs_permitted_ids(ino, (uint16_t)mode, cur->ruid, cur->rgid) ? 0 : -1;
}

static long sys_chdir(uint64_t upath) {
    char path[80];
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    char canon[TASK_CWD_LEN];
    if (vfs_canonicalize(cur->cwd, path, canon, sizeof(canon)) != 0) return -1;
    struct inode *ino = namei(canon);       /* the walk already gates on X */
    if (!ino || (ino->mode & S_IFMT) != S_IFDIR) return -1;
    if (!vfs_permitted(ino, VFS_PERM_X)) return -1;
    strcpy(cur->cwd, canon);
    return 0;
}

static long sys_getcwd(uint64_t ubuf, uint64_t len) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (len < 2 || !user_span_ok(cur, ubuf, len, 1)) return -1;
    size_t n = strlen(cur->cwd);
    if (n + 1 > (size_t)len) return -1;
    memcpy((void *)(uintptr_t)ubuf, cur->cwd, n + 1);
    return (long)n;
}

/* TCGETS/TCSETS subset over stdio: one flag word, bit TC_ECHO. The echo
 * state lives in the console device, shared by every reader -- a single
 * tty is the documented v0.9.0 scope. TCCLEAR (v1.1.0) wipes the screen
 * and homes the cursor for the /bin/clear program; it carries no flags. */
static long sys_ioctl(uint64_t fd, uint64_t req, uint64_t uflags) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (fd > 2) return -1;
    struct file *f = fd_get((int)fd);
    if (!f || !f->inode || (f->inode->mode & S_IFMT) != S_IFCHR) return -1;
    if (req == TCCLEAR) {
        console_clear();
        return 0;
    }
    /* v1.2.0: the console's foreground process group -- osh registers the
     * running job's group here; the keyboard input layer routes Ctrl-C to
     * it as SIGINT (and only to it). TCGETPGRP answers through the return
     * value; TCSETPGRP carries the pgid in the third argument. */
    if (req == TCSETPGRP) {
        if ((int64_t)uflags <= 0) return -1;
        keyboard_set_fg_pgid((int)(int32_t)uflags);
        return 0;
    }
    if (req == TCGETPGRP) return keyboard_fg_pgid();
    if (!user_span_ok(cur, uflags, 2, 1)) return -1;
    uint16_t *fl = (uint16_t *)(uintptr_t)uflags;
    if (req == TCGETS) {
        *fl = console_echo_enabled() ? TC_ECHO : 0;
        return 0;
    }
    if (req == TCSETS) {
        console_set_echo((*fl & TC_ECHO) != 0);
        return 0;
    }
    return -1;
}

static long sys_mkdir(uint64_t upath) {
    char path[80];
    if (copy_str_from_user(current_task(), path, upath, sizeof(path)) != 0) return -1;
    return vfs_mkdir(path);               /* parent W checked inside */
}

/* ---- v1.0.0: osh scripting plumbing ---- */

/* dup2(2): the new fd joins the caller's old open-file description (shared
 * offset, like fork's inherited fds). osh's children get their stdin/stdout
 * wired to pipes and files through exactly this call -- fd_close on the
 * target first is the implicit-close dup2(2) semantics. */
static long sys_dup2(uint64_t oldfd, uint64_t newfd) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (oldfd >= TASK_MAX_FD || newfd >= TASK_MAX_FD) return -1;
    struct file *f = fd_get((int)oldfd);
    if (!f) return -1;
    if (oldfd == newfd) return (long)newfd;
    if (cur->fd[newfd]) fd_close((int)newfd);
    cur->fd[newfd] = f;
    __atomic_fetch_add(&f->f_count, 1, __ATOMIC_ACQ_REL);
    return (long)newfd;
}

/* chown(2): root only. FAT stores no ownership, so this edits the inode
 * cache (what the permission checks read) -- documented teaching scope. */
static long sys_chown(uint64_t upath, uint64_t uid, uint64_t gid) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user || cur->uid != 0) return -1;
    char path[80];
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    struct inode *ino = namei(path);
    if (!ino) return -1;
    ino->uid = (uint16_t)uid;
    ino->gid = (uint16_t)gid;
    return 0;
}

/* ---- v1.0.0: osh debug reports ---- */

/* The kernel debug shell's ps/cpus/mem, exposed read-only to osh. The
 * reports stream through a user-buffer sink: the kernel low map is shared
 * into every user directory, so the emit path writes user memory directly
 * (the same trust model as sys_pipe's copy-out). Bytes past cap are
 * dropped; the return is the byte count actually stored. */
struct user_emit {
    char  *ubuf;
    size_t cap;                    /* bytes still writable */
    size_t n;                      /* bytes stored */
};

static void emit_user(const char *s, int len, void *ctx) {
    struct user_emit *u = ctx;
    for (int i = 0; i < len && u->n < u->cap; i++)
        u->ubuf[u->n++] = s[i];
}

/* shared guard: len 0 gives the caller nothing to read */
static long sys_report_prep(uint64_t ubuf, uint64_t len, struct user_emit *u) {
    if (len == 0 || len > 0x10000 || !user_span_ok(current_task(), ubuf, len, 1))
        return -1;
    u->ubuf = (char *)(uintptr_t)ubuf;
    u->cap = len;
    u->n = 0;
    return 0;
}

static long sys_ps(uint64_t ubuf, uint64_t len) {
    struct user_emit u;
    if (sys_report_prep(ubuf, len, &u) != 0) return -1;
    task_report_table(emit_user, &u);
    return (long)u.n;
}

static long sys_cpus(uint64_t ubuf, uint64_t len) {
    struct user_emit u;
    if (sys_report_prep(ubuf, len, &u) != 0) return -1;
    smp_report_cpus(emit_user, &u);
    return (long)u.n;
}

static long sys_meminfo(uint64_t ubuf, uint64_t len, uint64_t verbose) {
    struct user_emit u;
    if (sys_report_prep(ubuf, len, &u) != 0) return -1;
    shell_report_mem(emit_user, &u, verbose != 0);
    return (long)u.n;
}

/* ---- v1.1.0: user-space toolbox (ls/rm/date plumbing) ---- */

/* getdents: stream the shell_report_dir listing of `path` into the caller's
 * buffer. Unix semantics: listing a directory needs read permission on it,
 * checked here at the boundary (the kernel debug shell runs as root and its
 * cmd_ls path never comes through here). Truncates like the other reports. */
static long sys_getdents(uint64_t upath, uint64_t ubuf, uint64_t len) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    char path[80];
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    struct inode *ino = namei(path);
    if (!ino || (ino->mode & S_IFMT) != S_IFDIR) return -1;
    if (!vfs_permitted(ino, VFS_PERM_R)) return -1;
    struct user_emit u;
    if (sys_report_prep(ubuf, len, &u) != 0) return -1;
    shell_report_dir(emit_user, &u, path);
    return (long)u.n;
}

/* unlink(2): remove a file (directories are refused by the VFS). The
 * parent-directory W permission check lives inside vfs_unlink. */
static long sys_unlink(uint64_t upath) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    char path[80];
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    return vfs_unlink(path);
}

/* v1.1.2 rename(2): the inode survives (mv's fast path); both parents'
 * W+X checks live inside vfs_rename. */
static long sys_rename(uint64_t uold, uint64_t unew) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    char oldp[80], newp[80];
    if (copy_str_from_user(cur, oldp, uold, sizeof(oldp)) != 0) return -1;
    if (copy_str_from_user(cur, newp, unew, sizeof(newp)) != 0) return -1;
    return vfs_rename(oldp, newp);
}

/* v1.1.2 rmdir(2): empty directories only (rm keeps refusing dirs). */
static long sys_rmdir(uint64_t upath) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    char path[80];
    if (copy_str_from_user(cur, path, upath, sizeof(path)) != 0) return -1;
    return vfs_rmdir(path);
}

/* ---- v1.3.0: network (UDP sockets + ping) ---- */

/* The five-argument calls ride rdi/rsi/rdx/r10/r8 (System V order, with
 * rcx -- clobbered by int 0x80 -- skipped). Every user pointer is VMA-
 * validated here before net.c dereferences it, same contract as the
 * other syscalls. A socket is an ordinary fd; close(2) releases it. */
static long sys_socket(uint64_t domain, uint64_t type, uint64_t proto) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    return net_sys_socket(domain, type, proto);
}

static long sys_bind(uint64_t fd, uint64_t port) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    return net_sys_bind((int)(int32_t)fd, port);
}

static long sys_sendto(struct pt_regs *r) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (r->rdx > NET_UDP_MAX) return -1;
    if (!user_span_ok(cur, r->rsi, r->rdx, 0)) return -1;
    if (r->r8 < 8 || !user_span_ok(cur, r->r10, 8, 0)) return -1;
    return net_sys_sendto((int)(int32_t)r->rdi, (const void *)(uintptr_t)r->rsi,
                          r->rdx, r->r10, r->r8);
}

static long sys_recvfrom(struct pt_regs *r) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (r->rdx > NET_UDP_MAX) return -1;
    if (!user_span_ok(cur, r->rsi, r->rdx, 1)) return -1;
    if (r->r8 && (r->r8 < 8 || !user_span_ok(cur, r->r10, 8, 1))) return -1;
    return net_sys_recvfrom((int)(int32_t)r->rdi, (void *)(uintptr_t)r->rsi,
                            r->rdx, r->r10, r->r8);
}

static long sys_ping(uint64_t ip, uint64_t timeout_ms) {
    struct task *cur = current_task();
    if (!cur || !cur->is_user) return -1;
    if (ip == 0 || ip > 0xFFFFFFFFull) return -1;
    if (timeout_ms == 0 || timeout_ms > 10000) return -1;   /* cap: 10 s */
    return net_sys_ping(ip, timeout_ms);
}

/* datetime: the RTC wall clock, pre-formatted by the shared builder the
 * kernel debug shell's `date` uses. -1 when the RTC is not sane. */
static long sys_datetime(uint64_t ubuf, uint64_t len) {
    struct user_emit u;
    if (sys_report_prep(ubuf, len, &u) != 0) return -1;
    if (shell_report_date(emit_user, &u) != 0) return -1;
    return (long)u.n;
}

void syscall_dispatch(struct pt_regs *r) {
    struct task *cur = current_task();
    long ret;
    switch (r->rax) {
    case SYS_EXIT:
        task_exit((int)(int32_t)r->rdi);
        /* task_exit never returns */
        ret = 0;
        break;
    case SYS_WRITE:
        ret = sys_write(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_GETPID:
        ret = cur ? cur->pid : -1;
        break;
    case SYS_YIELD:
        ret = 0;
        sched_kick();
        break;
    case SYS_SLEEP:
        ret = 0;
        if (cur) {
            task_sleep_until(cur, timer_ticks() + r->rdi * TICK_HZ / 1000 + 1);
            sched_kick();
        }
        break;
    case SYS_SPAWN:
        ret = sys_spawn(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_FORK:
        ret = -1;
        {
            struct task *child = task_fork(r);
            if (child) ret = child->pid;        /* parent: child pid */
                                                /* child frame already has rax=0 */
        }
        break;
    case SYS_EXEC:
        ret = sys_exec(r, r->rdi, r->rsi, r->rdx);
        break;
    case SYS_FREEPAGES:
        ret = (long)pmm_free_pages();
        break;
    case SYS_WAITPID: {
        /* v1.0.1: POSIX shape -- the exit status travels out through the
         * user pointer in rdx, the return value is the reaped child's pid
         * (0 = WNOHANG with nothing reaped, -1 = no such child). The old
         * status-as-return-value ABI made WNOHANG ambiguous: "child
         * alive" and "exited 0" were both 0. */
        struct task *cur = current_task();
        int st = 0;
        uint64_t ust = r->rdx;
        if (ust && !user_span_ok(cur, ust, sizeof(int), 1)) { ret = -1; break; }
        ret = task_waitpid((int)(int32_t)r->rdi, (int)(int32_t)r->rsi,
                           ust ? &st : NULL);
        if (ret > 0 && ust)
            *(volatile int *)(uintptr_t)ust = st;
        break;
    }
    case SYS_SBRK:
        ret = sys_sbrk(r);
        break;
    case SYS_KILL:
        ret = sys_kill((int)(int32_t)r->rdi, (int)(int32_t)r->rsi);
        break;
    case SYS_SIGACTION:
        ret = sys_sigaction((int)(int32_t)r->rdi, r->rsi, r->rdx);
        break;
    case SYS_SIGRETURN:
        ret = sys_sigreturn(r);
        break;
    case SYS_PIPE:
        ret = sys_pipe(r->rdi);
        break;
    case SYS_SIGPROCMASK:
        ret = sys_sigprocmask(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_MMAP:                              /* v0.6.0 */
        ret = sys_mmap(r);
        break;
    case SYS_MUNMAP:
        ret = sys_munmap(r);
        break;
    case SYS_GETCHAR:
        ret = keyboard_getchar();
        break;
    case SYS_SET_POLICY:
        if ((int64_t)r->rdi >= 0 && r->rdi < SCHED_POLICY_COUNT) {
            sched_set_policy((sched_policy_t)r->rdi);
            ret = 0;
        } else {
            ret = -1;
        }
        break;
    case SYS_UPTIME:
        ret = (long)timer_uptime_ms();
        break;
    case SYS_OPEN:
        ret = sys_open(r->rdi, r->rsi);
        break;
    case SYS_READ:
        ret = sys_read(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_CLOSE:
        ret = sys_close(r->rdi);
        break;
    case SYS_LSEEK:
        ret = sys_lseek(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_STAT:
        ret = sys_stat(r->rdi, r->rsi);
        break;
    case SYS_GETUID:                             /* v0.9.0 */
        ret = sys_getuid();
        break;
    case SYS_GETRUID:
        ret = sys_getruid();
        break;
    case SYS_GETGID:
        ret = sys_getgid();
        break;
    case SYS_SETUID:
        ret = sys_setuid(r->rdi);
        break;
    case SYS_SETGID:
        ret = sys_setgid(r->rdi);
        break;
    case SYS_CHDIR:
        ret = sys_chdir(r->rdi);
        break;
    case SYS_GETCWD:
        ret = sys_getcwd(r->rdi, r->rsi);
        break;
    case SYS_IOCTL:
        ret = sys_ioctl(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_MKDIR:
        ret = sys_mkdir(r->rdi);
        break;
    case SYS_CHOWN:
        ret = sys_chown(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_DUP2:
        ret = sys_dup2(r->rdi, r->rsi);
        break;
    case SYS_PS:
        ret = sys_ps(r->rdi, r->rsi);
        break;
    case SYS_CPUS:
        ret = sys_cpus(r->rdi, r->rsi);
        break;
    case SYS_MEMINFO:
        ret = sys_meminfo(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_GETDENTS:
        ret = sys_getdents(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_UNLINK:
        ret = sys_unlink(r->rdi);
        break;
    case SYS_RENAME:                              /* v1.1.2 */
        ret = sys_rename(r->rdi, r->rsi);
        break;
    case SYS_RMDIR:
        ret = sys_rmdir(r->rdi);
        break;
    case SYS_SETREUID:                            /* v1.1.7 */
        ret = sys_setreuid(r->rdi, r->rsi);
        break;
    case SYS_SETREGID:
        ret = sys_setregid(r->rdi, r->rsi);
        break;
    case SYS_ACCESS:
        ret = sys_access(r->rdi, r->rsi);
        break;
    case SYS_DATETIME:
        ret = sys_datetime(r->rdi, r->rsi);
        break;
    case SYS_CLONE:                               /* v1.2.0 */
        ret = sys_clone(r);
        break;
    case SYS_SETPGID:
        ret = sys_setpgid(r->rdi, r->rsi);
        break;
    case SYS_GETPGRP:
        ret = sys_getpgrp();
        break;
    case SYS_SOCKET:                              /* v1.3.0 */
        ret = sys_socket(r->rdi, r->rsi, r->rdx);
        break;
    case SYS_BIND:
        ret = sys_bind(r->rdi, r->rsi);
        break;
    case SYS_SENDTO:
        ret = sys_sendto(r);
        break;
    case SYS_RECVFROM:
        ret = sys_recvfrom(r);
        break;
    case SYS_PING:
        ret = sys_ping(r->rdi, r->rsi);
        break;
    case SYS_POWEROFF:
        kprintf("poweroff: requested by pid %d (%s)\n",
                cur ? cur->pid : -1, cur ? cur->name : "?");
        qemu_exit(0);
        ret = 0;                                  /* never reached under QEMU */
        break;
    default:
        ret = -1;
        break;
    }
    r->rax = (uint64_t)ret;
}
