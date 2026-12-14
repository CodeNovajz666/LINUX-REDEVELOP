#!/usr/bin/env python3
"""
Novix build orchestration.

Toolchain discovery: zig cc (clang+lld) as x86_64 cross compiler, rustc for
the Rust module (paging.rs), QEMU to run. Works on Windows/Linux/macOS.

  python build.py            build kernel + user programs (keep the interactive disk)
  python build.py image      rebuild the interactive FAT disk too (wipes accounts)
  python build.py run        build, then boot QEMU (milestone C gate, then exit)
  python build.py test       build, boot headless, verify the serial markers
  python build.py verify     run the full gate matrix: test 2CPU, test 1CPU, shell
  python build.py clean      remove build artifacts (keeps the interactive disk)

Both `run` and `test` accept `-smp N` (default 2, v0.7.0): how many CPUs
QEMU exposes. `-smp 1` is the single-core regression configuration.

v1.2.1 disk isolation: `test` and `tools/test_shell.py` use their own
throw-away images (build/test-hd.img, build/shell-hd.img); build/run never
overwrite the interactive build/novix-hd.img unless it is missing or
`image` was requested explicitly.

v0.3.0 milestone C (see ROADMAP.md): the kernel is C + Rust -- paging.rs is
compiled as a no_std staticlib and linked with the C objects; user programs
are ELF64 and packed into the ramfs image embedded in the kernel binary.
"""
import os, sys, subprocess, shutil, struct

ROOT = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(ROOT, 'build')
INTERACTIVE_IMG = os.path.join(BUILD, 'novix-hd.img')   # user data lives here
TEST_IMG = os.path.join(BUILD, 'test-hd.img')           # throw-away, kernel gate
SHELL_IMG = os.path.join(BUILD, 'shell-hd.img')         # throw-away, shell gate

# keep zig's global cache/tmp inside the project so builds are self-contained
os.environ.setdefault('ZIG_GLOBAL_CACHE_DIR', os.path.join(BUILD, 'zig-cache'))

# ---------- toolchain discovery ----------

def find_zig():
    env = os.environ.get('ZIG')
    if env:
        return env
    cand = os.path.join(ROOT, '..', 'tools',
                        'zig-x86_64-windows-0.16.0', 'zig.exe')
    if os.path.exists(cand):
        return cand
    which = shutil.which('zig')
    if which:
        return which
    sys.exit('zig not found: set ZIG=<path to zig.exe> or install from https://ziglang.org')

def find_qemu():
    env = os.environ.get('QEMU')
    if env:
        return env
    which = shutil.which('qemu-system-x86_64')
    if which:
        return which
    pkg = os.path.join(ROOT, '..', 'tools', 'qemu-pkg', 'qemu-system-x86_64.exe')
    if os.path.exists(pkg):
        return pkg
    pkg2 = os.path.join(ROOT, '..', 'tools', 'qemu-pkg', 'qemu-system-x86_64w.exe')
    if os.path.exists(pkg2):
        return pkg2
    sys.exit('qemu-system-x86_64 not found: set QEMU=<path> or install QEMU')

def find_rustc():
    env = os.environ.get('RUSTC')
    if env:
        return env
    which = shutil.which('rustc')
    if which:
        return which
    sys.exit('rustc not found: set RUSTC=<path> or install the Rust toolchain '
             '(rustup target add x86_64-unknown-none)')

ZIG = QEMU = RUSTC = None

def ensure_tools(qemu=False):
    """Lazy tool discovery: `clean` and packaging an existing ISO must not
    require zig/rustc/QEMU to be installed (v1.2.1)."""
    global ZIG, QEMU, RUSTC
    if ZIG is None:
        ZIG = find_zig()
    if RUSTC is None:
        RUSTC = find_rustc()
    if qemu and QEMU is None:
        QEMU = find_qemu()

# ---------- compile helpers ----------

