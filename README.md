# Novix — a real OS, grown out of a kernel module

[English](README.md) | [简体中文](README.zh-CN.md)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)

**At a glance:** 57 syscalls · 60/60 kernel gates (incl. the no-NIC boot) ·
131 shell checks · 4-level paging · 2-CPU SMP · e1000 + UDP/ICMP · GPLv3

**Novix is inspired by Linux's PCB (Process Control Block) model of
process management**, and is developed on top of that foundation. This
repository started life as a Linux kernel module (`src/`) that *simulated*
PCB-style process management — fake PCBs, fake context switches, fake
memory. It has since grown into **Novix**: a real, bootable, multitasking,
**multi-core** operating system that runs on the bare metal of QEMU — real
boot, real interrupts, real page tables, real ring3 user programs, real
spinlocks — with every "fake" of the original module replaced by the real
thing.

```
    _   __
   / | / /___ _____  __
  /  |/ / __ `/ __ \/ /
 / /|  / /_/ / /_/ /  \
/_/ |_/\__,_/\____/_/\_\
Novix 1.3.0 -- a real OS, grown out of a kernel module
```

## Contents

- [Quick start](#quick-start)
  - [User mode vs kernel mode](#user-mode-vs-kernel-mode)
  - [Interactive startup, step by step](#interactive-startup-step-by-step)
  - [Test accounts (`ktest`)](#test-accounts-ktest)
  - [Generate a bootable ISO (`novix.iso`)](#generate-a-bootable-iso-novixiso)
  - [Try it in 60 seconds](#try-it-in-60-seconds)
  - [First-boot sample output](#first-boot-sample-output)
- [What actually works](#what-actually-works)
- [What's new in 1.3.0](#whats-new-in-130)
- [The road to 1.3.0](#the-road-to-130)
- [Diagnostics & gates](#diagnostics--gates)
- [Repository layout](#repository-layout)
- [Design highlights](#design-highlights)
- [How Novix still differs from a real OS](#how-novix-still-differs-from-a-real-os)
- [Capacity & hard limits](#capacity--hard-limits)
- [AI use](#ai-use)
- [Read next](#read-next)
- [License](#license)

## The road to 1.3.0

Novix did not arrive as one big drop. It grew through 23 releases, each
closing one subsystem and each accepted only when its gate matrix was
green. The counts below are the ledger at the moment that release
shipped (kernel self-tests · shell checks).

### 2026-08 → 2026-09: prove it is a real kernel

- **v0.1.0 — a real kernel.** Replaced the simulated Linux module with a
  bootable i386 OS: Multiboot, GDT/TSS/IDT/PIC/PIT, preemptive
  multitasking with five schedulers plus aging, a bitmap physical
  allocator, a kernel heap, ring3 ELF32 loading, 10 syscalls, `waitpid`
  with zombie reaping, and a PS/2 + serial shell. *(10)*
- **v0.1.1 — one process's death stops being the machine's death.**
  ring3 exceptions terminate only the offender (exit status `128+signo`);
  only kernel-mode faults panic. `kill`, `ps` and leveled `klog` arrived,
  plus fault-injection programs and the first shell automation. *(13 · 12)*
- **v0.2.0 — programs leave the kernel image.** VFS with inode/file
  operation tables, ramfs + devfs, a per-task fd table, and `spawn`
  loading `/bin/<name>` from an initrd packed by `mkramfs.py`. *(18 · 21)*
- **v0.3.0 — x86_64 long mode and the first Rust module.** A long-mode
  trampoline, 64-bit ELF loader, 22-qword `pt_regs`, and four-level page
  tables in `paging.rs` (a `no_std` Rust static library). The entire
  previous test suite passed **unmodified** — the hardest proof that the
  port was real. *(18 · 21)*

### 2026-09 → 2026-10: grow a Unix process model

- **v0.4.0 — fork/exec and copy-on-write.** Per-page reference counts,
  COW PTEs, shared open-file descriptions, pid reuse rules, and four
  programs (`spawner`, `forker`, `forkacct`, `execer`) that prove
  isolation and page accounting. *(22 · 25)*
- **v0.5.0 — signals, a user heap, and pipes.** `sbrk` + user-space
  malloc/free, signals 1..31 with a sigreturn trampoline, signal masks,
  pipes with `EAGAIN` retry semantics, `WNOHANG`, shell Ctrl+C, and the
  first line editor (Tab completion, 16-entry history). *(27 · 32)*
- **v0.6.0 — demand paging and swap.** Ordered VMAs, FILE/ANON/swap-in
  fault paths (resolved for both privilege levels), a kswapd clock
  algorithm over a 4 MiB slot pool, anonymous `mmap`/`munmap`, and
  `mem -v` counters. *(30 · 42)*
- **v0.7.0 — SMP.** MP-table topology discovery, an AP trampoline
  (INIT-SIPI-SIPI), per-CPU GDT/TSS/`%gs`, LAPIC timers and IPIs,
  spinlocks with a written lock order, one global runqueue with the
  `on_cpu` ownership protocol, and ranged TLB shootdown. *(34 · 45)*
- **v0.8.0 — a disk that survives power-off.** ATA PIO (LBA28, MBR), a
  FAT32 implementation with LFN read+write, a unified driver model with a
  `/dev` registry, a CMOS RTC, and a persistent FAT32 root. The
  power-cycle test re-mounts the same disk in a fresh instance. *(38 · 50)*
- **v0.9.0 — users and login.** uid/gid/ruid in the PCB, SUID exec, POSIX
  owner/group/world checks with a boot-time FAT permission fixup, and the
  `init → getty → login → sh` chain driven by `/etc/inittab` over salted
  SHA-256 shadow entries. Eleven syscalls (27-37) and eight commands made
  "who are you?" real. *(41 · 66)*

### 2026-10 → 2026-12: become a usable system

- **v1.0.0 — a scripting shell and a first boot that asks who you are.**
  osh landed with pipelines, redirections, background jobs, variables and
  `$?`; `dup2` (38) and the debug report syscalls (39-41) wired it up; a
  user-space init reads `/etc/init`; `/etc/motd` greets you after login;
  an ISO target appeared; and the disk ships **zero accounts**, so the
  first boot runs a two-step registration wizard. *(43 · 78)*
- **v1.1.0 — the everyday toolbox.** `getdents`/`unlink`/`datetime`
  (42-44) brought `ls`, `pwd`, `rm`, `cp`, `mv`, `date`, `sleep`,
  `uname` and `clear` into `/bin`, plus osh `history`. *(46 · 96)*
- **v1.1.1 — line editing that behaves.** Arrow keys, Home/End,
  Ctrl-U/Ctrl-W and history recall in both shells; the heap base became
  dynamic, fixing a boot-time double fault caused by a growing kernel
  image. *(46 · 105)*
- **v1.1.2 — real file operations.** `rename(2)`/`rmdir(2)` (45/46)
  across VFS, ramfs and FAT32; `mv` takes the rename fast path and falls
  back across mounts; `mkdir` ownership fixed. *(47 · 109)*
- **v1.1.3 — hardened credentials.** PBKDF2-HMAC-SHA256 with per-line
  iteration counts, automatic upgrade of legacy hashes at login, and a
  checked privilege drop in `login` (the classic CVE spot). *(48 · 109)*
- **v1.1.4 — a structural stack guard.** 8-page user stack with an
  unmapped guard below and the mmap allocator capped underneath, so
  runaway recursion ends in a clean SIGSEGV. *(49 · 110)*
- **v1.1.5 — the environment becomes real.** NULL-terminated `envp` in
  the exec ABI, `environ` published by crt0, osh `export`, `$PATH`
  lookup, `/bin/env`. *(49 · 113)*
- **v1.1.6 — a text toolbox.** `wc`, `head`, `tail`, `which`, `find`,
  `cut`, all in user space on existing syscalls. *(49 · 119)*
- **v1.1.7 — a complete identity model.** (euid, egid, ruid, rgid) split,
  `setreuid`/`setregid` (47/48) and `access` (49), with POSIX
  drop-and-regain rules. *(50 · 119)*
- **v1.1.8 — procfs.** Read-only `/proc` with `uptime`, `version`,
  `meminfo` and `cpuinfo`, regenerated on every read — the module's fake
  `/proc/procman` finally made real. *(51 · 122)*
- **v1.2.0 — threads and job control.** `clone(CLONE_VM)` with a
  reference-counted (mm, page_dir) pair and a per-mm lock, a minimal
  pthread (`create`/`join`/`exit`/`mutex`), `setpgid`/`getpgrp` (51/52),
  and Ctrl+C routed to the console foreground group. A performance round
  followed: word-wide copies, single-pass directory enumeration, O(1)
  FAT appends, one CR3 reload per fork, ranged TLB shootdown. *(52 · 126)*
- **v1.2.1 — a maintenance baseline.** Interactive, test and shell disks
  are isolated; gates validate serial markers instead of trusting an
  exit code; `build.py verify` runs the whole matrix; `sigreturn` frames
  are validated; TLB shootdown became a 64-entry ring; #DF got an IST
  stack. *(53/52 · 126)*

### 2026-12: the first network bite

- **v1.3.0 — e1000 + a minimal stack.** PCI CF8/CFC scan, e1000
  (82540EM) with DMA TX/RX rings, ARP cache, IPv4, ICMP echo, UDP, and
  `socket`/`bind`/`sendto`/`recvfrom`/`ping` (53-57); `/bin/ping` and
  `/bin/nc`; a NIC-less boot is a normal boot. The post-release pass
  (2026-12-14) fixed Ctrl-C during a blocked `ping`, the `jobs` pid
  display, stale-disk booting and the silent ping cap — and a QEMU
  instruction trace root-caused an intermittent `exec` triple fault
  (the live page directory was being freed before the CR3 switch), now
  guarded by an ordering contract and a fail-fast check. *(60/60/60 · 131)*

## What's new in 1.3.0

- **A NIC driver.** PCI CF8/CFC scan finds the e1000 (8086:100E); BAR0
  reuses the [3 GiB, 4 GiB) identity map boot.S already builds. Reset,
  EEPROM MAC, CTRL.SLU link-up, 8-entry TX/RX DMA rings; a `netd` kernel
  thread polls the RX ring (no RX interrupt in v1.3 — the interrupt/NAPI
  split is v1.4 work).
- **A minimal stack.** ARP request/reply + cache, IPv4 (no
  fragmentation, no options), ICMP echo, UDP send/receive; UDP aimed at
  our own address loops back without touching the wire.
- **socket syscalls.** SOCKET(53)/BIND(54)/SENDTO(55)/RECVFROM(56)/
  PING(57). A socket is an ordinary fd (`close(2)` releases it);
  sendto/recvfrom carry five arguments in `rdi/rsi/rdx/r10/r8`; an
  unresolved ARP returns -2 and ulib retries.
- **Tools.** `/bin/ping` (ICMP echo, default gateway 10.0.2.2) and
  `/bin/nc` (UDP loopback self-test + one-shot send/receive).
- **No NIC is a normal boot.** `net_init()` reports `network disabled`,
  gate K prints `skipped` for the hardware cases instead of failing, and
  `test -nonet` boots with `-nic none` to prove the fallback.
- **Version alignment.** The boot banner, `uname`, getty, GRUB and the
  docs all report 1.3.0.
- **Fixes after the release (2026-12-14).** Ctrl-C now reaches a program
  blocked in the ping syscall; `jobs` keeps a finished job's real pid;
  `build.py run` refuses a stale interactive disk; `ping` announces its
  count cap; and the exec page-directory ordering fault is fixed and
  fail-fast guarded.

See [CHANGELOG.md](CHANGELOG.md) for the full list.

## What actually works

| Subsystem | Status | Details |
|---|---|---|
| Boot | ✅ | x86_64 long mode; Multiboot 1 + a.out-kludge loads the ELF64 kernel via QEMU `-kernel` (no GRUB/ISO needed); VGA text + COM1 serial console |
| SMP (v0.7.0) | ✅ | MP-table topology discovery, AP trampoline (INIT-SIPI-SIPI), per-CPU GDT/TSS + `%gs` anchors, per-core LAPIC timer ticks, spinlocks with a documented lock order, TLB-shootdown IPIs, and an `on_cpu` task-ownership protocol that closes the sleep/wake steal race |
| Interrupts | ✅ | IDT64 gates, IOAPIC/LAPIC delivery (8259 parked), LAPIC timer as per-core preemption source (PIT stays as the BSP calibration base) |
| Memory | ✅ | Bitmap physical allocator with page refcounts, free-list kernel heap, **four-level page tables (a Rust module)**, demand paging (FILE/ANON/swap-in fault paths), copy-on-write `fork`, clock-algorithm swap driven by a kswapd kernel thread, anonymous `mmap`/`munmap` |
| Multitasking | ✅ | Preemptive on every core; one global runqueue under `sched_lock`; 5 policies (PRIORITY / RR / FCFS / EDF / RMS) switchable at runtime; aging anti-starvation; sleep/wait/zombie states |
| User space | ✅ | ring3 ELF64 loader, per-process address spaces, `sbrk` heap + user-space malloc/free, `int 0x80` syscalls (57, incl. `dup2`/`getdents`/`unlink`/`datetime`/`rename`/`rmdir`/`setreuid`/`setregid`/`access`/`socket`/`bind`/`sendto`/`recvfrom`/`ping`), NULL-terminated `argv`/`envp` vectors on the user stack (argc/envc derived by the kernel), `waitpid`/zombie reaping, orphan reparenting |
| IPC & signals | ✅ | signals 1..31 (catch / block / sigreturn trampoline, SIGKILL unblockable), pipes (ring buffer + EOF/EPIPE), process groups + **Ctrl+C → SIGINT to the foreground job's group** (v1.2.0: osh jobs survive it, background and shell alike) |
| File system | ✅ | VFS (inode/file/file_operations split), ramfs, devfs (`/dev/console`, `/dev/null`), read-only **procfs** at `/proc` (v1.1.8: `uptime`/`version`/`meminfo`/`cpuinfo`, regenerated per read), mount table (shadowing + readdir merge), **FAT32 persistent root** (LFN read+write) booted via `root=/dev/hd0`, per-task fd table + per-task cwd, initrd-packed `/bin` (55 programs) |
| Network (v1.3.0) | ✅ | PCI scan + e1000 (82540EM, MMIO + DMA rings), ARP cache, IPv4, ICMP echo, UDP; `netd` polls for RX; UDP sockets ride the fd table; `/bin/ping` and `/bin/nc`; a NIC-less boot is normal (loopback still works) |
| Storage, drivers & clock (v0.8.0) | ✅ | ATA PIO disk (IDENTIFY, LBA28, MBR partitions, FLUSH CACHE), unified driver model (probe → init → `/dev` registry: console/null/zero/hd0), CMOS RTC wall clock + `date`; the power-cycle test re-mounts the disk in a fresh instance to prove data reached the platter |
| Users & login (v0.9.0) | ✅ | (euid, egid, ruid, rgid) identity in the PCB (fork inherits, exec keeps, v1.1.7), POSIX owner/group/world permission checks in the VFS (root bypass, `access(2)` judges by the *real* ids), boot-time permission fixup for FAT32, SUID exec (`/bin/passwd` is the one SUID binary), the login chain init→getty→login→osh driven by `/etc/inittab` (respawn on logout), **PBKDF2-HMAC-SHA256** `/etc/passwd`+`/etc/shadow` password verification (v1.1.3; legacy hashes upgrade on the next successful login) with terminal echo off via TCGETS/TCSETS ioctl, `id`/`whoami`/`who`/`passwd`/`useradd` commands; password changes survive poweroff on the FAT32 disk |
| Out-of-box registration (v1.0.0) | ✅ | the disk image ships **zero accounts**; getty detects the empty `/etc/passwd` and runs the two-step wizard instead of login — set the root password, then create the first user (uid ≥ 100, empty name = root-only system). Credentials are created by the first person to boot the machine, survive poweroff on the FAT32 disk, and the wizard never runs again |
| Fault isolation | ✅ | ring3 exceptions kill the offending process (Unix `128+signo` exit status) instead of panicking; kernel-mode #PF on user pages resolves COW/demand faults for both privilege levels |
| Shell | ✅ | Interactive kernel shell over serial/keyboard (Backspace, Tab completion, ↑/↓ history, Ctrl+C) kept as the `console=debug` back door; the login world runs **osh** (v1.0.0) |
| osh scripting (v1.0.0) | ✅ | User-space shell with pipelines `|` (fork+exec+dup2 wiring), redirections `>` `>>` `<`, background jobs `&` + `jobs`/`wait`, shell variables `$VAR`/`$?`/`$pid`, `#` comments; debug built-ins `ps`/`cpus`/`mem [-v]`/`upt`/`kill` over read-only syscalls 39-41; the acceptance line `cat /etc/motd | grep Novix > /tmp/x` runs end to end |
| Interactive toolbox (v1.1.0) | ✅ | the everyday file/system commands live in `/bin` and run straight from osh: `ls` (SYS_GETDENTS — byte-identical to the kernel shell's listing, directory R checked at the boundary), `pwd`, `rm` (SYS_UNLINK), `cp`, `mv`, `mkdir`, `rmdir`, `date` (SYS_DATETIME, kernel-formatted RTC line), `sleep`, `uname`, `clear` (ioctl TCCLEAR), `env`; osh gained a `history` built-in and a truthful `help` |
| Interactive editing (v1.1.1) | ✅ | ↑/↓ history recall, ←/→/Home/End cursor movement, Ctrl-U/Ctrl-W in both the kernel shell and osh; PS/2 and serial escape sequences are decoded once in the kernel input layer into shared logical key codes |
| File operations (v1.1.2) | ✅ | `rename(2)`/`rmdir(2)` (syscalls 45/46) across VFS, ramfs and FAT32; `mv` takes the rename fast path and falls back to copy+unlink across mounts; FAT `unlink` now refuses directories, so `rmdir` is the only directory-delete path |
| Hardened credentials (v1.1.3) | ✅ | PBKDF2-HMAC-SHA256 (4096 iterations, count stored per shadow line); legacy salted-SHA-256 lines are re-hashed on the next successful login; login checks the return value of dropping privileges |
| Stack guard (v1.1.4) | ✅ | 8-page (32 KiB) user stack; the pages below it are never mapped and the mmap allocator is capped below the stack, so runaway recursion ends in a clean SIGSEGV instead of silent corruption |
| Environment (v1.1.5) | ✅ | exec carries a NULL-terminated `envp` (`[argc][argv][envp][strings]` on the new stack), crt0 publishes `environ`, osh has `export` (assignment vs. shell-local variables) and `$PATH` command lookup, `/bin/env` |
| Text toolbox (v1.1.6) | ✅ | `wc`, `head`, `tail`, `which`, `find`, `cut` — user space only, built on existing `read`/`stat`/`getdents`/`environ` |
| Full identity (v1.1.7) | ✅ | (euid, egid, ruid, rgid) split, `setreuid`/`setregid` (47/48) and `access` (49); POSIX setuid/setgid drop-and-regain rules, so a SUID program can shed privilege and ask "can the *real* caller do this?" |
| procfs (v1.1.8) | ✅ | read-only synthetic `/proc` with `uptime`, `version`, `meminfo`, `cpuinfo`, generated live on every read; no write path at all — the original module's fake `/proc/procman` made real |
| Threads & job control (v1.2.0) | ✅ | `clone(2)` with `CLONE_VM` — threads share one reference-counted (mm, page_dir) pair, each with its own kernel stack; a per-mm lock makes shared-CR3 faults/sbrk/kswapd safe on SMP; minimal **pthread** in ulib (`create`/`join`/`exit`/`mutex`, `/bin/thread_hello` shows two threads on two cpus at once); `setpgid`/`getpgrp` (51/52); osh jobs each run in one process group and the console foreground group (ioctl `TCSETPGRP`) is what Ctrl-C SIGINTs — foreground job dies (status 130), background jobs and the prompt survive |
| Kernel fast paths (v1.2.0 perf round) | ✅ | word-wide `memcpy`/`memset`/`memmove` (`rep movsq`/`stosq`), `rep insw`/`outsw` ATA PIO, single-pass directory enumeration (`vfs_dir_foreach` — a listing used to cost one full directory re-scan per entry, O(entries²) on FAT), FAT32 O(1) appends via a chain-tail cache plus whole-cluster I/O straight to the caller buffer (no bounce copy, no read-modify-write for full clusters), one CR3 reload per `fork` instead of per-page `invlpg`, a 64-entry ranged TLB-shootdown ring (one broadcast per region; a lagging CPU full-flushes instead of losing a range), O(1) `pmm` bit-scan + heap free counter, and a one-pass exit teardown that frees swap slots inside the page-table walk |
| init & userspace infra (v1.0.0) | ✅ | `/bin/init` reads `/etc/init` (one-shot lines + one supervised `respawn` service, SysV rule), `/etc/motd` after login, `echo`/`grep` in /bin; ISO build target (`build.py iso`, grub multiboot menu, host-tool gated); docs set: `docs/syscall.md` (57 entries, CI-checked against the header), `docs/driver-writer-guide.md`, `docs/DESIGN.en.md` |
| Testing | ✅ | 60 kernel self-tests on 2 CPUs, 60 on 1 CPU, and 60 on a NIC-less boot (the network-hardware cases skip honestly) + 131/131 automated shell checks over three live sessions: kernel-shell regression, first-boot registration + login/scripting/toolbox/network smoke test, persistence of the registered accounts across poweroff |

Tests verify observable behavior, not print statements: scheduling
*order* under four policies, cross-CPU execution proofs (six threads
yielding in a loop must collectively cover both cores, and each must
always observe its own pid through `%gs`), a 100,000-op spinlock
contention counter that must be exact, fork/COW isolation and page
accounting, signal catch/mask round trips, pipe data integrity, and a
forced-watermark swap round trip whose TLB-shootdown IPI count is
asserted, a FAT32 write/read/unlink round trip whose power-cycle proof
re-mounts the same disk in a fresh instance — RAM state cannot cheat a
remount — and, on the network side, the checksum, UDP loopback, the full
socket-fd path, plus real ARP and ICMP echo replies from QEMU's user-net
gateway.

## Quick start

Requirements: Python 3, QEMU (`qemu-system-x86_64`), `zig` (bundled
under `tools/` on Windows) and a Rust toolchain with the
`x86_64-unknown-none` target. The build scripts auto-discover bundled
tools under `tools/`.

```bash
cd os

python build.py              # build kernel + user programs (keeps the interactive disk)
python build.py image        # rebuild the interactive FAT32 disk too (wipes accounts)
python build.py test         # headless self-test: 60 tests, 2 CPUs; serial markers checked
python build.py test -smp 1  # single-CPU regression run (60 tests)
python build.py test -nonet  # NIC-less boot fallback (-nic none, 60 tests)
python build.py verify       # full matrix: 2-CPU, 1-CPU, no-NIC and the 131-check shell suite
python build.py run -smp 2   # interactive: boot into the login world (default 2 CPUs; -smp 1 for one)
python tools/test_shell.py   # 131 automated checks over three live serial sessions
                             # (NOVIX_QEMU_TRACE=1 also keeps a QEMU instruction trace)
python build.py iso          # novix.iso via grub-mkrescue (needs grub-pc-bin + xorriso)
```

`build.py test` and `tools/test_shell.py` use their own throw-away disks
(`build/test-hd.img`, `build/shell-hd.img`); only `python build.py image`
rewrites the interactive `build/novix-hd.img`. If that disk is older than
the user-space sources, `python build.py run` refuses to boot (a new
kernel would meet an old `/bin`: wrong `uname`/motd, missing tools).
Rebuild with `image`, or pass `-allow-stale` to boot it anyway.

The image ships **no accounts**. The first boot drops into a two-step
registration wizard: set the root password, then create your user
(an empty name leaves a root-only system). After registration the
normal login world runs — log in as `root` or your user for the full
shell (`cd`, `logout`, `/bin` programs). Booting with the kernel
argument `console=debug` skips getty and drops into the kernel debug
shell instead (that is what session 1 of the shell test drives).

### User mode vs kernel mode

Novix keeps the two x86 privilege levels strictly separate, and exposes
two different interactive worlds. The kernel itself always runs in ring0;
user programs run in ring3 and cross into the kernel through `int 0x80`
syscalls.

| | User mode (ring3) | Kernel mode (ring0) |
|---|---|---|
| How to enter | `python build.py run -smp 2` → `init → getty → login` → `osh` | QEMU with the kernel argument `console=debug` → self-tests → kernel shell |
| Prompt | `root@novix:/root#` or `<user>@novix:/home/<user>$` | `novix>` |
| What runs | `osh` and ELF64 programs from `/bin` | kernel code; shell commands inspect or control kernel state directly |
| Privilege boundary | 57 syscalls (`int 0x80`) validate user pointers and enforce permissions | already inside the kernel |
| Faults | a ring3 exception kills only the offending process (status `128+signo`) | a kernel-mode fault panics |
| Typical commands | `help`, `cd`, `export`, `ls`, `cat`, `hello`, `thread_hello`, `ping`, `nc` | `help`, `ps`, `cpus`, `mem -v`, `spawn NAME`, `policy N`, `kill PID [SIGNO]`, `uptime`, `poweroff` |

`osh` also has `ps`, `cpus`, `mem -v` and `upt` built-ins, but they still
run in ring3: they fetch a kernel-formatted read-only report through
syscalls 39–41. They are not the kernel debug shell. `spawn`, `policy` and
the kernel `kill` exist **only** in the `novix>` kernel debug shell; in
the login world run `/bin` programs by name (for example `spawner`,
`hello`, `thread_hello`, `fault_div`). Use `help` in either prompt to see
that prompt's real command set.

### Interactive startup, step by step

All commands are run from `os/`.

1. **Build the project.** The first build (or any time you want a clean
   zero-account disk) should rebuild the interactive FAT32 image too:

   ```powershell
   python build.py image    # kernel.elf + user programs + fresh build/novix-hd.img
   ```

   `python build.py` without `image` compiles the kernel and user programs
   and keeps an existing `build/novix-hd.img` (accounts and files survive).
   `python build.py image` **wipes** that disk's accounts and files.

2. **Boot the login world.**

   ```powershell
   python build.py run -smp 2
   ```

   The kernel runs all 60 self-tests first (`[TEST] ... ok` lines, then
   `GATES-OK` and `KTEST SUMMARY: 60/60 passed, 0 failed`) and only then
   starts `init -> getty`. This self-test wall is normal and can take
   several seconds, not a hang. Use `-smp 1` for the single-CPU boot.

3. **Register on first boot.** A fresh `build/novix-hd.img` ships zero
   accounts, so getty starts the registration wizard: set the root
   password (twice), choose a username (empty name leaves a root-only
   system), then set that user's password (twice). After
   `Registration complete. Please log in.` getty respawns and shows
   `login:`. The wizard never runs again on later boots.

4. **Log in and shut down.** Enter your username and password (passwords
   are not echoed), then use `osh` (`<user>@novix:/home/<user>$`; type
   `help` to list the supported commands). External tools live in `/bin`:
   `ls` has no flags and lists the current directory, so `ls /` lists the
   root, `ll`/`la`/`dir`/`ls -a` are not available, and `cd bin` from
   `/root` fails — use `cd /bin` or `ls /bin`. Run `poweroff` to leave
   QEMU cleanly. If QEMU is stuck, use its serial escape: press `Ctrl+A`,
   release, then press `X`.

5. **Boot the kernel debug shell (optional).** Adding the kernel argument
   `console=debug` skips getty and drops into the `novix>` kernel shell
   after the self-tests:

   ```powershell
   ..\tools\qemu-pkg\qemu-system-x86_64.exe -kernel build\kernel.elf -m 128M `
     -smp 2,sockets=2,cores=1,threads=1 -display none -device isa-debug-exit `
     -drive file=build\novix-hd.img,format=raw,if=ide,index=0,media=disk `
     -netdev user,id=n0 -device e1000,netdev=n0 -rtc base=localtime `
     -append "root=/dev/hd0 interactive console=debug" -serial stdio
   ```

   Useful commands: `ps`, `cpus`, `mem -v`, `spawn NAME`, `policy N`,
   `uptime`, `poweroff` (`spawn` can run `spawner`, `thread_hello`,
   `memhog`, `fault_div`, `fault_segv`, `stackovf`, ...). Note that
   `spawn`, `policy` and `kill` belong to the **kernel debug shell only**
   (prompt `novix>`); they are not `osh` built-ins in the login world,
   where you run `/bin` programs by name (e.g. `hello`, `thread_hello`).

**Disk and stale check:** `build.py test` and `tools/test_shell.py` use
their own throw-away disks (`build/test-hd.img`, `build/shell-hd.img`);
only `image` rewrites the interactive `build/novix-hd.img`. If user-space
sources are newer than `build/novix-hd.img`, `python build.py run` refuses
to boot (exit 2) and asks for `python build.py image` (or pass
`-allow-stale` to boot the old `/bin` anyway).

### Test accounts (`ktest`)

The normal interactive disk `build/novix-hd.img` has **no built-in
account** (`demo`/`ktest` exist only after you finish the wizard and
create them yourself). Fixed credentials belong to the throw-away shell
test disk `build/shell-hd.img`, which `python tools/test_shell.py`
regenerates from scratch on every run:

| Account | Password | When it exists / is used |
|---|---|---|
| `ktest` | `ktest-pass` | `tools/test_shell.py` session 2: the registration wizard creates this uid-100 user (`/home/ktest`); after one wrong-password rejection, the test logs in with `ktest-pass` |
| `ktest` (after `passwd`) | `smoke-pw-77` | session 2 runs `passwd` (`Current: ktest-pass` -> `New: smoke-pw-77`); session 3 reboots and proves only `smoke-pw-77` works after poweroff |
| `root` | `root-smoke-1` | root password set by the same registration wizard in session 2 (tests do not log in as root) |

So after a complete `python tools/test_shell.py` run, the shell-test disk's
`ktest` password is `smoke-pw-77` (session 3's assertion); `ktest-pass` is
the initial password before the `passwd` round-trip. These test accounts
are not present on a freshly built `build/novix-hd.img` — log in there
with the user you registered in the wizard. To return the interactive disk
to the factory zero-account state, run `python build.py image` (it wipes
accounts and files); the next `python build.py run` starts the registration
wizard again.

### Generate a bootable ISO (`novix.iso`)

`build.py iso` packages `build/kernel.elf` and `grub.cfg` into a GRUB
multiboot ISO at `build/novix.iso`. It requires `grub-mkrescue`
(`grub-pc-bin` + `grub-common`) and `xorriso`; neither is bundled under
`tools/` on Windows.

First build the kernel on the host, then run `grub-mkrescue` inside a
Linux environment:

```powershell
cd d:\Projects\LINUX-REDEVELOP\os
python build.py

# One-time WSL2 (Ubuntu) tool install; adjust the distro name to `wsl -l -v`
wsl -d Ubuntu-22.04 -u root -- bash -c "apt-get update -qq && apt-get install -y -qq grub-pc-bin grub-common xorriso mtools"
```

Then generate the ISO using either path (adjust the `/mnt/d/...` path if
your repository lives elsewhere):

```bash
# Path A: the project target inside WSL (needs python3 in WSL)
wsl -d Ubuntu-22.04 -- bash -c "cd /mnt/d/Projects/LINUX-REDEVELOP/os && python3 build.py iso"

# Path B: replicate cmd_iso manually (uses the Windows-built kernel.elf)
wsl -d Ubuntu-22.04 -- bash -c "cd /mnt/d/Projects/LINUX-REDEVELOP/os && \
  mkdir -p build/iso/boot/grub && \
  cp build/kernel.elf build/iso/boot/kernel.elf && \
  cp grub.cfg build/iso/boot/grub/grub.cfg && \
  grub-mkrescue build/iso -o build/novix.iso -volid NOVIX -quiet"
```

On a native Linux host with GRUB tools installed, just run
`python3 build.py iso` from `os/`.

Boot the ISO in QEMU from `os/`:

```powershell
..\tools\qemu-pkg\qemu-system-x86_64.exe -boot order=d -cdrom build\novix.iso `
  -m 128M -smp 2,sockets=2,cores=1,threads=1 -display none -device isa-debug-exit `
  -drive file=build\novix-hd.img,format=raw,if=ide,index=0,media=disk `
  -netdev user,id=n0 -device e1000,netdev=n0 -rtc base=localtime -serial stdio
```

ISO notes:

- **`-boot order=d` is required** when a FAT disk is attached: SeaBIOS
  tries the hard disk first and `novix-hd.img`'s MBR has no boot code, so
  without CD-first it stops at `Booting from Hard Disk...`.
- **Use an explicit SMP topology** (`-smp 2,sockets=2,cores=1,threads=1`):
  plain `-smp 2` makes SeaBIOS's MP table report only one CPU.
- `grub.cfg` provides three menu entries: default **run** (`root=/dev/hd0
  interactive`, the normal login world), **kernel self-test** (all gates,
  then halts), and **kernel debug shell** (`console=debug`, `novix>`
  after the gates). Interactive entries still run the full self-test suite
  before the login/shell prompt on every boot.
- **Pure ISO without a disk works too**: remove the `-drive ...` line.
  The kernel falls back to the ramfs root, the initrd carries `/bin` and
  the zero-account `/etc`, and the first-boot registration wizard runs
  normally; disk-specific tests skip honestly.
- If `grub-mkrescue` is missing, `python build.py iso` reports that and
  exits non-zero; QEMU `-kernel` (`build.py run` / `test`) is the tested
  boot path.

### Try it in 60 seconds

```bash
cd os
python build.py run -smp 2
```

Register root and a user at the prompts, then type:

```text
cat /etc/motd | grep Novix > /tmp/x
cat /tmp/x
ls /bin | head
cpus
hello &
jobs
wait
cat /proc/meminfo
nc
ping 10.0.2.2 2
sleep 30
```

Press `Ctrl+C` while `sleep 30` runs: only the foreground job dies
(status 130), while the shell prompt and any background jobs survive.
Type `poweroff` to shut the guest down cleanly. If QEMU itself is stuck,
use its serial escape: press `Ctrl+A`, release, then press `X`.

### First-boot sample output

A first boot with `python build.py run -smp 2` (passwords are not echoed;
the typing here is illustrative):

```
This is a fresh Novix system -- no user accounts exist yet.

Registration sets the administrator (root) password, then
creates your first user account.

New password for root:
Retype new password:
register: root password set

Choose a username (empty for a root-only system): ktest
New password:
Retype new password:
register: account 'ktest' created (uid 100, home /home/ktest)

Registration complete. Please log in.
Novix 1.3.0 (tty1) -- authorized users only

login: ktest
Password:
Novix 1.3.0 -- a real OS, grown out of a kernel module
osh: pipelines a|b, redirects a>b a>>b a<b, jobs a&, $VAR $?
ktest@novix:/home/ktest$ id
uid=100(ktest) gid=100(ktest)
ktest@novix:/home/ktest$ cat /etc/motd | grep Novix > /tmp/x
ktest@novix:/home/ktest$ cat /tmp/x
Novix 1.3.0 -- a real OS, grown out of a kernel module
ktest@novix:/home/ktest$ nc
nc: sent 12 bytes to 127.0.0.1:7000 ('novix-nc-13')
nc: reply from 10.0.2.15:7000 'novix-nc-13'
NC-ECHO-OK
ktest@novix:/home/ktest$ ping 10.0.2.2 2
PING 10.0.2.2: 40 data bytes
40 bytes from 10.0.2.2: seq=1 time=0 ms
40 bytes from 10.0.2.2: seq=2 time=0 ms
--- 10.0.2.2 ping statistics ---
2 packets transmitted, 2 received, 0% loss
ktest@novix:/home/ktest$ hello &
[1] pid 12
ktest@novix:/home/ktest$ wait
ktest@novix:/home/ktest$ logout
Novix 1.3.0 (tty1) -- authorized users only
login:
```

## Diagnostics & gates

All gates run from `os/` and need no host test framework:

| Gate | Command | Scope |
|---|---|---|
| Kernel, 2 CPUs | `python build.py test` | 60 self-tests: PMM/heap, paging/COW/swap, scheduler, signals, pipes, VMA, SMP/TLB, FAT/ATA, identity, osh plumbing, shared-mm COW visibility, network (checksum/UDP loopback/socket fd/e1000/ARP/ICMP) |
| Kernel, 1 CPU | `python build.py test -smp 1` | 60 self-tests; the shared-mm test is skipped by design |
| Kernel, no NIC | `python build.py test -nonet` | 60 self-tests; e1000/ARP/gateway-ICMP print `skipped`, loopback + self-ping still pass |
| Shell, 3 sessions | `python tools/test_shell.py` | 131 checks: kernel-shell battery, first-boot registration + login/scripting/toolbox/network, password persistence across poweroff |
| Everything | `python build.py verify` | the three kernel gates (2-CPU/1-CPU/no-NIC) and the shell suite in order; non-zero if any stage fails |

A kernel pass requires all of: QEMU exit code 1, `NOVIX-BOOT-OK`,
`GATES-OK`, `KTEST SUMMARY: N/N passed, 0 failed`, and the expected
online CPU count. On failure the serial tail is printed and the full log
stays in `build/serial.log`. `NOVIX_QEMU_TRACE=1` additionally keeps a
QEMU instruction trace; a guest death preserves `build/crash_dump.log`.

These counts are local, reproducible validation -- not an external
score. `python build.py verify` also runs the syscall-reference check
(`tools/check_syscalls.py`) before the three serial gates.

## Repository layout

```
os/                     ← the real OS (Novix)
├── kernel/             boot.S (long-mode trampoline), GDT/IDT, isr, timer,
│                       PMM, heap, scheduler, tasks, syscalls, ELF64 loader,
│                       signal, console, shell, ktest
│   ├── include/        kernel headers (task, sched, smp, percpu, spinlock…)
│   ├── mm/             VMA address spaces, swap (kswapd)
│   ├── smp/            MP-table parsing, LAPIC/IOAPIC, AP startup, IPIs
│   ├── fs/             VFS core, path resolution + mount table, ramfs,
│   │                   devfs, procfs (v1.1.8), pipes, FAT32 (LFN read+write)
│   ├── drivers/        unified driver model, ATA PIO disk, CMOS RTC
│   ├── net/            PCI scan, e1000, ARP/IPv4/ICMP/UDP, UDP sockets (v1.3.0)
│   └── paging.rs       four-level page tables — the Rust module
├── user/               ring3 programs: crt0, ulib (malloc/printf/syscalls),
│                       hello, spawner, forker, forkacct, execer,
│                       malloctest, sigtest, masktest, pipetest, memhog,
│                       the login world (getty, login, osh, id, whoami,
│                       who, passwd, useradd, cat, touch, uidtest, euidtest)
│                       the file/system toolbox (ls, pwd, rm, cp, mv, mkdir,
│                       rmdir, date, sleep, uname, clear, env) and the text
│                       toolbox (wc, head, tail, which, find, cut), plus the
│                       scripting tools (echo, grep, init, iotest), the
│                       thread programs (thread_hello, threadmix, smpvm) and
│                       the network tools (ping, nc, v1.3.0)
├── tools/              build helpers: ramfs image packer, FAT32 image
│                       maker, shell test driver, syscall-doc checker,
│                       ELF/symbol inspectors
├── spike/              v0.3.0 boot-approach spike — the QEMU `-kernel`
│                       ELF64 loading probe that chose Multiboot1 + a.out-kludge
├── docs/DESIGN.md      architecture document (Chinese)
├── docs/DESIGN.en.md   architecture document (English edition)
├── docs/syscall.md     the 57-entry syscall reference (CI-checked)
├── docs/driver-writer-guide.md   how to add a /dev driver
├── grub.cfg            GRUB menu staged into novix.iso by `build.py iso`
├── build.py            build / image / run / test / verify / iso / clean (-smp N)
└── Makefile            convenience wrapper (make run / test / test1 / shell)
tools/                  ← bundled Windows toolchains: zig, qemu-system-x86_64
src/                    ← the original Linux kernel module (historical)
test/                   ← original module test programs (historical)
docs/                   ← original module API docs (historical)
examples/, scripts/     ← original module examples & shell scripts (historical)
makefile, .gitlab-ci.yaml, create_zip.sh, final_verify.sh
                        ← original module build / CI / packaging (historical)
DESIGN.md               cross-version contracts: address space, signals,
                        syscall ABI, SMP invariants (Chinese)
ROADMAP.md / CHANGELOG.md  per-version plan and history (Chinese)
```

Everything outside `os/` except the root-level `DESIGN.md` /
`ROADMAP.md` / `CHANGELOG.md` / `README.md` and the bundled `tools/`
toolchains belongs to the original kernel-module project and is kept
only for history. Each of those files carries a `[历史归档]` banner at
the top pointing back to the current entry points.

The original kernel module is kept for history and comparison. It was an
honest teaching artifact — but a simulator: it faked PCBs, faked context
switches, faked memory. Novix replaces every "fake" with the real thing.
See `os/docs/DESIGN.md` for the module → OS mapping table.

## Design highlights

- **One frame to switch them all.** Every interrupt, exception, and syscall
  enters through a stub that builds a uniform 22-qword `pt_regs` frame.
  `isr_handler()` returns the stack pointer of whichever task should
  resume next — so a single `iretq` at the end is simultaneously "return
  from interrupt" and "context switch". New tasks start life as a
  hand-built fake frame.
- **C + Rust in one kernel.** The paging subsystem is a `no_std` Rust
  static library (`paging.rs`, target `x86_64-unknown-none`) linked
  beside the C objects — type-safe PTE flags, four-level walk, COW
  cloning, per-page refcount hooks. Everything else stays C for
  teaching clarity.
- **Honest memory.** Kernel low 2 MiB is identity-mapped with large pages
  and shared into every user page directory (syscalls dereference user
  pointers directly). User code loads at 0x40000000, the sbrk heap grows
  to 0x80000000, anonymous mmap allocates above that, the stack tops at
  0x7FFFFFFFE000. Faults on not-yet-touched or COW pages resolve in the
  kernel for *both* privilege levels — demand paging and COW are not
  ring3-only tricks.
- **Ownership, not hope.** Each task carries an `on_cpu` field: parked
  (-1) or owned by a core. A task is pickable only while parked, and the
  owner parks it in the same critical section where it picks the next
  task — which is what makes "sleeping task stolen by another core while
  still on the first core's stack" structurally impossible.
- **Locks with a written law.** `sched_lock > fs/pipe > pmm/heap >
  console`, leaf locks never nest, irqsave variants are the default
  (cli/sti protects only the local core on SMP).
- **Input that doesn't lie.** Console input works over both PS/2 and
  serial, merged into one ring buffer with interrupt-safe draining and a
  polling fallback — so automated tests never lose keystrokes. Tab
  completion and command history ride on top.
- **Files that outlive the kernel.** The build also emits a 64 MiB
  FAT32 image on the emulated IDE disk; with `root=/dev/hd0` it takes
  over as the real root (ramfs keeps only /dev and /tmp), and the
  power-cycle self-test re-mounts the same disk in a fresh instance to
  prove the data reached the platter. Drivers register through one
  model (probe → init → /dev node), and the CMOS RTC backs a real
  `date`.

## How Novix still differs from a real OS

Novix is a real OS in the mechanical sense — it boots, it preempts, it
switches rings, it runs on several cores at once. Measured against a
production OS such as Linux, substantial gaps remain. They are listed
here honestly (the same spirit that removed the original module's fake
subsystems rather than keeping them):

| Area | Real OS (e.g. Linux) | Novix 1.3.0 today |
|---|---|---|
| Process creation | `fork()`/`exec()`/COW, threads | fork/exec/COW **and threads** (v1.2.0: `clone(CLONE_VM)` with a reference-counted shared address space, per-mm fault/brk locking, ulib pthread create/join/mutex/exit) — no CLONE_FILES/CLONE_SIGHAND granular sharing |
| File system | VFS + persistent file systems (ext4, FAT…) | VFS/ramfs/devfs/**procfs** + **FAT32 persistent root** (LFN, power-cycle tested); `rename(2)`/`rmdir(2)` done (empty-directory rmdir only), no `mkdir -p`-style recursive helpers, no fsck; permission bits enforced (owner/group/world + root bypass) but only fixable at boot (FAT stores no Unix bits) |
| Virtual memory | demand paging, COW, swapping, `mmap`, `brk` | demand paging / COW / swap / anon-mmap / 32 KiB guarded user stack done; no reverse mappings, no file-backed mmap, no THP |
| IPC & signals | signals, pipes, shared memory, sockets | signals + pipes + **UDP sockets** (v1.3.0, a socket is an ordinary fd); no shm/TCP |
| SMP & locking | per-CPU runqueues, RCU, preemptible kernel | one global runqueue (fine at this scale); spinlocks only; kernel not preemptible in the strict sense |
| Device drivers | unified driver model, disk, network, USB, GPU | VGA text, COM1, PS/2, PIT/LAPIC, ATA disk, RTC, **e1000 NIC** (v1.3.0, polled) behind one unified driver model (/dev registry); no USB/GPU |
| Syscalls | 300+ | 57 |
| Security | users, permissions, capabilities, LSM, ASLR | users & login done ((euid,egid,ruid,rgid), SUID exec, POSIX permission checks incl. `access(2)`, PBKDF2-HMAC-SHA256 login chain); no capabilities/LSM/ASLR |
| Platform | UEFI/ACPI, real hardware | QEMU `-kernel` is the tested path; `build.py iso` emits a GRUB multiboot ISO (host-tool gated, untested on bare metal); `poweroff` relies on the isa-debug-exit device |
| Network | full TCP/IP stack | ARP/IPv4/ICMP/UDP + e1000 (v1.3.0); no fragmentation, no TCP, no DHCP/DNS, RX is a 10 ms poll rather than an interrupt |
| Time | HPET/RTC wall clock, timezones | monotonic per-core tick + RTC wall clock (`date`, local time); no timezones |

These gaps are exactly what the roadmap is about: 1.4 (TCP and the
socket-VFS merge), 2.0 (the architectural break). procfs landed in 1.1.8,
threads and job control in 1.2.0, and the network bite (e1000 + UDP) in
1.3.0. See `ROADMAP.md`.

## Capacity & hard limits

| Resource | Limit |
|---|---|
| CPUs | 4 (`SMP_MAX`; the test matrix runs 2 and 1) |
| Physical RAM | 128 MiB (QEMU `-m 128M`) |
| Tasks | 64 slots total, including idle and threads |
| Open files per task | 16 (`TASK_MAX_FD`) |
| Kernel stack | 16 KiB per task |
| User stack | 8 pages (32 KiB) with an unmapped guard below |
| argv / envp | 8 / 16 entries |
| Pipe buffer | 4 KiB per pipe |
| Swap | 1024 slots (4 MiB) |
| FAT32 disk | 64 MiB, LFN read + write |
| Syscalls | 57 |
| Signals | 1..31 |
| User programs | 55 |
| UDP sockets | 8 (4-deep RX queue each, 512-byte datagrams) |
| Network address | static 10.0.2.15/24, gateway 10.0.2.2 (QEMU user-net) |

Limits worth knowing before extending it:

- one global runqueue; the kernel is not preemptible and has no RCU;
- no file-backed mmap, reverse mappings, ASLR or SMEP/NX;
- FAT stores no Unix permission bits (a boot-time fixup rebuilds them);
- QEMU `-kernel` is the tested path; `build.py iso` is host-tool gated
  and untested on bare metal; `poweroff` relies on `isa-debug-exit`.

## AI use

Novix is developed with AI assistance, and the repository records it
instead of hiding it:

- **Coding agents**: code, tests and documentation are written and reviewed
  in AI pair-programming sessions — TraeCode's coding agent
  (DeepSeek-V4.1-Flash) as the main driver, with GPT-6.3 Astra contributing
  additional review and drafting.
- **Human-owned decisions**: architecture, scope, version gates and final
  acceptance stay with the maintainer. No matter who (or what) wrote a
  change, it must pass the same `build.py verify` gate before it lands.
- **Verification over trust**: assertions, serial-marker gates, QEMU
  instruction traces and the 131-check shell suite exist because generated
  code is only as good as the evidence behind it. Defects found this way —
  including the exec page-directory ordering fault that caused an
  intermittent triple fault — are documented in [CHANGELOG.md](CHANGELOG.md).
- AI-generated code and text can still be wrong; issues and corrections are
  welcome.

## Read next

If you are new to the code, read in this order:

1. [DESIGN.en.md](os/docs/DESIGN.en.md) — architecture, address-space
   contract and SMP invariants.
2. [syscall.md](os/docs/syscall.md) — the 57-entry ABI (CI-checked
   against the header).
3. [driver-writer-guide.md](os/docs/driver-writer-guide.md) — adding a
   `/dev` driver.
4. [ROADMAP.md](ROADMAP.md) and [CHANGELOG.md](CHANGELOG.md) — what is
   planned and what changed.
5. [improvement-plan.md](os/docs/improvement-plan.md) — the v1.3 → v1.4
   execution plan and remaining debt.

## License

GPLv3 — see [LICENSE](LICENSE).
