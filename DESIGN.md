# Novix 设计备忘

跨版本共享的"定死不动"的契约：地址空间分区、信号编号、系统调用
ABI、SMP 不变量（§5）。改动其中任何一行都意味着破坏向后兼容——
先读这份文档再动 `novix.h`。版本计划见 [ROADMAP.md](ROADMAP.md)，
逐版变更见 [CHANGELOG.md](CHANGELOG.md)。

## 1. 用户地址空间分区表（x86_64 长模式，48 位规范地址）

v0.3.0 移植定基，v0.5.0 随 sbrk 固化，v0.6.0 mmap 区启用。**写死分区、
杜绝重叠**是 sbrk（0.5.0）、mmap（0.6.0）、栈扩展（0.9.x）三方
不打架的前提。

| 区域 | 起始 | 结束 | 大小 | 归属 |
|------|------|------|------|------|
| 用户代码/数据/静态 BSS | `0x0000_0000_4000_0000` | 随镜像 | — | `USER_CODE_BASE`，`user.ld` 链接基址 |
| brk 堆（sbrk 区） | 镜像 end（页对齐） | `0x0000_0000_8000_0000` | ≤ 1 GiB | `USER_HEAP_LIMIT` 上限；`task->brk` 当前断点 |
| mmap 区 | `0x0000_0000_8000_0000` | 向上生长 | ≤ 1 GiB/次 | 0.6.0 起匿名 mmap 从此向上分配（`mm->mmap_top`） |
| （mmap 区以上至栈底） | mmap_top | `0x0000_7F00_0000_0000` | ~127 TiB | 保留，未使用 |
| 用户栈 | `0x0000_7FFF_FFFF_E000` − 32 KiB | `0x0000_7FFF_FFFF_E000` | 8 页 | `USER_STACK_TOP` 固定栈顶，向下生长；栈下 4 页永不映射（guard，v1.1.4） |

要点：

- 内核低区（2 MiB 大页恒等映射）共享进**每一个**用户页目录——
  syscall 在调用者页表上直接执行，用户指针直接解引用，无需跨
  CR3 拷贝（见 `syscall.c` 头注）。
- 用户栈落在 PML4[255]：`paging_map_user` 各级**按需**建表，
  漫游的每一级都要 USER 位，否则 ring3 取指即 #PF（0.3.0 实测
  教训）。
- sbrk 增长从 `task->brk`（elf_load 记录的镜像 end 页对齐）到
  `USER_HEAP_LIMIT`，回缩释放整页；越过上限返回 -1。
- 栈固定 8 页（32 KiB），栈下留 4 页永不映射的 guard 区，
  且 mmap 上限（`USER_MMAP_LIMIT`）压在 guard 之下；越界递归
  落在 unmapped 上 → #PF → SIGSEGV（fault_segv 即此路径）。
- v0.6.0 起地址空间由 `task->mm` 的 VMA 链描述（`mm.h`）：
  ELF 段=FILE VMA、bss 尾/brk/mmap/栈=ANON VMA，加载只登记不
  映射。#PF 命中 VMA → FILE 页从 inode 读入 / ANON 页清零 /
  换出位（PTE 位 10）从 swap 槽读回；未命中维持 SIGSEGV。
  **内核态缺页同路径解析**——syscall 在调用者页表上直接解引用
  用户指针，未触碰页/ COW 页会在 ring0 缺页（isr.c）。
- 交换（`mm/swap.c`）：boot 期 PMM 预留 1024 帧槽池；kswapd 内核
  线程水位触发，时钟算法（PTE_A 二次机会）。干净 FILE 页直接
  抛弃（inode 即本体）；匿名页与**脏** FILE 页（私有修改，绝不
  回写 ELF 文件）换出到槽；COW 共享页跳过。
- 设备 MMIO（v0.7.0 APIC、v1.3.0 e1000 BAR）落在
  `[0xC000_0000, 0x1_0000_0000)` 的 supervisor 2 MiB 恒等映射里：
  boot.S 建表、共享进每个用户页目录，ring3 无 USER 位碰不到。
  用户地址空间分区表（本节）不因网络而变。

## 2. 信号编号表（1..31，Linux 兼容子集）

| 编号 | 名字 | 内核生成源 | 默认动作 |
|------|------|-----------|---------|
| 2 | SIGINT | shell Ctrl+C（`signal_send`，0.5.0） | 终止 |
| 4 | SIGILL | （保留） | 终止 |
| 7 | SIGBUS | （保留） | 终止 |
| 8 | SIGFPE | #DE 除零异常路径 | 终止（128+8） |
| 9 | SIGKILL | `kill PID 9` | 终止；**不可捕获、不可屏蔽** |
| 11 | SIGSEGV | #PF 非法访问路径 | 终止（128+11） |
| 15 | SIGTERM | `kill PID` 默认；shell kill 命令 | 终止 |

规则（`signal.c`）：