BASE_FLAGS = [
    '-target', 'x86_64-freestanding',
    '-ffreestanding', '-fno-pic', '-fno-pie', '-fno-stack-protector',
    '-fno-builtin', '-fno-asynchronous-unwind-tables',
    '-mno-red-zone',
    '-mno-sse', '-mno-sse2', '-mno-sse3', '-mno-ssse3',
    '-mno-sse4.1', '-mno-sse4.2', '-mno-avx', '-mno-avx2',
    '-mno-mmx', '-mno-80387',
    '-Wall', '-Wextra', '-O2',
]

if os.environ.get('SCHED_TRACE'):
    BASE_FLAGS += ['-DSCHED_TRACE']

KERNEL_INC = os.path.join(ROOT, 'kernel', 'include')

KERNEL_SOURCES = [
    'boot.S', 'kmain.c', 'console.c', 'klog.c', 'lib.c', 'kpanic.c',
    'gdt.c', 'gdt_flush.S', 'idt.c', 'isr.S', 'isr.c',
    'pic.c', 'timer.c', 'pmm.c', 'heap.c', 'keyboard.c',
    # milestone C: tasks + syscalls + ELF64 + fs stack (paging lives in paging.rs)
    'elf.c', 'task.c', 'sched.c', 'syscall.c', 'ktest.c',
    'fs/vfs.c', 'fs/ramfs.c', 'fs/devfs.c', 'fs/namei.c',
    # milestone E: interactive shell (runs in the init task)
    'shell.c',
    # v0.5.0: signal delivery + pipes
    'signal.c', 'fs/pipe.c',
    # v0.6.0: per-process VMA list + demand paging + swap/kswapd
    'mm/vma.c', 'mm/swap.c',
    # v0.7.0: SMP -- per-CPU state, APIC (LAPIC+IOAPIC), MP table,
    # AP trampoline and IPIs
    'percpu.c', 'smp/mp.c', 'smp/apic.c', 'smp/smp.c', 'smp/trampoline.S',
    # v0.8.0: driver model, ATA PIO, RTC, FAT32 on the boot disk
    'drivers/driver.c', 'drivers/ata.c', 'drivers/rtc.c', 'fs/fat32.c',
    'fs/procfs.c',
    # v0.9.0: password hashing for the login world
    'sha256.c',
    # v1.3.0: PCI scan + e1000 + ARP/IPv4/ICMP/UDP + UDP sockets
    'net/net.c',
]

USER_PROGRAMS = ['hello', 'spawner', 'fault_div', 'fault_segv', 'stackovf', 'filetest',
                 'forker', 'forkacct', 'execer',
                 'malloctest', 'sigtest', 'masktest', 'pipetest',
                 'memhog',
                 # v0.9.0: users & login
                 'getty', 'login', 'id', 'whoami', 'who',
                 'passwd', 'useradd', 'cat', 'touch', 'uidtest', 'euidtest',
                 'shadowtest',
                 # v1.0.0: first-boot registration wizard
                 'register',
                 # v1.0.0: osh scripting world (osh replaces sh)
                 'osh', 'echo', 'grep', 'init', 'iotest',
                 # v1.1.0: interactive toolbox (ls/rm/date/clear plumbing:
                 # SYS_GETDENTS/UNLINK/DATETIME + ioctl TCCLEAR)
                 'ls', 'pwd', 'rm', 'cp', 'mv', 'mkdir', 'rmdir', 'date',
                 'sleep', 'uname', 'clear', 'env',
                 'wc', 'head', 'tail', 'which', 'find', 'cut',
                 # v1.2.0: threads & job control (SYS_CLONE/SETPGID/GETPGRP;
                 # threadmix is the gate F fork+thread page-conservation probe)
                 'thread_hello', 'threadmix', 'smpvm',
                 # v1.3.0: network tools (ping = ICMP echo, nc = UDP loop
                 # roundtrip with a built-in echo peer)
                 'ping', 'nc']

