# Novix —— 从内核模块长出来的真实操作系统

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://www.gnu.org/licenses/gpl-3.0)

[English](README.md) | 简体中文

**概览：** 57 个系统调用 · 60/60 项内核门禁（含无网卡回退）·
131 项 shell 检查 · 四级页表 · 双核 SMP · e1000 + UDP/ICMP · GPLv3

**Novix 受 Linux 的 PCB 进程管理模型启发**，并在此基础上
继续发展。本仓库最初是一个 Linux 内核模块（`src/`），它*模拟* PCB 风格
的进程管理——假的 PCB、假的上下文切换、假的内存。后来它长成了
**Novix**：一个真实可启动、多任务、**多核**的操作系统，直接运行在 QEMU
的裸机上——真实的引导、真实的中断、真实的页表、真实的 ring3 用户程序、
真实的自旋锁，原模块里每一个"假"都被换成了真东西。

```
    _   __
   / | / /___ _____  __
  /  |/ / __ `/ __ \/ /
 / /|  / /_/ / /_/ /  \
/_/ |_/\__,_/\____/_/\_\
Novix 1.3.0 -- a real OS, grown out of a kernel module
```

> 本文是 [README.md](README.md) 的中文版；技术细节以英文版和
> `DESIGN.md` 为准。

## 演示视频链接
《从光盘启动到进程回收》
https://www.alipan.com/s/FNN9BAJUSHK
提取码: s9x4

《NovixOS v1.3.0真机演示》
https://www.alipan.com/s/tipvWB9G1aD
提取码: 50ci
## 走向 1.3.0 的这条路

Novix 不是一次成型，而是经过 23 个版本逐步长出来的：每一版收口一个
子系统，每一版都只有在门禁全绿时才收版。下面的数字是该版本发布时的
账目（内核自测 · shell 检查）。

### 2026-08 → 2026-09：先证明它是真内核

- **v0.1.0 —— 真实内核。** 用可启动的 i386 OS 取代模拟的内核模块：
  Multiboot、GDT/TSS/IDT/PIC/PIT、5 种调度策略 + 老化的抢占式多任务、
  位图物理分配器、内核堆、ring3 ELF32、10 个系统调用、`waitpid` 僵尸
  回收，以及 PS/2 + 串口 shell。*（10）*
- **v0.1.1 —— 一个进程死亡不再等于整机死亡。** ring3 异常只杀肇事
  进程（退出码 `128+signo`），只有内核态异常才 panic；`kill`、`ps`
  分级 `klog` 到位，并加入故障注入程序与最早的 shell 自动化。
  *（13 · 12）*
- **v0.2.0 —— 程序离开内核镜像。** VFS（inode/file 两张操作表）、
  ramfs + devfs、每任务 fd 表，`spawn` 改为从 `mkramfs.py` 打包的
  initrd 里加载 `/bin/<name>`。*（18 · 21）*
- **v0.3.0 —— x86_64 长模式与第一个 Rust 模块。** 长模式蹦床、64 位
  ELF 加载器、22 qword 的 `pt_regs`，以及 `paging.rs` 里的四级页表
  （`no_std` Rust 静态库）。上一版全部测试**原样零修改**通过——这是
  移植成功最硬的证据。*（18 · 21）*

### 2026-09 → 2026-10：长出一套 Unix 进程模型

- **v0.4.0 —— fork/exec 与写时复制。** 每页引用计数、COW PTE、共享
  打开文件描述、pid 复用规则，以及 `spawner`/`forker`/`forkacct`/
  `execer` 四个程序证明隔离与页账目。*（22 · 25）*
- **v0.5.0 —— 信号、用户堆与管道。** `sbrk` + 用户态 malloc/free、
  信号 1..31 与 sigreturn 蹦床、信号屏蔽、带 `EAGAIN` 重试语义的管道、
  `WNOHANG`、shell Ctrl+C，以及第一版行编辑（Tab 补全、16 条历史）。
  *（27 · 32）*
- **v0.6.0 —— 按需分页与交换。** 有序 VMA、FILE/ANON/swap-in 三条
  缺页路径（两种特权级都解析）、4 MiB 槽池上的 kswapd clock 算法、
  匿名 `mmap`/`munmap`、`mem -v` 计数。*（30 · 42）*
- **v0.7.0 —— SMP。** MP 表拓扑发现、AP 蹦床（INIT-SIPI-SIPI）、
  每 CPU GDT/TSS/`%gs`、LAPIC 定时器与 IPI、有明文锁序的自旋锁、
  全局运行队列 + `on_cpu` 所有权协议、范围式 TLB shootdown。
  *（34 · 45）*
- **v0.8.0 —— 活过断电的磁盘。** ATA PIO（LBA28、MBR）、支持 LFN
  读写的 FAT32、统一驱动模型 + `/dev` 注册表、CMOS RTC、FAT32 持久
  根；断电测试在全新实例里重挂同一块盘。*（38 · 50）*
- **v0.9.0 —— 用户与登录。** PCB 里的 uid/gid/ruid、SUID exec、
  POSIX owner/group/world 权限检查 + FAT 启动期权限修复，以及
  `/etc/inittab` 驱动的 `init → getty → login → sh` 登录链（加盐
  SHA-256 shadow）。11 个系统调用（27-37）和 8 个命令让"你是谁"
  真正成立。*（41 · 66）*

### 2026-10 → 2026-12：变成一台能用的系统

- **v1.0.0 —— 脚本化 shell，以及先问"你是谁"的开机。** osh 带来管道、
  重定向、后台作业、变量与 `$?`；`dup2`（38）与调试报告系统调用
  （39-41）完成接线；用户态 init 读取 `/etc/init`；登录后打印
  `/etc/motd`；出现 ISO 目标；磁盘出厂**零账户**，首启进入两步注册
  向导。*（43 · 78）*
- **v1.1.0 —— 日常工具箱。** `getdents`/`unlink`/`datetime`（42-44）
  把 `ls`、`pwd`、`rm`、`cp`、`mv`、`date`、`sleep`、`uname`、`clear`
  带进 `/bin`，osh 增加 `history`。*（46 · 96）*
- **v1.1.1 —— 行编辑像个正常系统。** 两个 shell 都支持方向键、
  Home/End、Ctrl-U/Ctrl-W 与历史召回；堆起点改为动态，修掉内核镜像
  变大导致的启动期双重故障。*（46 · 105）*
- **v1.1.2 —— 真正的文件操作。** VFS、ramfs、FAT32 全线支持
  `rename(2)`/`rmdir(2)`（45/46）；`mv` 走改名快路径、跨挂载回退；
  修掉 `mkdir` 属主错误。*（47 · 109）*
- **v1.1.3 —— 凭据加固。** PBKDF2-HMAC-SHA256（轮数按行存储）、
  登录时自动升级旧哈希、`login` 检查降权返回值（经典 CVE 位）。
  *（48 · 109）*
- **v1.1.4 —— 结构性的栈保护。** 8 页用户栈 + 下方永不映射的守护页，
  mmap 分配器被限制在栈下，无限递归以干净的 SIGSEGV 结束。
  *（49 · 110）*
- **v1.1.5 —— 环境变量成真。** exec ABI 增加 NULL 结尾 `envp`，
  crt0 发布 `environ`，osh 支持 `export` 与 `$PATH` 查找，新增
  `/bin/env`。*（49 · 113）*
- **v1.1.6 —— 文本工具箱。** `wc`、`head`、`tail`、`which`、`find`、
  `cut`，全部在用户态用现成系统调用实现。*（49 · 119）*
- **v1.1.7 —— 完整的身份模型。** (euid, egid, ruid, rgid) 拆分、
  `setreuid`/`setregid`（47/48）与 `access`（49），遵循 POSIX
  降权/恢复规则。*（50 · 119）*
- **v1.1.8 —— procfs。** 只读 `/proc` 提供 `uptime`、`version`、
  `meminfo`、`cpuinfo`，每次读取现生成——原模块里假的
  `/proc/procman` 终于成真。*（51 · 122）*
- **v1.2.0 —— 线程与作业控制。** `clone(CLONE_VM)` + 引用计数的
  (mm, page_dir) 对 + 每 mm 锁、最小 pthread（`create`/`join`/
  `exit`/`mutex`）、`setpgid`/`getpgrp`（51/52），Ctrl+C 按控制台
  前台组路由。随后一轮性能优化：字宽拷贝、单遍目录枚举、FAT O(1)
  追加、fork 单次 CR3 重载、范围 TLB shootdown。*（52 · 126）*
- **v1.2.1 —— 维护基线。** 交互盘/测试盘/shell 盘隔离；门禁不再只看
  退出码而是校验串口标记；`build.py verify` 串起整套矩阵；`sigreturn`
  帧校验；TLB shootdown 改 64 项环形队列；#DF 使用 IST 独立栈。
  *（53/52 · 126）*

### 2026-12：第一口网络

- **v1.3.0 —— e1000 + 最小协议栈。** PCI CF8/CFC 扫描、e1000
  （82540EM）+ DMA TX/RX 环、ARP 缓存、IPv4、ICMP echo、UDP，以及
  `socket`/`bind`/`sendto`/`recvfrom`/`ping`（53-57）；`/bin/ping`
  与 `/bin/nc`；无网卡也能正常启动。发布后的修复轮（2026-12-14）
  解决了阻塞 `ping` 时 Ctrl-C 失效、`jobs` 的 pid 显示、过期交互盘
  启动与 ping 计数静默截断——并用 QEMU 指令 trace 定位了一个偶发
  `exec` 三重故障（旧页目录在 CR3 切换前被释放），现在由顺序契约和
  fail-fast 自检双重守护。*（60/60/60 · 131）*

## 1.3.0 更新了什么

- **网卡驱动。** PCI CF8/CFC 扫描探测 e1000（8086:100E）；BAR0 复用
  boot.S 既有的 [3 GiB, 4 GiB) 恒等映射；复位、EEPROM MAC、CTRL.SLU
  建链、8 项 TX/RX DMA 环；`netd` 内核线程轮询收包（v1.3 不做 RX
  中断，中断/NAPI 下半部留给 v1.4）。
- **最小协议栈。** ARP 请求/应答 + 缓存、IPv4（不分片、无选项）、
  ICMP echo、UDP 收发；目标为本机地址的 UDP 直接回环。
- **socket 系统调用。** SOCKET(53)/BIND(54)/SENDTO(55)/RECVFROM(56)/
  PING(57)。socket 是普通 fd（`close(2)` 释放）；sendto/recvfrom 的
  五参数走 `rdi/rsi/rdx/r10/r8`；ARP 未解析返回 -2，ulib 重试。
- **工具。** `/bin/ping`（ICMP echo，默认网关 10.0.2.2）与 `/bin/nc`
  （UDP 回环自检 + 单发收发）。
- **无网卡也能启动。** `net_init()` 如实打印 `network disabled`；
  gate K 的硬件项打印 skipped 而不是失败；`test -nonet` 用
  `-nic none` 专门验证这条回退。
- **版本对齐。** 启动横幅、`uname`、getty、GRUB 和文档统一报告 1.3.0。
- **发布后修复（2026-12-14）。** Ctrl-C 现在能打断阻塞在 ping 系统
  调用里的程序；`jobs` 保留已完成作业的真实 pid；`build.py run`
  拒绝过期的交互盘；`ping` 会说明计数上限；exec 页目录顺序缺陷已
  修复并加了 fail-fast 自检。

完整列表见 [CHANGELOG.md](CHANGELOG.md)。

## 已经真正跑通的功能

| 子系统 | 状态 | 细节 |
|---|---|---|
| 启动 | ✅ | x86_64 长模式；Multiboot 1 + a.out-kludge，通过 QEMU `-kernel` 加载 ELF64 内核（不依赖 GRUB/ISO）；VGA 文本 + COM1 串口控制台 |
| SMP（v0.7.0） | ✅ | MP 表拓扑发现、AP 蹦床（INIT-SIPI-SIPI）、每 CPU GDT/TSS + `%gs` 锚点、每核 LAPIC 定时器、有文档锁序的自旋锁、TLB shootdown IPI，以及 `on_cpu` 任务所有权协议——堵住了睡眠/唤醒任务被别的核偷走的竞态 |
| 中断 | ✅ | IDT64 门、IOAPIC/LAPIC 投递（8259 已停用）、LAPIC 定时器作为每核抢占源（PIT 保留为 BSP 校准基准） |
| 内存 | ✅ | 带页引用计数的位图物理分配器、空闲链表内核堆、**四级页表（Rust 模块）**、按需分页（FILE/ANON/swap-in 缺页路径）、写时复制 `fork`、kswapd 内核线程驱动的 clock 算法 swap、匿名 `mmap`/`munmap` |
| 多任务 | ✅ | 每核抢占；`sched_lock` 保护一个全局运行队列；5 种策略（PRIORITY / RR / FCFS / EDF / RMS）运行时可切换；aging 防饿死；sleep/wait/zombie 状态 |
| 用户态 | ✅ | ring3 ELF64 加载器、每进程地址空间、`sbrk` 堆 + 用户态 malloc/free、`int 0x80` 系统调用（57 个，含 `dup2`/`getdents`/`unlink`/`datetime`/`rename`/`rmdir`/`setreuid`/`setregid`/`access`/`socket`/`bind`/`sendto`/`recvfrom`/`ping`）、用户栈上的 NULL 结尾 `argv`/`envp`（argc/envc 由内核扫描得出）、`waitpid`/僵尸回收、孤儿重挂 |
| IPC 与信号 | ✅ | 信号 1..31（捕获/屏蔽/sigreturn 蹦床，SIGKILL 不可屏蔽）、管道（环形缓冲 + EOF/EPIPE）、进程组 + **Ctrl+C 向前台作业组发 SIGINT**（v1.2.0：osh 作业在 Ctrl+C 下存活，后台与 shell 本身都安全） |
| 文件系统 | ✅ | VFS（inode/file/file_operations 分层）、ramfs、devfs（`/dev/console`、`/dev/null`）、只读 **procfs**（`/proc`，v1.1.8：`uptime`/`version`/`meminfo`/`cpuinfo`，每次读取现生成）、挂载表（遮蔽 + readdir 合并）、**FAT32 持久根**（LFN 读写，`root=/dev/hd0` 启动）、每任务 fd 表 + 每任务 cwd、initrd 打包的 `/bin`（55 个程序） |
| 网络（v1.3.0） | ✅ | PCI 扫描 + e1000（82540EM，MMIO + DMA 环）、ARP 缓存、IPv4、ICMP echo、UDP；`netd` 轮询收包；UDP socket 走 fd 表；`/bin/ping` 与 `/bin/nc`；无网卡时照常启动（回环仍可用） |
| 存储、驱动与时钟（v0.8.0） | ✅ | ATA PIO 磁盘（IDENTIFY、LBA28、MBR 分区、FLUSH CACHE）、统一驱动模型（probe → init → `/dev` 注册：console/null/zero/hd0）、CMOS RTC 墙钟 + `date`；断电测试会在全新实例里重新挂载同一块盘，证明数据真的落盘 |
| 用户与登录（v0.9.0） | ✅ | PCB 中的 (euid, egid, ruid, rgid) 身份（fork 继承、exec 保留，v1.1.7）、VFS 里 POSIX owner/group/world 权限检查（root 绕过，`access(2)` 按*真实* id 判断）、FAT32 启动期权限修复、SUID exec（`/bin/passwd` 是唯一 SUID 程序）、`/etc/inittab` 驱动的 init→getty→login→osh 登录链（注销后 respawn）、**PBKDF2-HMAC-SHA256** 的 `/etc/passwd`+`/etc/shadow` 校验（v1.1.3；旧哈希在下次成功登录时升级）、TCGETS/TCSETS ioctl 关闭终端回显、`id`/`whoami`/`who`/`passwd`/`useradd` 命令；改过的密码在 FAT32 盘上掉电后仍保留 |
| 开箱注册（v1.0.0） | ✅ | 磁盘镜像出厂时**零账户**；getty 发现 `/etc/passwd` 为空后不进入 login，而是跑两步注册向导——先设 root 密码，再建第一个用户（uid ≥ 100，空用户名 = 仅 root 系统）。凭据由第一个启动机器的人创建，掉电后仍在，向导不会再次出现 |
| 故障隔离 | ✅ | ring3 异常杀死肇事进程（Unix `128+signo` 退出状态）而不是内核 panic；内核态访问用户页的 #PF 会为两种特权级解析 COW/按需缺页 |
| Shell | ✅ | 串口/键盘上的交互式内核 shell（退格、Tab 补全、↑/↓ 历史、Ctrl+C）保留为 `console=debug` 急救通道；登录世界运行 **osh**（v1.0.0） |
| osh 脚本（v1.0.0） | ✅ | 用户态 shell：管道（fork+exec+dup2 接线）、重定向 `>` `>>` `<`、后台作业 `&` + `jobs`/`wait`、shell 变量 `$VAR`/`$?`/`$pid`、`#` 注释；调试内建 `ps`/`cpus`/`mem [-v]`/`upt`/`kill` 基于只读系统调用 39-41；验收命令 `cat /etc/motd` → `grep Novix` → `/tmp/x` 端到端跑通 |
| 交互工具箱（v1.1.0） | ✅ | 日常文件/系统命令都在 `/bin`，可直接从 osh 运行：`ls`（SYS_GETDENTS，与内核 shell 列表逐字节一致，边界处检查目录 R 权限）、`pwd`、`rm`（SYS_UNLINK）、`cp`、`mv`、`mkdir`、`rmdir`、`date`（SYS_DATETIME，内核格式化的 RTC 行）、`sleep`、`uname`、`clear`（ioctl TCCLEAR）、`env`；osh 新增 `history` 内建和如实的 `help` |
| 交互编辑（v1.1.1） | ✅ | ↑/↓ 历史召回、←/→/Home/End 光标移动、内核 shell 与 osh 都支持 Ctrl-U/Ctrl-W；PS/2 与串口转义序列在内核输入层统一解码为共享逻辑键码 |
| 文件操作（v1.1.2） | ✅ | `rename(2)`/`rmdir(2)`（系统调用 45/46）覆盖 VFS、ramfs 和 FAT32；`mv` 优先走改名快路径，跨挂载时回退为复制+删除；FAT 的 `unlink` 拒绝目录，因此 `rmdir` 是唯一的目录删除路径 |
| 凭据加固（v1.1.3） | ✅ | PBKDF2-HMAC-SHA256（4096 轮，轮数按 shadow 行存储）；旧式加盐 SHA-256 行在下次成功登录时重哈希；login 会检查降权调用的返回值 |
| 栈保护（v1.1.4） | ✅ | 8 页（32 KiB）用户栈；栈下方页面永不映射，mmap 分配器被限制在栈下方，因此无限递归会得到干净的 SIGSEGV，而不是静默破坏 |
| 环境变量（v1.1.5） | ✅ | exec 携带 NULL 结尾的 `envp`（新栈上布局为 `[argc][argv][envp][strings]`），crt0 发布 `environ`，osh 支持 `export`（赋值与 shell 局部变量区分）和 `$PATH` 查找，`/bin/env` |
| 文本工具箱（v1.1.6） | ✅ | `wc`、`head`、`tail`、`which`、`find`、`cut`——纯用户态，建立在已有的 `read`/`stat`/`getdents`/`environ` 上 |
| 完整身份（v1.1.7） | ✅ | (euid, egid, ruid, rgid) 拆分、`setreuid`/`setregid`（47/48）和 `access`（49）；POSIX setuid/setgid 的降权与恢复规则，使 SUID 程序可以暂时丢掉特权并询问"*真实*调用者能不能做这件事？" |
| procfs（v1.1.8） | ✅ | 只读合成 `/proc`，含 `uptime`、`version`、`meminfo`、`cpuinfo`，每次读取实时生成；完全没有写路径——原模块里假的 `/proc/procman` 在这里成真 |
| 线程与作业控制（v1.2.0） | ✅ | `clone(2)` + `CLONE_VM`——线程共享一份带引用计数的 (mm, page_dir)，各自拥有内核栈；每 mm 锁让共享 CR3 上的 fault/sbrk/kswapd 在 SMP 下安全；ulib 里的最小 **pthread**（`create`/`join`/`exit`/`mutex`，`/bin/thread_hello` 展示两个线程同时在两个 CPU 上跑）；`setpgid`/`getpgrp`（51/52）；osh 的每个作业一个进程组，控制台前台组（ioctl `TCSETPGRP`）决定 Ctrl-C 的 SIGINT 目标——前台作业死亡（状态 130），后台作业和提示符存活 |
| 内核快路径（v1.2.0 性能轮） | ✅ | 字宽 `memcpy`/`memset`/`memmove`（`rep movsq`/`stosq`）、`rep insw`/`outsw` ATA PIO、单遍目录枚举（`vfs_dir_foreach`——过去列目录会为每个条目重扫一遍，FAT 上是 O(entries²)）、FAT32 通过链尾缓存实现 O(1) 追加 + 整簇直接 I/O 到调用者缓冲（整簇无 bounce copy、无读改写）、`fork` 从逐页 `invlpg` 改为一次 CR3 重载、64 项范围 TLB shootdown 环形队列（每段一次广播；落后的 CPU 直接全量刷新而不是丢范围）、O(1) `pmm` 位扫描 + 堆空闲计数，以及一次遍历的退出清理（在页表遍历中释放 swap 槽） |
| init 与用户态基础设施（v1.0.0） | ✅ | `/bin/init` 读取 `/etc/init`（一次性行 + 一个受监督的 `respawn` 服务，SysV 规则）、登录后显示 `/etc/motd`、`/bin` 里的 `echo`/`grep`；ISO 构建目标（`build.py iso`，GRUB multiboot 菜单，依赖宿主工具）；文档集：`docs/syscall.md`（57 条，CI 与头文件校验）、`docs/driver-writer-guide.md`、`docs/DESIGN.en.md` |
| 测试 | ✅ | 双核 60 项内核自测、单核 60 项、无网卡 60 项（网络硬件项如实 skip）+ 131/131 项串口自动化 shell 检查，覆盖三个真实会话：内核 shell 回归、首启注册 + 登录/脚本/工具箱/网络冒烟、注册账户掉电存续 |