- `sigpending`/`sigblocked` 均为 u32 位图，bit (n−1) = 信号 n。
- **生成**（`signal_send`）：目标可捕获（用户任务 + 注册了
  handler + 非 SIGKILL）→ 只挂 pending 位（屏蔽与否在投递时才
  查，POSIX 语义）；否则立即默认终止。
- **投递**（`signal_deliver_pending`）：只在两个点改写 pt_regs——
  `isr.c` 中断/syscall 返回路径、`sched.c` 切换到目标任务时
  （须 CR3 已装载，因为保存帧写到**用户栈**）。内核帧
  （cs&3 != 3）跳过。每帧改写只投递一个信号，余下的等
  sigreturn 恢复后再投。
- **执行**：用户栈压 `[sigrestorer | 保存的 pt_regs]`，帧改写
  rip=handler、rdi=signo；handler `ret` 进蹦床 → `SYS_SIGRETURN`
  从 trampoline 的 rsp（注意：**不加 8**，handler 的 ret 已消费
  返回地址）恢复原帧，并还原被中断 syscall 的 rax。
- `sigprocmask`（0.5.0）：SIG_BLOCK/UNBLOCK/SETMASK 三语义，
  SIGKILL 位强制清零；解屏蔽的 pending 信号在该 syscall 的返回
  路径立即投递。
- fork 继承 handlers/sigrestorer/sigblocked；`sigpending` 不
  继承（POSIX）。

## 3. 系统调用表（int 0x80，rax = 编号，rdi/rsi/rdx 传参）

| # | 名字 | 参数 | 返回 |
|---|------|------|------|
| 1 | exit | status | 不返回 |
| 2 | write | fd, buf, len | 写入字节数 |
| 3 | getpid | — | pid |
| 4 | yield | — | 0 |
| 5 | sleep | ms | 0 |
| 6 | spawn | name, argv*（可空） | 子 pid（argv 为 NULL 结尾向量，v1.1.5；无环境） |
| 7 | waitpid | pid, flags | 退出状态 / -1 / WNOHANG 0 |
| 8 | getchar | — | 字符 |
| 9 | set_policy | n | 0 |
| 10 | uptime | — | ms |
| 11 | open | path, flags | fd |
| 12 | read | fd, buf, len | 字节数（pipe 空返 −2 由 ulib 重试） |
| 13 | close | fd | 0 |
| 14 | lseek | fd, off, whence | 新偏移 |
| 15 | stat | path, stat* | 0 |
| 16 | fork | — | 父：子 pid；子：0 |
| 17 | exec | path, argv*, envp* | 不返回（失败 −1；两个向量均 NULL 结尾，v1.1.5） |
| 18 | freepages | — | 内核空闲页（调试） |
| 19 | sbrk | increment | 旧 brk |
| 20 | kill | pid, sig | 0 |
| 21 | sigaction | sig, handler, restorer | 0 |
| 22 | sigreturn | （帧在用户栈） | 被中断处的 rax |
| 23 | pipe | int fds[2]* | 0 |
| 24 | sigprocmask | how, set*, oldset* | 0 |
| 25 | mmap | length | 起始 va（内核选址，匿名清零页） |
| 26 | munmap | va, length | 0（仅接受整段映射） |
| 27 | getuid | — | uid |
| 28 | setuid | uid | 0（仅 root 可任意设；凡人只许设回自己） |
| 29 | getgid | — | gid |
| 30 | setgid | gid | 0（仅 root） |
| 31 | chdir | path | 0（目录须授 X） |
| 32 | getcwd | buf*, len | 路径长度 |
| 33 | ioctl | fd(0-2), req, u16* | 0（TCGETS/TCSETS：echo 位） |
| 34 | poweroff | — | 不返回（isa-debug-exit） |
| 35 | mkdir | path | 0（父目录须授 W） |
| 36 | chown | path, uid, gid | 0（仅 root；只改 inode 缓存） |
| 37 | getruid | — | ruid（SUID exec 后仍记调用者） |
| 38 | dup2 | oldfd, newfd | newfd（v1.0.0：并入 oldfd 的打开文件描述、共享偏移；newfd 已开先隐式关闭） |
| 39 | ps | buf*, len | 字节数（v1.0.0：任务表报告流式写入 buf，截断） |
| 40 | cpus | buf*, len | 字节数（v1.0.0：每 CPU 一行，截断） |
| 41 | meminfo | buf*, len, verbose | 字节数（v1.0.0：内存统计，verbose≠0 附加 mm/swap 行） |
| 42 | getdents | path, buf*, len | 字节数（v1.1.0：目录枚举报告，目录须授 R；内核 shell ls 同源） |
| 43 | unlink | path | 0（v1.1.0：拒绝目录；父目录 W 在 VFS 内检查） |
| 44 | datetime | buf*, len | 字节数（v1.1.0：RTC 墙钟行；RTC 不 sane 返 −1） |
| 45 | rename | old, new | 0（v1.1.2：同挂载点改名，inode 原地改；两父目录 W 在 vfs_rename 内查） |
| 46 | rmdir | path | 0（v1.1.2：仅空目录；父目录 W） |
| 47 | setreuid | ruid, euid | 0（v1.1.7：root 任意；凡人只许在 (ruid, euid) 现有对之间互换，−1 表示不动） |
| 48 | setregid | rgid, egid | 0（v1.1.7：同上，gid 版） |
| 49 | access | path, mode | 0（v1.1.7：按 **real** uid/gid 判 R/W/X，SUID 程序问"真实的我能不能"） |
| 50 | clone | flags, usp | tid（v1.2.0：仅 CLONE_VM；子帧 rax=0） |
| 51 | setpgid | pid(0=自身), pgid(0=自立组) | 0（v1.2.0） |
| 52 | getpgrp | — | pgid（v1.2.0） |
| 53 | socket | domain, type, proto | fd（v1.3.0：仅 AF_INET/SOCK_DGRAM/0；socket 是普通 fd） |
| 54 | bind | fd, port | 0（v1.3.0：端口冲突 −1；未 bind 的首次 sendto 自动取临时端口） |
| 55 | sendto | fd, buf, len, **r10**=sockaddr*, **r8**=8 | 字节数（v1.3.0：ARP 未解析 −2，ulib 重试；本机地址直接回环） |
| 56 | recvfrom | fd, buf, len, **r10**=sockaddr*, **r8**=8 | 字节数（v1.3.0：队列空 −2，ulib 循环＝阻塞读） |
| 57 | ping | ip, timeout_ms | rtt ms（v1.3.0：本机/127.0.0.1 直接回环；ARP 未解析 −2；超时/无网卡 −1） |