def run(cmd, **kw):
    printable = ' '.join(str(c) for c in cmd)
    print('$', printable)
    r = subprocess.run(cmd, **kw)
    if r.returncode != 0:
        sys.exit(f'command failed ({r.returncode}): {printable}')

def compile_file(src, obj, extra_inc=None):
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    cmd = [ZIG, 'cc'] + BASE_FLAGS + ['-c', src, '-o', obj]
    if extra_inc:
        cmd += extra_inc
    run(cmd)
    return obj

def obj_name(kdir, src):
    # keep the extension in the object name: isr.S and isr.c must not
    # both map to isr.o
    base = os.path.basename(src).replace('.', '_')
    return os.path.join(kdir, base + '.o')

# ---------- Rust module (paging.rs -> staticlib) ----------

def build_paging_rs():
    out = os.path.join(BUILD, 'libpaging_rs.a')
    # relocation-model=static: rustc defaults this target to PIC, which
    # routes extern calls through a GOT the bare-metal link never fills
    # (first symptom: call *GOT -> jump to 0). Static emits direct e8 calls.
    run([RUSTC,
         '--edition', '2021',
         '--crate-type', 'staticlib',
         '--target', 'x86_64-unknown-none',
         '-C', 'panic=abort',
         '-C', 'relocation-model=static',
         '-C', 'opt-level=2',
         '-C', 'debuginfo=0',
         '-o', out,
         os.path.join(ROOT, 'kernel', 'paging.rs')])
    print(f'  rust: {out}')
    return out

# ---------- user programs (ELF64, linked at 1 GiB) ----------

def build_user():
    udir = os.path.join(BUILD, 'user')
    os.makedirs(udir, exist_ok=True)
    user_inc = ['-I' + os.path.join(ROOT, 'user')]
    # sha256.c is the user twin of kernel/sha256.c; etc.c parses /etc for
    # the login-world programs (v0.9.0)
    objs = [compile_file(os.path.join(ROOT, 'user', src),
                         os.path.join(udir, src.replace('.', '_') + '.o'),
                         extra_inc=user_inc)
            for src in ('crt0.S', 'ulib.c', 'sha256.c', 'etc.c')]
    binaries = []
    for prog in USER_PROGRAMS:
        po = compile_file(os.path.join(ROOT, 'user', prog + '.c'),
                          os.path.join(udir, prog + '_c.o'),
                          extra_inc=user_inc)
        out = os.path.join(udir, prog)
        run([ZIG, 'cc'] + BASE_FLAGS + [
            '-nostdlib', '-static',
            '-Wl,-T,' + os.path.join(ROOT, 'user', 'user.ld'),
            '-Wl,--build-id=none',
            '-o', out] + objs + [po])
        binaries.append(out)
        print(f'  user: {out} ({os.path.getsize(out)} bytes)')
    return binaries

def build_ramfs_image(binaries):
    """pack user binaries into the ramfs image embedded in the kernel"""
    out = os.path.join(BUILD, 'ramfs_img.c')
    pairs = ['/bin/%s=%s' % (os.path.basename(b), b) for b in binaries]
    # v1.0.0: the no-disk boot (grub ISO) serves /etc from the initrd too --
    # the same zero-account content as the FAT image (single source:
    # mkfatimg.etc_files). Without it /etc does not exist at all, the
    # first-boot wizard cannot create /etc/shadow and the machine loops at
    # registration forever. Empty-dir entries (/root/, /home/) are skipped:
    # kmain creates those on the ramfs fallback.
    sys.path.insert(0, os.path.join(ROOT, 'tools'))
    from mkfatimg import etc_files
    etc_dir = os.path.join(BUILD, 'etc')
    os.makedirs(etc_dir, exist_ok=True)
    for path, data in etc_files():
        if data is None:
            continue
        src = os.path.join(etc_dir, path.strip('/').replace('/', '_'))
        with open(src, 'wb') as f:
            f.write(data)
        pairs.append('%s=%s' % (path, src))
    run([sys.executable, os.path.join(ROOT, 'tools', 'mkramfs.py'), out] + pairs)
    return out