测试断言的是可观察行为，不是打印字符串：四种策略下的调度*顺序*、跨
CPU 执行证据（六个线程循环让出，必须共同覆盖两个核，且每个
线程通过 `%gs` 始终看到自己的 pid）、必须精确的 10 万次自旋锁竞争计数、
fork/COW 隔离与页记账、信号捕获/屏蔽往返、管道数据完整性、强制水位
swap 往返并断言 TLB shootdown IPI 计数，FAT32 写/读/删除往返——
其断电证明会在全新实例中重新挂载同一块盘，RAM 状态骗不过重挂载；
网络侧则验证校验和、UDP 回环、socket fd 全路径，并在 QEMU user-net
下真实收到网关的 ARP 应答与 ICMP echo reply。

## 快速开始

依赖：Python 3、QEMU（`qemu-system-x86_64`）、`zig`（Windows 下已随
`tools/` 打包）以及带 `x86_64-unknown-none` target 的 Rust 工具链。
构建脚本会自动发现 `tools/` 下打包的工具。

```bash
cd os

python build.py              # 构建内核 + 用户程序（保留交互盘）
python build.py image        # 同时重建交互 FAT32 盘（清空账户）
python build.py test         # 无头自测：双核 60 项；校验串口标记
python build.py test -smp 1  # 单核回归（60 项）
python build.py test -nonet  # 无网卡启动回退（-nic none）
python build.py verify       # 全套矩阵：双核、单核、无网卡和 131 项 shell 检查
python build.py run -smp 2   # 交互启动：进入登录世界（默认 2 CPU；单核用 -smp 1）
python tools/test_shell.py   # 三个真实串口会话上的 131 项自动检查
                             # （NOVIX_QEMU_TRACE=1 另存 QEMU 指令 trace）
python build.py iso          # 通过 grub-mkrescue 生成 novix.iso（需 grub-pc-bin + xorriso）
```