约定：错误统一 −1（sign-extend）；pipe 与 UDP socket 的"请稍后重试"
是 −2（`EAGAIN_RETRY`，ulib 包装成阻塞语义）。v1.3.0 起两个五参数
调用（sendto/recvfrom）的第四、五参数走 r10/r8——`int 0x80` 会破坏
rcx，System V 的第四参数寄存器不能直接用；入口已把 r8/r9/r10 存入
pt_regs。
v0.9.0：SYS_SPAWN/SYS_EXEC 扩参——rsi = char\*\* argv、
rdx = argc，ELF 加载器把 argv 数组压上用户栈（`main(argc, argv)`）；
exec 同名不换 uid/gid/cwd（POSIX），SUID 例外见 §6.2。
（v1.1.5 起计数参数退役：向量改 NULL 结尾、argc 由内核扫描得出，
详见下。）
v1.0.0：新增 38 号 DUP2——osh 管道/重定向的接线，语义见上表；
新增 39-41 号只读调试报告（ps/cpus/meminfo）——内核 debug shell 的
同名命令经共享报告函数流式写入用户缓冲，osh 以内建命令呈现，
内核 shell 保留为 console=debug 急救路径。
v1.1.0：新增 42-44 号——/bin 交互工具箱的接线（ls/rm/date）。
ls 列表与 RTC 日期行继续走共享报告函数模式（shell_report_dir /
shell_report_date，内核 shell 与 syscall 同源逐字一致）；43 号
unlink 直接暴露 VFS 既有删除能力（父目录 W 检查在 VFS 内）。
ioctl 33 号扩 TCCLEAR=2 请求（清屏回位，无 flags 指针）。
v1.1.2：新增 45-46 号 rename/rmdir，`mv` 由此走 inode 改名快路径。
v1.1.5：SYS_SPAWN/SYS_EXEC 的 argv（以及 EXEC 的 envp）改成
NULL 结尾向量——rsi = char\*\* argv、EXEC 的 rdx = char\*\* envp
（SPAWN 的 rdx 传 0），argc/envc 由内核扫描得出，不再单独传计数；
新栈布局 `[argc][argv][envp][strings]`，crt0 发布 `environ`。
v1.1.7：新增 47-49 号 setreuid/setregid/access；uid/gid 自此是
(ruid, euid)/(rgid, egid) 四元组，SUID exec 只抬 effective，real 留调用者。
v1.2.0：新增 50-52 号 clone/setpgid/getpgrp——线程是共享 mm 的任务。
v1.3.0：新增 53-57 号 socket/bind/sendto/recvfrom/ping。socket 走
`struct file` + `struct inode`（i_priv 指向内核 socket），因此 close(2)、
dup2、fork 继承全部自动生效；网络契约见 §8。

## 4. 版本测试账目