def build_fat_image(binaries, out=INTERACTIVE_IMG):
    """build a FAT32 boot disk holding /bin (v0.8.0) -- read and written
    by kernel/fs/fat32.c, so image and driver agree by construction"""
    pairs = ['/bin/%s=%s' % (os.path.basename(b), b) for b in binaries]
    run([sys.executable, os.path.join(ROOT, 'tools', 'mkfatimg.py'), out] + pairs)
    return out

# ---------- kernel link (multiboot a.out-kludge) ----------

def elf_load_delta(path):
    """DELTA of the kludge loader: how far below 1 MiB _mb_load_addr sits.

    QEMU copies file bytes linearly to physical [load_addr, load_end), so
    every segment must satisfy p_vaddr == 0x100000 + p_offset - DELTA.
    lld keeps p_offset congruent to p_vaddr across segments; a mismatch
    here means the layout stopped being linear and the kludge load breaks.
    """
    with open(path, 'rb') as f:
        head = f.read(0x800)
    e_phoff, = struct.unpack_from('<Q', head, 0x20)
    e_phentsize, e_phnum = struct.unpack_from('<HH', head, 0x36)
    deltas = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if struct.unpack_from('<I', head, off)[0] != 1:      # PT_LOAD
            continue
        p_offset, = struct.unpack_from('<Q', head, off + 8)
        p_vaddr, = struct.unpack_from('<Q', head, off + 16)
        deltas.append(0x100000 + p_offset - p_vaddr)
    if not deltas:
        sys.exit('kernel ELF has no PT_LOAD: ' + path)
    if len(set(deltas)) != 1:
        sys.exit(f'non-linear PT_LOAD layout, kludge load would break: {sorted(set(deltas))}')
    return deltas[0]

def link_kernel(objs, archives):
    kernel = os.path.join(BUILD, 'kernel.elf')
    gen = os.path.join(BUILD, 'linker_gen.ld')
    tpl = open(os.path.join(ROOT, 'linker.ld')).read()
    delta = 0
    for _ in range(3):
        with open(gen, 'w') as f:
            f.write(tpl.replace('@DELTA@', str(delta)))
        run([ZIG, 'cc'] + BASE_FLAGS + [
            '-nostdlib', '-static',
            '-Wl,-T,' + gen,
            '-Wl,--build-id=none',
            '-o', kernel] + objs + archives)
        actual = elf_load_delta(kernel)
        if actual == delta:
            print(f'  kernel: {kernel} ({os.path.getsize(kernel)} bytes, '
                  f'kludge delta {delta:#x})')
            return kernel
        delta = actual
    sys.exit('kludge delta did not converge')

def build_kernel(disk_image=None, disk_mode='if-missing'):
    ensure_tools()
    kdir = os.path.join(BUILD, 'obj')
    os.makedirs(kdir, exist_ok=True)
    objs = []
    for src in KERNEL_SOURCES:
        obj = obj_name(kdir, src)
        compile_file(os.path.join(ROOT, 'kernel', src), obj,
                     extra_inc=['-I' + KERNEL_INC])
        objs.append(obj)
    # generated ramfs image (depends on the user binaries)
    binaries = build_user()
    ramfs_c = build_ramfs_image(binaries)
    ramfs_obj = os.path.join(kdir, 'ramfs_img_c.o')
    compile_file(ramfs_c, ramfs_obj)
    objs.append(ramfs_obj)
    # v1.2.1: the interactive disk is only rebuilt when missing/explicit;
    # the test entry points pass their own throw-away image path instead.
    if disk_image and (disk_mode == 'always' or not os.path.exists(disk_image)):
        build_fat_image(binaries, disk_image)
    archive = build_paging_rs()
    return link_kernel(objs, [archive])

# ---------- commands ----------