`build.py test` 和 `tools/test_shell.py` 使用各自的一次性磁盘
（`build/test-hd.img`、`build/shell-hd.img`）；只有
`python build.py image` 会重写交互盘 `build/novix-hd.img`。若交互盘
比用户态源码旧，`python build.py run` 会拒绝启动（新内核配旧 `/bin`
会出现 `uname`/motd 版本不符、缺 ping/nc 等工具）；先 `image` 重建，
或加 `-allow-stale` 强行启动。

镜像出厂时**没有任何账户**。第一次启动会进入两步注册向导：设置 root
密码，然后创建你的用户（用户名留空 = 仅 root 系统）。注册完成后进入
正常登录世界——用 `root` 或你的用户登录，即可使用完整 shell（`cd`、
`logout`、`/bin` 程序）。使用内核参数 `console=debug` 启动会跳过
getty，直接进入内核调试 shell（shell 测试的第 1 个会话就是它）。

首次启动示例（`python build.py run`，2 CPU）：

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

### 用户态与内核态

Novix 严格区分 x86 的两种特权级，并提供两个不同的交互世界。内核代码始终运行在 ring0；用户程序运行在 ring3，通过 `int 0x80` 系统调用进入内核。

| | 用户态（ring3） | 内核态（ring0） |
|---|---|---|
| 进入方式 | `python build.py run -smp 2` → `init → getty → login` → `osh` | QEMU 启动参数加 `console=debug` → 自检 → 内核调试 shell |
| 提示符 | `root@novix:/root#` 或 `<user>@novix:/home/<user>$` | `novix>` |
| 运行内容 | `osh` 以及 `/bin` 下的 ELF64 用户程序 | 内核代码；shell 命令直接查看或控制内核状态 |
| 特权边界 | 57 个系统调用（`int 0x80`）检查用户指针并执行权限校验 | 已处于内核内部 |
| 出错时 | ring3 异常只杀掉出错的进程（退出状态 `128+signo`） | 内核态故障 panic |
| 典型命令 | `help`、`cd`、`export`、`ls`、`cat`、`hello`、`thread_hello`、`ping`、`nc` | `help`、`ps`、`cpus`、`mem -v`、`spawn NAME`、`policy N`、`kill PID [SIGNO]`、`uptime`、`poweroff` |