| 版本 | 内核自测 | shell 自动检查 |
|------|---------|---------------|
| v0.2.0 | 18 | 21 |
| v0.3.0 | 18（零改动） | 21（零改动） |
| v0.4.0 | 22 | 25 |
| v0.5.0 | 27 | 32 |
| v0.6.0 | 30 | 42 |
| v0.7.0 | 34（smp=2 与 smp=1 双跑） | 45（会话跑在 2 CPU） |
| v0.8.0 | 38（gate H 磁盘套件，smp=2/1 双跑） | 50（FAT 根上的持久化检查） |
| v0.9.0 | 41（gate I uid 套件，smp=2/1 双跑） | 66（50 内核 shell + 13 登录/passwd 回环 + 3 断电密码存续） |
| v1.0.0 | 44（gate J osh 套件含调试报告，smp=2/1 双跑） | 84（50 内核 shell + 32 首启注册/登录回环 + 2 断电注册存续） |
| v1.1.0 | 46（gate J 增 user_toolbox：目录枚举/unlink 往返/RTC sane，smp=2/1 双跑） | 93（50 内核 shell + 41 首启注册/登录/交互工具箱 + 2 断电注册存续） |
| v1.1.1 | 46（零内核测试改动；行编辑由 shell 层覆盖） | 105（新增 ↑/↓ 历史、Home/End/Ctrl-U/Ctrl-W 回环） |
| v1.1.2 | 47（fs 套件增 vfs_rename：改名后 inode 内容/属主不变） | 109（新增 mv 快路径、mkdir/rmdir 往返） |
| v1.1.3 | 48（uid 套件增 shadow_upgrade：旧 SHA-256 行登录即升级） | 109（PBKDF2 往返，检查项不变） |
| v1.1.4 | 49（mt 套件增 stack_overflow：守护区不可映射、越界必 SIGSEGV） | 110（新增守护页越界退出码） |
| v1.1.5 | 49（零内核改动，exec/envp ABI 由既有 argv 测试网背书） | 113（environ/export/$PATH） |
| v1.1.6 | 49（零内核改动） | 119（wc/head/tail/which/find/cut） |
| v1.1.7 | 50（uid 套件增 euid_boundary：SUID 抬 effective、real 不变） | 119（检查项不变，uidtest/euidtest 语义更新） |
| v1.1.8 | 51（fs 套件增 procfs：uptime 单调、写路被拒、readdir 列文件） | 122（cat /proc/{uptime,version,meminfo,cpuinfo}） |
| v1.2.0 | 52（vm 套件增 thread_fork_mixed：fork+线程混合后页计数守恒，gate F 扩展） | 126（thread_hello 跨核证据 + Ctrl-C 前台杀/后台存/rc=130） |
| v1.2.1 | 53（SMP 增 smp_shared_mm：共享 mm 的 COW 兄弟可见性；smp=1 为 52） | 126（无新增；磁盘隔离 + 串口标记校验） |
| v1.3.0 | 60（gate K 网络 7 项：校验和/UDP 回环/socket fd/e1000/ARP/本机 ICMP/网关 ICMP；双核、单核、无网卡三跑均 60） | 131（nc 回环 + ping 网关回包/统计 + Ctrl-C 打断 ping + jobs pid 回归） |

`python build.py test`（自测）与 `python tools/test_shell.py`
（串口自动化）双双全绿是收版的硬门槛；页账目零回退由 gate C/D/E
门禁保证，v0.6.0 起页与 swap 槽位零泄漏另由 gate F 把关，v0.7.0
起 SMP 套件由 gate G 把关（断言随在线核数自适应，`-smp 1` 亦全绿），
v0.8.0 起磁盘套件由 gate H 把关（FAT 根读写往返 + 独立实例重挂的
断电语义），v0.9.0 起身份套件由 gate I 把关（setuid 边界漫步 +
shadow 哈希往返 + alice 三向权限），v1.0.0 起 osh 套件由
gate J 把关（DUP2 接线 + 脚本化工具箱 + 调试报告内核侧断言）。shell 测试自 v0.9.0 起
为三会话，v1.0.0 起会话语义随开箱注册更新：console=debug 内核
shell 全量回归、首启注册向导 + 登录世界（两步注册、错误密码、
passwd 改密、osh 脚本特性）、断电后注册账户与新密码存续
（shadow 在 FAT 盘上）。

## 5. SMP 契约（v0.7.0 定基）

单核时代"关中断即互斥"的全部隐含假设已失效。以下不变量是
0.8.0（磁盘/RTC 驱动）及以后所有驱动代码的安全前提。

### 5.1 中断向量布局（`smp.h`）

| 向量 | 用途 | 备注 |
|------|------|------|
| 0x00-0x1F | CPU 异常 | 不变 |
| 0x20-0x2F | 传统 ISA IRQ（IOAPIC 投递，BSP） | 后续新 IRQ（如 ATA 中断模式）从此区续排 |
| 0x30 | LAPIC timer | **每核各自**的 tick 与本地抢占 |
| 0x50 | IPI: RESCHED | 唤醒/偷闲提示，接收方只置 need_resched |
| 0x51 | IPI: TLB shootdown | 对端按 CR3 匹配后 invlpg |
| 0x80 | syscall（int 0x80, DPL 3） | 不变 |
| 0xFE/0xFF | LAPIC error / spurious | spurious 不发 EOI |