def parse_smp(argv):
    """pull `-smp N` out of argv; default 2 (v0.7.0 SMP is the tested path)"""
    smp = 2
    rest = []
    i = 0
    while i < len(argv):
        if argv[i] == '-smp':
            i += 1
            if i >= len(argv):
                sys.exit('usage: -smp N')
            try:
                smp = int(argv[i])
            except ValueError:
                sys.exit('usage: -smp N (integer)')
            if not 1 <= smp <= 4:
                sys.exit('-smp N: N must be 1..4 (SMP_MAX)')
        else:
            rest.append(argv[i])
        i += 1
    return smp, rest

def parse_nonnet(argv):
    """v1.3.0: `-nonet` boots the same kernel without a NIC -- the
    'no network hardware is a normal boot' contract."""
    rest = [a for a in argv if a != '-nonet']
    return ('-nonet' in argv), rest

def interactive_disk_stale():
    """True when the user-space sources are newer than the interactive disk
    (its /bin is what would be out of date; built binaries are rewritten on
    every build and are not a useful timestamp)."""
    if not os.path.exists(INTERACTIVE_IMG):
        return False
    newest = 0.0
    udir = os.path.join(ROOT, 'user')
    if os.path.isdir(udir):
        for name in os.listdir(udir):
            p = os.path.join(udir, name)
            if os.path.isfile(p) and os.path.splitext(name)[1] in ('.c', '.h', '.S'):
                newest = max(newest, os.path.getmtime(p))
    mk = os.path.join(ROOT, 'tools', 'mkfatimg.py')
    if os.path.exists(mk):
        newest = max(newest, os.path.getmtime(mk))
    return newest > os.path.getmtime(INTERACTIVE_IMG)

def check_syscall_doc():
    """v1.2.1: the syscall reference is part of the gate matrix, not only
    of `build`/`image`."""
    run([sys.executable, os.path.join(ROOT, 'tools', 'check_syscalls.py')])

def cmd_build(argv=None):
    existed = os.path.exists(INTERACTIVE_IMG)
    build_kernel(INTERACTIVE_IMG, 'if-missing')
    if existed:
        print(f'note: kept interactive disk {INTERACTIVE_IMG}')
        print('note: `python build.py image` refreshes it (wipes accounts/files)')
    else:
        print(f'note: created a fresh interactive disk {INTERACTIVE_IMG}')
    # v1.0.0: keep the syscall reference honest (ROADMAP acceptance #4)
    check_syscall_doc()

def cmd_image(argv=None):
    print(f'image: rebuilding {INTERACTIVE_IMG}')
    print('image: all accounts and files on that disk will be lost')
    build_kernel(INTERACTIVE_IMG, 'always')
    check_syscall_doc()

def qemu_cmd(smp=2, append='root=/dev/hd0', image=INTERACTIVE_IMG, net=True):
    # sockets=N: one physical package per CPU. SeaBIOS writes the MP table
    # with one processor entry per package when HTT is on (default topology
    # underreports cores), so a plain "-smp 2" makes mp.c find a single cpu.
    # v0.8.0: the FAT32 root sits on the IDE primary master (ATA 0x1F0);
    # -rtc base=localtime puts the host's local time in CMOS.
    # v1.2.1: `image` selects the throw-away test disk or the interactive one.
    # v1.3.0: user-mode net + e1000 (the seeded guest address is 10.0.2.15,
    # which is exactly NET_DEFAULT_IP). net=False is the no-NIC boot path.
    ensure_tools(qemu=True)
    cmd = [QEMU, '-kernel', os.path.join(BUILD, 'kernel.elf'), '-m', '128M',
           '-smp', f'{smp},sockets={smp},cores=1,threads=1',
           '-display', 'none', '-device', 'isa-debug-exit',
           '-drive', f'file={image},format=raw,if=ide,index=0,media=disk',
           '-rtc', 'base=localtime']
    if net:
        cmd += ['-netdev', 'user,id=n0', '-device', 'e1000,netdev=n0']
    else:
        cmd += ['-nic', 'none']       # QEMU pc would otherwise add a default e1000
    if append:
        cmd += ['-append', append]
    return cmd