`osh` 里也有 `ps`、`cpus`、`mem -v`、`upt` 这些内建命令，但它们仍运行在 ring3：通过系统调用 39–41 获取内核生成的只读报告，并不是内核调试 shell。`spawn`、`policy` 以及内核的 `kill` **只存在于 `novix>` 内核调试 shell**；在登录世界里请直接按名字运行 `/bin` 程序（例如 `spawner`、`hello`、`thread_hello`、`fault_div`）。在两个提示符下输入 `help` 都能查看该环境真实支持的命令集。

### 交互启动流程

以下命令均在 `os/` 目录执行。

1. **构建项目。** 首次构建或想要一块干净的零账户盘时，先重建交互盘：

   ```powershell
   python build.py image    # kernel.elf + 用户程序 + 全新的 build/novix-hd.img
   ```

   `python build.py` 不带 `image` 只编译内核和用户程序，保留已有
   `build/novix-hd.img`（账户和文件保留）。`python build.py image` 会
   **清空**该盘上的账户和文件。

2. **启动登录世界。**

   ```powershell
   python build.py run -smp 2
   ```

   内核会先跑完 60 项自检（`[TEST] ... ok`，随后 `GATES-OK` 与
   `KTEST SUMMARY: 60/60 passed, 0 failed`），然后才启动
   `init -> getty`。这段自检输出是正常的，可能持续几秒到十几秒，不是
   卡死。单核用 `-smp 1`。