### 5.2 任务所有权（`task->on_cpu`）

- `-1` = 停泊（可被任意核选中）；`>= 0` = 正在该核上执行
  （**含"已置 SLEEPING/WAITING/ZOMBIE 但尚未切出"的窗口**）。
- 可被选中的充要条件：`state == RUNNABLE && on_cpu == -1`
  （`task_pickable()`，sched.c 所有扫描路径统一走它）。
- 所有者必须在**同一 `sched_lock` 临界区**内完成"停泊 prev
  （存 kesp、降级状态、清 on_cpu）+ 选定并收养 next（置 on_cpu）"。
- 任务收养只有三个入口：`schedule()`、`task_create_idle()`
  （BSP）、`ap_entry()`（AP 收养自己的 idle）——新增入口必须
  手工置 on_cpu。
- **教训**：不经 `task_fill()` 的创建路径（`task_fork` 的
  memset）必须显式 `on_cpu = -1`，否则 memset 残留 0 =
  "被 CPU0 拥有"，任务永不被调度。

### 5.3 锁次序（`spinlock.h` 头注为权威版本）

```
sched_lock  >  fs_lock / pipe locks  >  pmm_lock / heap_lock  >  console_lock
```

- 只许按此序获取、反序释放；pmm/heap/console 是叶子锁，持有
  它们时不得再取任何锁。
- v0.8.0 新增叶子上同此规：`ata_lock`（ATA 通道寄存器组是共享
  状态，整命令串行）、FAT32 per-instance 锁——设备 fops 只拿
  自己的硬件锁，持锁时不得再取任何高级锁。
- `spin_lock_irqsave` 是共享数据的默认形态（cli/sti 只护本核；
  持锁中断重入同一把锁是 SMP 经典死锁）。裸 `spin_lock` 只用于
  中断已确定关闭的路径。
- 持锁禁区：阻塞/睡眠、kmalloc 可能拿 heap_lock（注意次序）、
  kprintf 会拿 console_lock（叶子上可用，别的锁内慎用）。

### 5.4 页目录共享与 TLB 失效不变量（v1.2.0 线程后修订）

- 一个**任务**至多在一个 CPU 上运行（on_cpu 所有权），但一个
  **用户页目录**可以同时加载在多个 CPU 上：`CLONE_VM` 线程共享
  (mm, page_dir)，各自拥有内核栈和 on_cpu 归属。任务切换必重载
  CR3 = 非 global 项全量冲刷，但不能据此认为"同一页目录只有一核
  在用"。
- 改写 PTE 时按 mm 的共享情况决定失效范围：
  - `refs == 1`（普通进程，或 fork 后各自的 mm）：本 CPU `invlpg`
    即可；
  - `refs > 1`（线程组）：COW 恢复 RW、munmap、brk 收缩等路径必须
    `smp_tlb_shootdown()` 广播同页/同段。只做本地 invlpg 会让兄弟
    线程的只读 TLB 项继续读旧帧——v1.2.1 的 `smp_shared_mm` 门禁
    就是这一条的反例；
  - kswapd 改写**非当前运行任务**的 PTE（swap 换出/抛弃）同样广播，
    对端按 CR3 匹配后 invlpg。
- shootdown 请求进入 (pd, [lo, hi)) 环形队列（64 项，v1.2.1 起）：
  munmap/brk 收缩整段只广播**一次**，接收端对宽范围（>32 页）直接
  重载 CR3 全量冲刷；落后超过队列深度也重载。原单槽邮箱会被新请求
  覆盖而丢失未处理范围，环形队列消除了这一竞态。新增"改他人页表"
  的路径（0.8.0 页缓存回写要注意）必须同样广播。
- 内核低区共享映射（2MiB 大页）对所有核一致且 boot 后不变；
  LAPIC/IOAPIC 的 MMIO 映射同理。

### 5.5 每 CPU 陷阱（`percpu.h`）

- `this_cpu()` 经 `gs:0` 自指锚取 `struct cpu *`；`cpus[i].self`
  必须对**全部**槽位初始化（`percpu_init`），否则 AP 恒 NULL。
- AP 早期初始化次序：私有 GDT/TSS → 共享 IDT → `percpu_set_gs`
  ——在此之前读 `this_cpu()` 的任何代码（含异常路径）都不可靠。
- 调度器上下文就绪前（AP 门前停泊期）不得接收 timer tick/
  IPI 驱动的 schedule()：LAPIC timer 保持屏蔽直到收养 idle。

## 6. 权限与登录契约（v0.9.0 定基）

"你是谁"从此有唯一权威来源：`task->ruid/uid/rgid/gid`
（real/effective 各一对，v1.1.7 起）。以下不变量是
1.x（PAM、多用户会话、网络登录）及所有新系统调用的安全前提。

### 6.1 身份继承规则