def cmd_run(argv):
    smp, rest = parse_smp(argv)
    # v1.3.0 fix: a stale interactive disk boots a new kernel against an old
    # /bin (wrong uname/motd, missing tools). Refuse by default; the escape
    # hatch exists for users who know they want the old disk.
    allow_stale = '-allow-stale' in rest
    if interactive_disk_stale() and not allow_stale:
        print('error: the interactive disk is older than build/user sources.')
        print('error: booting it would mix this kernel with an old /bin')
        print('error: (wrong uname/motd, missing tools such as ping/nc).')
        print('error: run `python build.py image` to rebuild it')
        print('error: (wipes accounts and files on that disk), or')
        print('error: `python build.py run -allow-stale` to boot anyway.')
        sys.exit(2)
    build_kernel(INTERACTIVE_IMG, 'if-missing')
    print(f'booting with {smp} cpu(s) (gates C-J run in the init task, '
          f'then a fresh system runs first-boot registration -- you set '
          f'the root password and create your user; later boots ask you '
          f'to log in)...')
    cmd = qemu_cmd(smp, 'root=/dev/hd0 interactive',
                   image=INTERACTIVE_IMG) + ['-serial', 'stdio']
    try:
        rc = subprocess.call(cmd)
    except KeyboardInterrupt:
        sys.exit(130)                     # Ctrl-C: user-initiated stop, keep it quiet
    # qemu exits (val<<1)|1: kernel writes 0 -> 1. Treat both 0 and 1 as clean.
    sys.exit(0 if rc in (0, 1) else rc)

def validate_kernel_serial(text, smp):
    """v1.2.1: an exit code alone is not proof -- require the serial markers,
    the zero-failure summary and the expected online CPU count."""
    import re
    if 'NOVIX-BOOT-OK' not in text or 'GATES-OK' not in text:
        return False
    if 'PANIC' in text or 'FAILED' in text:
        return False
    m = re.search(r'KTEST SUMMARY: (\d+)/(\d+) passed, (\d+) failed', text)
    if not m or m.group(1) != m.group(2) or int(m.group(3)) != 0:
        return False
    m = re.search(r'boot: interrupts on \([^)]*?(\d+) cpu\(s\)', text)
    if not m or int(m.group(1)) != smp:
        return False
    return True

def run_kernel_test(smp, net=True):
    build_kernel(TEST_IMG, 'always')
    serial_log = os.path.join(BUILD, 'serial.log')
    cmd = qemu_cmd(smp, image=TEST_IMG, net=net) + ['-serial', 'file:' + serial_log,
                                                    '-no-reboot']
    try:
        rc = subprocess.run(cmd, timeout=180).returncode
    except subprocess.TimeoutExpired:
        print('TIMEOUT: QEMU did not exit within 180s')
        rc = 99
    text = ''
    if os.path.exists(serial_log):
        with open(serial_log, 'r', errors='replace') as f:
            text = f.read()
    return validate_kernel_serial(text, smp) and rc == 1, rc, text

def cmd_test(argv):
    nonet, rest = parse_nonnet(argv)
    smp, _ = parse_smp(rest)
    check_syscall_doc()
    ok, rc, text = run_kernel_test(smp, net=not nonet)
    print(f'kernel test smp={smp}{" no-nic" if nonet else ""}: '
          f'{"PASS" if ok else "FAIL"} (qemu exit {rc})')
    if not ok:
        print('---- serial tail (full log: build/serial.log) ----')
        for line in text.splitlines()[-80:]:
            print(line)
    sys.exit(0 if ok else 1)