3. **首次启动注册。** 新生成的 `build/novix-hd.img` 没有任何账户，getty
   会进入注册向导：先输入两次 root 密码，再输入用户名（留空为仅 root
   系统），然后输入两次新用户密码。看到
   `Registration complete. Please log in.` 后 getty 重新拉起并显示
   `login:`。以后再次启动不会重复注册向导。

4. **登录与关机。** 输入用户名和密码（密码不回显），进入 osh
   （`<user>@novix:/home/<user>$`，输入 `help` 查看支持的命令）。外部
   工具都在 `/bin`：`ls` 不支持选项且只列当前目录，所以看根目录用
   `ls /`，`ll`/`la`/`dir`/`ls -a` 均不存在；在 `/root` 下 `cd bin`
   会失败，应使用 `cd /bin` 或 `ls /bin`。输入 `poweroff` 干净退出
   QEMU。若 QEMU 卡住，用串口转义：按 `Ctrl+A`、松开、再按 `X`。

5. **进入内核调试 shell（可选）。** 启动参数加 `console=debug` 会跳过
   getty，在自检后进入 `novix>` 内核调试 shell：

   ```powershell
   ..\tools\qemu-pkg\qemu-system-x86_64.exe -kernel build\kernel.elf -m 128M `
     -smp 2,sockets=2,cores=1,threads=1 -display none -device isa-debug-exit `
     -drive file=build\novix-hd.img,format=raw,if=ide,index=0,media=disk `
     -netdev user,id=n0 -device e1000,netdev=n0 -rtc base=localtime `
     -append "root=/dev/hd0 interactive console=debug" -serial stdio
   ```

   常用命令：`ps`、`cpus`、`mem -v`、`spawn NAME`、`policy N`、`uptime`、
   `poweroff`（`spawn` 可运行 `spawner`、`thread_hello`、`memhog`、
   `fault_div`、`fault_segv`、`stackovf` 等）。注意：`spawn`、`policy`、
   `kill` 只属于**内核调试 shell**（提示符 `novix>`），不是登录世界
   osh 的内建命令；在 osh 里直接按名字运行 `/bin` 程序（如 `hello`、
   `thread_hello`）。

**磁盘与过期检查：** `build.py test` 与 `tools/test_shell.py` 使用各自的
一次性磁盘（`build/test-hd.img`、`build/shell-hd.img`）；只有 `image`
会重写交互盘 `build/novix-hd.img`。若用户态源码比
`build/novix-hd.img` 新，`python build.py run` 会拒绝启动（退出码 2），
提示先执行 `python build.py image`（或加 `-allow-stale` 强行启动旧
`/bin`）。

### 测试账号（`ktest`）

普通交互盘 `build/novix-hd.img` **没有内置账户**（`demo` / `ktest` 只会在
你完成注册向导后由你创建）。固定凭据只属于 `python tools/test_shell.py`
每次启动时重建的一次性测试盘 `build/shell-hd.img`：

| 账号 | 密码 | 何时存在 / 用途 |
|---|---|---|
| `ktest` | `ktest-pass` | `tools/test_shell.py` 会话 2：注册向导创建该 uid=100 用户（`/home/ktest`）；先故意输错一次密码，再用 `ktest-pass` 登录成功 |
| `ktest`（改密后） | `smoke-pw-77` | 会话 2 执行 `passwd`（当前 `ktest-pass` → 新密码 `smoke-pw-77`）；会话 3 重启后验证只有 `smoke-pw-77` 能登录 |
| `root` | `root-smoke-1` | 同一注册向导在会话 2 设置的 root 密码（测试本身不以 root 登录） |