- fork：ruid/uid/rgid/gid 四个全继承。
- exec：四个全保持（POSIX）——SUID 只抬 effective，见 6.2。
- spawn：继承调用者（`task_fill`）；内核线程上下文一律 uid 0。
- `setuid`：root 可任意设且 **ruid 同动**（登录式降落，登录
  shell 里 `id` 不显示多余 ruid）；凡人只许在 (ruid, euid)
  现有对中选一，不可越权（v1.1.7 起）。
- `setreuid`(47)/`setregid`(48)：root 任意；凡人只许在现有
  (ruid, euid) / (rgid, egid) 对之间互换（可降可回升，不可越权）。
- boot 任务（gate/ktest/fixup）恒 uid 0；权限测试在 boot 任务上
  直接翻 `cur->uid` 时，必须**先恢复后断言**，KT_ASSERT 提前
  return 也不许泄漏 uid 100。

### 6.2 SUID 语义（v1.1.7：effective/real 拆分）

- 二进制带 S_ISUID 且属主 ≠ 调用者 uid → **euid** 改采文件属主，
  ruid 留作调用者记录（`id` 据此加显 ruid）；gid 同理。
- **两个入口都要应用**：`task_exec`（exec 链，getty→login）与
  `task_create_user`（spawn 链，sh 启动 /bin/passwd）——漏掉
  spawn 侧，凡人从 shell 里跑 passwd 就是自己 uid，永远写不了
  /etc/shadow（v0.9.0 实测抓出的坑）。
- 权限判定看 effective 对；SUID 程序想按调用者身份裁决时用
  `access(2)`(49)，它走 real 对（v1.1.7）。
- 系统里唯一的 SUID 二进制是 `/bin/passwd`（fs_perm_fixup 授位）。
  新增 SUID 程序必须论证必要性。

### 6.3 权限判定（`vfs_permitted`，唯一权威）

- uid 0 全通过（root 旁路）。
- 否则 owner/group/world 三选一：文件属主命中读 owner 位段，
  否则 gid 命中读 group 位段，否则 world——**不叠加**（owner
  胜 group 胜 world，POSIX）。
- 检查点全集（新增 VFS 入口必须对照此清单）：
  - open：按 O_ACCMODE 查 R/W（O_CREAT 另查父目录 W；
    O_TRUNC/O_APPEND 按 W）；
  - read/write：复用 open 时的 fd 模式（Unix 语义，事后改
    inode 位不影响已开 fd）；
  - unlink/mkdir/rmdir：父目录 W；rename：新旧两个父目录 W
    （v1.1.2=45/46）；
  - spawn/exec：目标文件 X；
  - access(49)：不改状态，只按调用者的 **real** 对跑同一套
    `vfs_permitted_ids` 判定（v1.1.7）。
- 新建文件属主 = 创建者 uid/gid（无任务上下文时为 root）。

### 6.4 FAT32 权限补正（`fs_perm_fixup`，boot 期一次性）

- FAT 不存 Unix 位；inode 缓存的 0644/0755 默认在 root 挂载后
  按以下规则补正（**只改缓存，不落盘，每次 boot 重放**）：
  - `/bin` 全部 +x；`/bin/passwd` 另加 S_ISUID；
  - `/etc/shadow` 收 0600（凡人不可读的唯一文件）；
  - `/etc/passwd`、`/etc/issue`、`/etc/inittab` 显式 0644；
  - `/home/<name>` 按 /etc/passwd 对应行的 uid/gid chown。
- 运行期 `chown`(36)/`useradd` 改的同样只活 in 缓存——重启
  归零，documented teaching scope。
- 教训：解析 passwd 七字段（name:x:uid:gid:comment:home:shell）
  时 home 是**第 6 列**（下标 5）；错取 comment 列会让全部家
  目录归 root，perm_boundary 抓出。

### 6.5 登录链不变量

- 链是**同 pid 换程序**：init →(spawn) getty →(exec) login
  →(exec) sh；logout 时整链归零，init waitpid 收尸后 respawn
  （SysV 规则）。任何环节失败都回到 getty 提示符。
- `login` 失败语义：错误用户名与错误密码同报 "Login incorrect"
  （不泄露账户存在性）；3 次失败 3 秒刹车后 getty 重来。
- 密码哈希：**PBKDF2-HMAC-SHA256**（salt 8 字符、迭代数逐行记录、
  hex 摘要，v1.1.3 起；默认 4096 次）。内核 / ulib / 构建期工具
  三份同算法（shadow_roundtrip 逐字节对账）；旧 salted-SHA-256
  行在下次成功登录时原地升级为 PBKDF2。1.1.3 之前"无慢因子"
  的欠账已回收。
- 回显开关走 ioctl(TCSETS)，仅 fd 0-2 有效；login/passwd 读
  密码前关、读完开（login 崩溃路径也要保证——它是 exec 走的，
  进程死了 getty 重来，echo 由 console 设备按任务旗标维护，
  新任务默认开）。