def cmd_verify(argv=None):
    """v1.2.1: one entry point for the full gate matrix; every stage runs
    (so the summary is complete) and any failure makes the exit non-zero."""
    check_syscall_doc()
    outcomes = []
    # v1.3.0: the matrix keeps both CPU counts and adds the no-NIC boot
    # (the network stack must be optional; its tests skip, not fail).
    for smp, net in ((2, True), (1, True), (2, False)):
        ok, rc, text = run_kernel_test(smp, net=net)
        tag = f'smp={smp}' + ('' if net else ' no-nic')
        print(f'verify: kernel {tag}: '
              f'{"PASS" if ok else "FAIL"} (qemu exit {rc})')
        outcomes.append((f'kernel {tag}', ok))
        if not ok:
            for line in text.splitlines()[-60:]:
                print(line)
    print('verify: running the shell suite ...')
    r = subprocess.run([sys.executable,
                        os.path.join(ROOT, 'tools', 'test_shell.py')])
    outcomes.append(('shell 3-session', r.returncode == 0))
    print('---- verify summary ----')
    for name, ok in outcomes:
        print(f'  {name}: {"PASS" if ok else "FAIL"}')
    sys.exit(0 if all(ok for _, ok in outcomes) else 1)

def cmd_clean(argv=None):
    # v1.2.1: `clean` removes build artifacts but never the interactive disk
    # -- accounts and user files must survive a rebuild.
    keep = os.path.join(ROOT, '.novix-hd.img.keep')
    preserved = os.path.exists(INTERACTIVE_IMG)
    if preserved:
        if os.path.exists(keep):
            os.remove(keep)
        shutil.move(INTERACTIVE_IMG, keep)
    shutil.rmtree(BUILD, ignore_errors=True)
    if preserved:
        os.makedirs(BUILD, exist_ok=True)
        shutil.move(keep, INTERACTIVE_IMG)
    print('cleaned' + (' (interactive disk preserved)' if preserved else ''))

def cmd_iso(rest):
    """v1.0.0: build novix.iso -- GRUB multiboot1 menu + the ELF kernel.

    Needs grub-mkrescue (grub-pc-bin + xorriso) on the host. Those are NOT
    part of the bundled Windows toolchain under tools/, so on a host without
    them this target exits non-zero with that stated reason: QEMU -kernel
    remains the tested and CI-covered boot path (build.py run / test)."""
    kernel = os.path.join(BUILD, 'kernel.elf')
    if not os.path.exists(kernel):
        sys.exit('iso: kernel.elf missing -- run `python build.py` first')
    grub = shutil.which('grub-mkrescue') or shutil.which('grub2-mkrescue')
    if not grub:
        print('iso: grub-mkrescue not found on this host.')
        print('iso: install grub-pc-bin + xorriso (not bundled under tools/).')
        print('iso: ISO target skipped honestly; QEMU -kernel stays the')
        print('iso: tested boot path (python build.py run / test).')
        sys.exit(1)
    isodir = os.path.join(BUILD, 'iso')
    os.makedirs(os.path.join(isodir, 'boot', 'grub'), exist_ok=True)
    shutil.copy(kernel, os.path.join(isodir, 'boot', 'kernel.elf'))
    shutil.copy(os.path.join(ROOT, 'grub.cfg'),
                os.path.join(isodir, 'boot', 'grub', 'grub.cfg'))
    out = os.path.join(BUILD, 'novix.iso')
    run([grub, isodir, '-o', out, '-volid', 'NOVIX', '-quiet'])
    print(f'iso: {out}')
    print('iso: boot with `qemu-system-x86_64 -cdrom %s -m 128M`' % out)
    print('iso: the FAT32 root needs a second disk: add the usual')
    print('iso: -drive file=build/novix-hd.img,format=raw,if=ide,index=0,media=disk')

if __name__ == '__main__':
    what = sys.argv[1] if len(sys.argv) > 1 else 'build'
    rest = sys.argv[2:]
    table = {'build': cmd_build, 'image': cmd_image, 'run': cmd_run,
             'test': cmd_test, 'verify': cmd_verify, 'clean': cmd_clean,
             'iso': cmd_iso}
    if what not in table:
        sys.exit('usage: build.py [build|image|run|test|verify|clean|iso] [-smp N]')
    table[what](rest)