完整跑完 `python tools/test_shell.py` 后，shell 测试盘的 `ktest` 密码是
`smoke-pw-77`（会话 3 的断言）；`ktest-pass` 是 `passwd` 改密前的初始
密码。这些测试账号不在新生成的 `build/novix-hd.img` 上——那种盘请用
注册向导创建的用户登录。若要恢复交互盘的出厂零账户状态，执行
`python build.py image`（清空账户和文件），下一次 `python build.py run`
会再次进入注册向导。

### 生成可启动 ISO（`novix.iso`）

`build.py iso` 把 `build/kernel.elf` 和 `grub.cfg` 打包成 GRUB multiboot
ISO，输出到 `build/novix.iso`。需要 `grub-mkrescue`（`grub-pc-bin` +
`grub-common`）和 `xorriso`；Windows 的 `tools/` 中没有打包这些工具。

先在宿主构建内核，再在 Linux 环境中运行 `grub-mkrescue`：

```powershell
cd d:\Projects\LINUX-REDEVELOP\os
python build.py

# 一次性安装 WSL2（Ubuntu）里的工具；发行版名以 wsl -l -v 为准
wsl -d Ubuntu-22.04 -u root -- bash -c "apt-get update -qq && apt-get install -y -qq grub-pc-bin grub-common xorriso mtools"
```

然后用下面任一种方式生成 ISO（如果仓库不在该路径，调整 `/mnt/d/...`）：

```bash
# 方式 A：在 WSL 里直接调用项目目标（WSL 内需要 python3）
wsl -d Ubuntu-22.04 -- bash -c "cd /mnt/d/Projects/LINUX-REDEVELOP/os && python3 build.py iso"

# 方式 B：手动复刻 cmd_iso（使用 Windows 侧构建的 kernel.elf）
wsl -d Ubuntu-22.04 -- bash -c "cd /mnt/d/Projects/LINUX-REDEVELOP/os && \
  mkdir -p build/iso/boot/grub && \
  cp build/kernel.elf build/iso/boot/kernel.elf && \
  cp grub.cfg build/iso/boot/grub/grub.cfg && \
  grub-mkrescue build/iso -o build/novix.iso -volid NOVIX -quiet"
```

原生 Linux 宿主装好 GRUB 工具后，直接在 `os/` 下执行
`python3 build.py iso`。

在 `os/` 下用 QEMU 启动 ISO：

```powershell
..\tools\qemu-pkg\qemu-system-x86_64.exe -boot order=d -cdrom build\novix.iso `
  -m 128M -smp 2,sockets=2,cores=1,threads=1 -display none -device isa-debug-exit `
  -drive file=build\novix-hd.img,format=raw,if=ide,index=0,media=disk `
  -netdev user,id=n0 -device e1000,netdev=n0 -rtc base=localtime -serial stdio
```

ISO 说明：

- **必须加 `-boot order=d`**：挂了 FAT 盘时 SeaBIOS 会先试硬盘，而
  `novix-hd.img` 的 MBR 没有引导代码，不优先从光驱启动会停在
  `Booting from Hard Disk...`。
- **显式指定 SMP 拓扑**（`-smp 2,sockets=2,cores=1,threads=1`）：
  裸 `-smp 2` 下 SeaBIOS 的 MP 表可能只上报 1 个 CPU。
- `grub.cfg` 有三个菜单项：默认 **run**（`root=/dev/hd0 interactive`，
  正常登录世界）、**kernel self-test**（跑完全部门禁后停机）、
  **kernel debug shell**（`console=debug`，自检后进入 `novix>`）。
  交互菜单每次启动仍会先跑完整自检套件。
- **纯 ISO 无盘启动也支持**：去掉 `-drive ...` 整行即可——内核回退
  ramfs 根，initrd 带 `/bin` 和零账户 `/etc`，首次注册向导照常运行，
  有盘相关测试如实跳过。
- 如果缺少 `grub-mkrescue`，`python build.py iso` 会明确报告并返回
  非零；QEMU `-kernel`（`build.py run` / `test`）仍是受测路径。

## 快速上手

```bash
cd os
python build.py run
```

在提示处注册 root 和普通用户，然后输入：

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

在 `sleep 30` 运行时按 `Ctrl+C`：只有前台作业死亡（状态 130），shell
提示符和后台作业都存活。输入 `poweroff` 可以干净关机。如果 QEMU 本身
卡住，使用它的串口退出组合：先按 `Ctrl+A`，松开，再按 `X`。

## 诊断与门禁

所有门禁都在 `os/` 下运行，不需要宿主测试框架：

| 门禁 | 命令 | 覆盖范围 |
|---|---|---|
| 内核，双核 | `python build.py test` | 60 项自测：PMM/堆、分页/COW/swap、调度器、信号、管道、VMA、SMP/TLB、FAT/ATA、身份、osh 接线、共享 mm 的 COW 可见性、网络（校验和/UDP 回环/socket fd/e1000/ARP/ICMP） |
| 内核，单核 | `python build.py test -smp 1` | 60 项自测；共享 mm 测试按设计跳过 |
| 内核，无网卡 | `python build.py test -nonet` | 60 项自测；e1000/ARP/网关 ICMP 项打印 skipped，回环与自 ping 仍通过 |
| Shell，三会话 | `python tools/test_shell.py` | 131 项检查：内核 shell 全套、首启注册 + 登录/脚本/工具箱/网络、密码掉电存续 |
| 全部 | `python build.py verify` | 按顺序跑完三道内核门禁（双核/单核/无网卡）和 shell；任一阶段失败即返回非零 |

内核门禁通过需要同时满足：QEMU 退出码为 1、出现 `NOVIX-BOOT-OK`、
`GATES-OK`、`KTEST SUMMARY: N/N passed, 0 failed`，且在线 CPU 数符合
预期。失败时会打印串口尾部，完整日志保留在 `build/serial.log`。
`NOVIX_QEMU_TRACE=1` 会额外保存 QEMU 指令 trace；guest 异常死亡会保留
`build/crash_dump.log`。

这些计数是本机可复现的验证，不是外部评分。`python build.py verify`
在四道串口门禁之前还会运行系统调用文档校验
（`tools/check_syscalls.py`）。

## 仓库结构

```
os/                     ← 真正的 OS（Novix）
├── kernel/             boot.S（长模式蹦床）、GDT/IDT、isr、timer、
│                       PMM、heap、调度器、任务、系统调用、ELF64 加载器、
│                       signal、console、shell、ktest
│   ├── include/        内核头文件（task、sched、smp、percpu、spinlock…）
│   ├── mm/             VMA 地址空间、swap（kswapd）
│   ├── smp/            MP 表解析、LAPIC/IOAPIC、AP 启动、IPI
│   ├── fs/             VFS 核心、路径解析 + 挂载表、ramfs、
│   │                   devfs、procfs（v1.1.8）、管道、FAT32（LFN 读写）
│   ├── drivers/        统一驱动模型、ATA PIO 磁盘、CMOS RTC
│   ├── net/            PCI 扫描、e1000、ARP/IPv4/ICMP/UDP、UDP socket（v1.3.0）
│   └── paging.rs       四级页表 —— Rust 模块
├── user/               ring3 程序：crt0、ulib（malloc/printf/系统调用）、
│                       hello、spawner、forker、forkacct、execer、
│                       malloctest、sigtest、masktest、pipetest、memhog、
│                       登录世界（getty、login、osh、id、whoami、
│                       who、passwd、useradd、cat、touch、uidtest、euidtest）、
│                       文件/系统工具箱（ls、pwd、rm、cp、mv、mkdir、
│                       rmdir、date、sleep、uname、clear、env）、文本
│                       工具箱（wc、head、tail、which、find、cut）、
│                       脚本工具（echo、grep、init、iotest）、
│                       线程程序（thread_hello、threadmix、smpvm）以及
│                       网络工具（ping、nc，v1.3.0）
├── tools/              构建辅助：ramfs 打包器、FAT32 镜像生成器、
│                       shell 测试驱动、系统调用文档校验器、
│                       ELF/符号检查工具
├── spike/              v0.3.0 引导方案原型 —— 选择 Multiboot1 +
│                       a.out-kludge 的 QEMU `-kernel` ELF64 加载探针
├── docs/DESIGN.md      架构文档（中文）
├── docs/DESIGN.en.md   架构文档（英文版）
├── docs/syscall.md     57 条系统调用参考（CI 校验）
├── docs/driver-writer-guide.md   如何添加 /dev 驱动
├── grub.cfg            由 `build.py iso` 放进 novix.iso 的 GRUB 菜单
├── build.py            build / image / run / test / verify / iso / clean（-smp N）
└── Makefile            便捷封装（make run / test / test1 / verify / shell）
tools/                  ← 随仓库打包的 Windows 工具链：zig、qemu-system-x86_64
src/                    ← 最初的 Linux 内核模块（历史）
test/                   ← 原模块测试程序（历史）
docs/                   ← 原模块 API 文档（历史）
examples/, scripts/     ← 原模块示例与 shell 脚本（历史）
makefile, .gitlab-ci.yaml, create_zip.sh, final_verify.sh
                        ← 原模块构建 / CI / 打包（历史）