## 7. 线程与作业控制契约（v1.2.0 定基）

线程 = 共享 (mm, page_dir) 对的任务。调度器、on_cpu 停靠/领养协议、
信号投递、waitpid 收割全部原样生效；本节是共享地址空间带来的新
不变量，1.x 后续（futex、CLONE_FILES 粒度、会话与终端）以它为前提。

### 7.1 mm 引用计数（`struct mm.refs`）

- fork 仍是**完全复制**（新 mm refs=1、页目录 COW 孪生）——进程语义
  一字未动；clone(CLONE_VM) 才进共享路径（`mm_acquire` 原子 +1）。
- `mm_release` 原子 -1，**最后一个引用**才做换出槽回收、VMA 清单
  释放、页目录销毁。销毁是**单遍页表遍历**（v1.2.0 优化轮起）：
  paging_destroy_user_dir/free_pd 顺手把 swap 标记 PTE 经
  `mm_swap_slot_release` 放槽——无需按 VA 预扫（原先每个 VA 一次
  四级查表只为找标记）。共享对的 (mm, pd) 生命周期恒同步（exec
  总是换新对），一个计数管两者。前提：munmap/brk 收缩路径放槽
  后必须清零标记（paging_unmap_user 对非在席标记清零）—— stale
  标记会让销毁二次释放已易主的槽。
- exec 在 `refs > 1` 的 mm 上**拒绝**（-1）：POSIX 语义是杀掉兄弟
  线程，教学内核选择不实现线程组终结，宁拒绝不吊 CR3。
- **销毁顺序契约（2026-12-14 定）**：页目录的最后一帧释放前，调用者
  必须保证该目录不是当前 CPU 的活 CR3——执行中的内核栈/代码/IDT 都
  靠它的内核低区映射。`task_exec` 的顺序因此是“装新 CR3 →
  `mm_release_pd(old_mm, old_pd)`”；反过来写会在释放帧被另一 CPU
  复用清零的瞬间把内核自己的映射抽走（ring0 #PF → #DF → 三重故障，
  2026-12-14 实测复现）。reap 路径安全的前提是 `task_executing_anywhere`
  已确认僵尸不在任何 CPU 上。`paging_destroy_user_dir` 自带 fail-fast
  自检：销毁活 CR3 立即 panic，把未来的顺序回归挡在确定性报错上。
- 信号处理表是 clone 时刻**快照**（fork 规则）；POSIX 的进程级共享
  sighand 未做——clone 后装的 handler 兄弟看不见（记档偏差）。

### 7.2 每地址空间锁（`mm.lock`，锁序见 spinlock.h）

两线程共享一张页表后，"两 CPU 并发改同一张页表"从不可能变为常态：
demand fault / brk / mmap / munmap / kswapd 换出 / fork 复制（含
swap_prefault + COW 孪生构建）/ COW 缺页（isr.c 补拿）全部持
mm.lock 串行。**TLB 语义**：共享 CR3 使"受害者不在 CPU ⟹ 页目录
无人加载"的旧前提失效——kswapd 换出用 `mm_executing_elsewhere`
整段跳过有兄弟在跑的地址空间（恢复完全可靠性）；COW 解析后的兄弟
旧只读 TLB 项在 isr.c 以"PTE 已 present+rw 则 invlpg 重试"吸收；
共享 mm（refs>1）的 COW 解析还会对同一页广播 shootdown——兄弟线程
只读该页时不会触发写缺页，只做本地 invlpg 会让它继续读旧帧；
munmap/brk 收缩走 shootdown 环形队列（整段**一次范围广播**，64 项；
接收端宽范围直接全量冲刷，落后超过队列深度则重载 CR3），
新请求不会再覆盖尚未处理的旧范围；从 PTE 改写至 IPI 送达之间仍有
纳秒级旧译址窗口（与 kswapd v0.7.0 注释同族，属 shootdown 固有
窗口），但不再有请求丢失。
**进程级共享结构**：`struct file` 引用计数原子化（并发 close 的
最后释放者收尾）；FAT32 的多步超级块操作（FAT 表 RMW、簇分配、
目录项编辑）由粗粒度 `fat_lock` 串行（叶锁，9 个派发入口包壳，
mkdir 委托已加锁的 create）；swap 槽位位图由叶锁 `swap_lock`
守卫——三者在锁序图中与 pmm/heap 同居叶组。锁序 `sched_lock > fs/pipe > mm.lock > cow_lock >
pmm/heap > console`，无反例（kswapd 与 task_fork 从 sched_lock
进入是唯二嵌套点，方向一致）。

### 7.3 进程组与 Ctrl-C 路由

- `task->pgid`：fork/clone/spawn 继承；setpgid(51) 教学规则——仅可
  设自己或自己的孩子，新组须为目标自身 pid（立组）或**已存在的组**
  （入组）；无会话概念，"同会话"校验从简。内核线程恒自成一组。