DESIGN.md               跨版本契约：地址空间、信号、系统调用 ABI、SMP 不变量（中文）
ROADMAP.md / CHANGELOG.md  逐版本计划与历史（中文）
```

除根目录的 `DESIGN.md` / `ROADMAP.md` / `CHANGELOG.md` / `README.md`
以及随仓库打包的 `tools/` 工具链外，`os/` 之外的内容都属于最初的
内核模块项目，仅作历史保留。这些文件顶部都带有 `[历史归档]` 横幅，
指向当前入口。

原内核模块作为历史与对照保留。它是一件诚实的教学作品——但本质是
模拟器：假的 PCB、假的上下文切换、假的内存。Novix 把每一个"假"都
换成了真的。模块到 OS 的映射表见 `os/docs/DESIGN.md`。

## 设计要点

- **一个帧切换一切。** 每个中断、异常和系统调用都通过桩进入，构建统一
  的 22 个 qword 的 `pt_regs` 帧。`isr_handler()` 返回下一个应恢复任务
  的栈指针——因此末尾一条 `iretq` 同时是"从中断返回"和"上下文切换"。
  新任务的生命从一个手工构造的假帧开始。
- **一个内核里的 C + Rust。** 分页子系统是一个 `no_std` Rust 静态库
  （`paging.rs`，target `x86_64-unknown-none`），与 C 目标文件链接在
  一起——类型安全的 PTE 标志、四级遍历、COW 克隆、每页引用计数钩子。
  其余部分保持 C，以保证教学可读性。
- **诚实的内存。** 内核低 2 MiB 用大页恒等映射，并共享进每个用户页目录
  （系统调用因此可以直接解引用用户指针）。用户代码加载在 0x40000000，
  sbrk 堆增长到 0x80000000，匿名 mmap 在其上分配，栈顶在
  0x7FFFFFFFE000。未触碰页和 COW 页的缺页会在内核里为*两种*特权级
  解析——按需分页和 COW 不是只在 ring3 玩的把戏。
- **靠所有权，不靠运气。** 每个任务带一个 `on_cpu` 字段：停靠（-1）或
  被某个核拥有。任务只有在停靠时才能被挑选，而拥有者在挑选下一个任务
  的同一个临界区里把它停靠——这才让"睡眠任务还在第一个核的栈上就被
  另一个核偷走"在结构上不可能发生。
- **有明文法律的锁。** `sched_lock > fs/pipe > pmm/heap > console`，
  叶锁不嵌套，默认使用 irqsave 变体（cli/sti 在 SMP 上只保护本地核）。
- **不撒谎的输入。** 控制台输入同时支持 PS/2 和串口，汇入一个环形缓冲，
  带中断安全排空和轮询回退——因此自动化测试不会丢键。Tab 补全和命令
  历史建立在其上。
- **比内核活得久的文件。** 构建还会在模拟 IDE 盘上生成 64 MiB FAT32
  镜像；以 `root=/dev/hd0` 启动时它接管真正的根（ramfs 只保留 /dev 和
  /tmp），断电自测会在全新实例里重挂同一块盘，证明数据到了盘片。驱动
  通过统一模型注册（probe → init → /dev 节点），CMOS RTC 支撑真实的
  `date`。

## Novix 与真实 OS 的差距

从机械意义上说，Novix 是真实 OS——它能启动、能抢占、能切环、能同时在
多个核上运行。但和 Linux 这样的生产级 OS 相比，仍有明显差距。这里如实
列出（与当初删掉原模块假子系统而非保留它们的精神一致）：

| 领域 | 真实 OS（如 Linux） | Novix 1.3.0 现状 |
|---|---|---|
| 进程创建 | `fork()`/`exec()`/COW、线程 | fork/exec/COW **和线程**（v1.2.0：`clone(CLONE_VM)`，带引用计数的共享地址空间、每 mm fault/brk 锁、ulib pthread create/join/mutex/exit）——没有 CLONE_FILES/CLONE_SIGHAND 粒度的共享 |
| 文件系统 | VFS + 持久文件系统（ext4、FAT…） | VFS/ramfs/devfs/**procfs** + **FAT32 持久根**（LFN，断电测试）；`rename(2)`/`rmdir(2)` 已完成（仅空目录 rmdir），没有 `mkdir -p` 式递归辅助，没有 fsck；权限位会强制执行（owner/group/world + root 绕过），但只能在启动时修复（FAT 不存 Unix 位） |
| 虚拟内存 | 按需分页、COW、swap、`mmap`、`brk` | 按需分页 / COW / swap / 匿名 mmap / 32 KiB 带守护用户栈已完成；没有反向映射、文件映射 mmap、THP |
| IPC 与信号 | 信号、管道、共享内存、socket | 信号 + 管道 + **UDP socket**（v1.3.0，socket 是普通 fd）；没有 shm/TCP |
| SMP 与锁 | 每 CPU 运行队列、RCU、可抢占内核 | 一个全局运行队列（这个规模够用）；只有自旋锁；内核在严格意义上不可抢占 |
| 设备驱动 | 统一驱动模型、磁盘、网络、USB、GPU | VGA 文本、COM1、PS/2、PIT/LAPIC、ATA 磁盘、RTC、**e1000 网卡**（v1.3.0，轮询），统一驱动模型（/dev 注册表）；没有 USB/GPU |
| 系统调用 | 300+ | 57 |
| 安全 | 用户、权限、capabilities、LSM、ASLR | 用户与登录已完成（(euid,egid,ruid,rgid)、SUID exec、含 `access(2)` 的 POSIX 权限检查、PBKDF2-HMAC-SHA256 登录链）；没有 capabilities/LSM/ASLR |
| 平台 | UEFI/ACPI、真实硬件 | QEMU `-kernel` 是受测路径；`build.py iso` 生成 GRUB multiboot ISO（依赖宿主工具，未在裸机验证）；`poweroff` 依赖 isa-debug-exit 设备 |
| 网络 | 完整 TCP/IP 栈 | ARP/IPv4/ICMP/UDP + e1000（v1.3.0）；无分片、无 TCP、无 DHCP/DNS，收包靠 10 ms 轮询而非中断 |
| 时间 | HPET/RTC 墙钟、时区 | 每核单调 tick + RTC 墙钟（`date`，本地时间）；没有时区 |

这些差距正是路线图的主题：1.4（TCP 与 socket VFS 化）、2.0（架构分层）。
procfs 在 1.1.8 落地，线程与作业控制在 1.2.0 落地，网络入门（e1000 +
UDP）在 1.3.0 落地。见 `ROADMAP.md`。

## 容量与硬边界

| 资源 | 上限 |
|---|---|
| CPU | 4（`SMP_MAX`；测试矩阵跑 2 和 1） |
| 物理内存 | 128 MiB（QEMU `-m 128M`） |
| 任务 | 64 个槽位，含 idle 和线程 |
| 每任务打开文件 | 16（`TASK_MAX_FD`） |
| 内核栈 | 每任务 16 KiB |
| 用户栈 | 8 页（32 KiB），下方有未映射守护页 |
| argv / envp | 8 / 16 项 |
| 管道缓冲 | 每条管道 4 KiB |
| swap | 1024 个槽位（4 MiB） |
| FAT32 盘 | 64 MiB，LFN 读写 |
| 系统调用 | 57 |
| 信号 | 1..31 |
| 用户程序 | 55 |
| UDP socket | 8 个（每 socket 4 深接收队列，单包 512 字节） |
| 网络地址 | 静态 10.0.2.15/24，网关 10.0.2.2（QEMU user-net） |

扩展前值得知道的边界：

- 一个全局运行队列；内核不可抢占，没有 RCU；
- 没有文件映射 mmap、反向映射、ASLR 或 SMEP/NX；
- FAT 不存 Unix 权限位（启动期修复会重建它们）；
- QEMU `-kernel` 是受测路径；`build.py iso` 依赖宿主工具，未在裸机
  验证；`poweroff` 依赖 `isa-debug-exit`。

## AI 使用情况

本项目采用 AI 辅助开发，并选择在仓库里如实记录：

- **编码代理**：代码、测试与文档的部分内容由维护者与 AI 结对完成，
  主力是 DeepSeek-V4.1-Flash，GPT-6.3 Astra 参与评审与起草。
- **人负责决策**：架构、范围、版本门禁与最终验收由维护者负责；无论
  改动由谁（或什么）生成，都必须通过同一套 `build.py verify` 门禁才能
  合入。
- **以证据为准**：断言、串口标记门禁、QEMU 指令 trace 与 131 项 shell
  套件的存在，是因为生成代码的可信度只能由证据支撑。通过这套流程定位
  的缺陷（包括导致偶发三重故障的 exec 页目录顺序问题）都记录在
  [CHANGELOG.md](CHANGELOG.md)。
- AI 生成的代码和文本仍可能有错误，欢迎提交 issue 指正。

## 继续阅读

如果你是第一次读代码，建议按这个顺序：

1. [DESIGN.md](DESIGN.md) / [DESIGN.en.md](os/docs/DESIGN.en.md) ——
   架构、地址空间契约和 SMP 不变量。
2. [syscall.md](os/docs/syscall.md) —— 57 条系统调用 ABI（CI 与头文件
   校验）。
3. [driver-writer-guide.md](os/docs/driver-writer-guide.md) —— 如何添加
   一个 `/dev` 驱动。
4. [ROADMAP.md](ROADMAP.md) 和 [CHANGELOG.md](CHANGELOG.md) —— 计划与
   变更历史。
5. [improvement-plan.md](os/docs/improvement-plan.md) —— v1.3 → v1.4
   的执行计划与遗留项。

## 许可证

GPLv3 —— 见 [LICENSE](LICENSE)。