- 前台组注册走 ioctl **TCSETPGRP**(3)（TCGETPGRP(4) 查询），状态
  存在 keyboard 输入层（`fg_pgid`，volatile 单字，IRQ 侧一读）。
- Ctrl-C 在**入队时**拦截：前台作业运行期间无人读控制台，出队过滤
  永远等不到 0x03。串口 0x03 与 PS/2（左 Ctrl 跟踪，make 0x1D /
  break 0x9D，Ctrl+'C'=扫描码 0x2E）两条产源都拦；`signal_send_pgrp`
  收集目标在 sched_lock 下、生成分发在锁外。
- **未注册组时 0x03 原样放行**——内核调试 shell 读字节自己做 v0.5.0
  路由，该契约不变（test_shell 会话 1 两个 Ctrl-C 检查背书）。

### 7.4 osh 作业组化与教学偏差清单

- osh 启动即 `setpgid(0,0)` + 捕获 SIGINT（提示符处 Ctrl-C 打断编辑
  丢半行，bash 行为）；每个作业（前台后台）所有 stage 双侧 setpgid
  进同一组（父 fork 后立刻组 stage0，再组后续；子 exec 前重申——
  竞态闭合）；前台注册 TCSETPGRP，收割后归还自身组。exec 会把
  捕获型信号复位为默认（内核 task_exec 既有语义），所以 Ctrl-C
  杀得死作业、rc=130。
- 线程教学偏差（对照 POSIX，皆有记档）：信号处理表 clone 快照而非
  共享；join = waitpid（无线程组、无 detached）；线程栈 ummap 后
  不随 join 释放（随进程 mm 回收）；fd 表是每线程一份的描述共享
  （close 不跨线程传播）；`exec` 在共享 mm 上拒绝而非终结线程组。

## 8. 网络契约（v1.3.0 定基）

### 8.1 设备、DMA 与轮询

- 探测：PCI CF8/CFC 扫描 `8086:100E`，BAR0 为 MMIO。boot.S 的
  [3 GiB, 4 GiB) 恒等映射已覆盖该区间（APIC 同区），不需要新的
  映射接口；叶项保持 supervisor-only，ring3 碰不到网络 MMIO。
- DMA：TX/RX 描述符环与缓冲区来自内核堆；内核堆与 PMM 帧恒等
  映射，所以 kmalloc 地址**就是**物理地址——这是描述符能直接写
  地址的前提（v1.3.0 不在高半区）。
- 收包由 `netd` 内核线程每 tick 轮询，**不在中断上下文**；`net_lock`
  是叶锁，不跨 `task_sleep_until`/`task_wake`（收集 waiter、放锁、
  再唤醒，与 pipe 同一纪律）。RX 中断与 NAPI 下半部留 v1.4。

### 8.2 地址与回环

- 静态地址 10.0.2.15/24、网关 10.0.2.2（QEMU user-net 的固定约定），
  不做 DHCP/DNS。
- UDP 目标是本机地址或 127.0.0.1 时直接投递到本机 socket 队列，
  不经过 e1000；对这两个地址的 ping 直接返回 0 ms。因此**无网卡
  时回环语义仍成立**（gate K 在 `-nonet` 下依旧跑回环与自 ping）。

### 8.3 socket 与 fd

- socket 是 `struct file`（`f_op = sock_fops`，`inode->i_priv` 指向
  `struct nsock`）：close(2)/dup2/fork 继承沿既有 fd 机制，没有
  第二套生命周期规则。
- 最多 8 个 socket；每个 4 条 512 字节接收队列，队列满丢最旧一条。
- 未 bind 的首次 sendto 自动取 49152+ 临时端口；bind 端口冲突 -1。

### 8.4 重试协议

- ARP 未解析：sendto/ping 返回 -2（与 pipe 的 `EAGAIN_RETRY` 同值），
  ulib 以 `usleep` 重试；接收队列空同样返回 -2，`urecvfrom` 的循环
  就是阻塞读。用户侧因此看到普通的阻塞语义，ABI 不引入 errno。
- 内核侧调用者（ktest、netd、内核里的 ping 等待循环）在
  `task_sleep_until` 之后必须显式 `kyield()`——内核线程没有 syscall
  返回路径这个天然调度点。这是 v1.3.0 实测踩到的坑（netd 曾因此
  在 tick 之间自旋，round_robin 门禁被拖死）。

### 8.5 教学边界（如实记档）

- 无分片/重组、无 IP 选项；UDP 发送校验和置 0、接收不校验；
- 无 TCP、无 DHCP/DNS、无 SO_REUSEADDR、无 select/poll；
- ICMP 只做 echo；ping 的 id/seq 是全局单发状态，并发 ping 不支持；
- 无网卡：`net_init` 打印 `network disabled`，gate K 的 e1000/ARP/
  网关 ICMP 项打印 skipped，内核照常启动。
