# Novix 设计文档

Novix 的灵感来自 **Linux 的 PCB（进程控制块）进程管理模型**，
并在此基础之上开发而成。项目起点是 `src/`（Linux 内核模块）：
它以 PCB 为核心模拟进程管理——伪造的 PCB、伪造的上下文切换、
伪造的内存记账。Novix 由该模块演进而来，成为**真正的操作系统内核**：
不再模拟进程管理，而是真正引导、真正切换 CPU 上下文、真正管理页表、
真正从 ring0 进入 ring3 运行用户程序、真正在多个核心上并行调度。

本文描述 v1.3.0 的架构现状。跨版本"定死不动"的契约
（地址空间分区、信号编号、syscall ABI、SMP 不变量）见仓库根目录
[DESIGN.md](../../DESIGN.md)，版本计划见 [ROADMAP.md](../../ROADMAP.md)。

## 1. 目标与非目标

**目标（已达成）**
- x86_64 长模式，Multiboot 1 + a.out-kludge 引导，QEMU `-kernel`
  直启（无需 GRUB/ISO）
- 真实的抢占式多任务：每核 LAPIC timer 100Hz 驱动的完整寄存器
  上下文切换，5 种可切换调度策略（PRIORITY / RR / FCFS / EDF /
  RMS）带老化机制
- **SMP 多核（v0.7.0）**：MP 表拓扑发现、AP 启动、自旋锁 + 锁次序、
  每 CPU 数据（%gs）、TLB shootdown IPI
- 真实内存管理：物理页位图 + 引用计数、内核堆、四级页表
  （**Rust 模块** paging.rs）、按需分页、COW fork、交换
  （kswapd 时钟算法）、匿名 mmap
- ring3 用户态：int 0x80 系统调用（57 个，含 dup2/rename/rmdir/
  setreuid/access/clone/setpgid/socket/bind/sendto/recvfrom/ping）、ELF64 加载器、
  每进程独立地址空间、sbrk 堆 + 用户态 malloc/free、信号
  （捕获/屏蔽/sigreturn 蹦床）、管道、argv/envp 传递
  （main(argc,argv) + environ）
- 文件系统：VFS 抽象 + 挂载表（遮蔽/合并/卸载）+ ramfs +
  devfs 设备文件 + **FAT32 持久化根文件系统（v0.8.0，LFN 读写）**
  + 每进程 fd 表 + initrd 打包 /bin + **Unix 权限位与 per-task
  cwd（v0.9.0）**
- **磁盘与驱动（v0.8.0）**：ATA PIO 主盘（LBA28 + MBR 分区）、
  统一驱动模型（probe→init→/dev 发布）、CMOS RTC 墙钟（`date`）
- **用户与登录（v0.9.0）**：(ruid,euid)/(rgid,egid) 四元组身份贯穿
  VFS 权限检查、
  getty→login→sh 登录链（/etc/inittab respawn）、PBKDF2-HMAC-SHA256
  密码（/etc/passwd + /etc/shadow）、SUID exec（/bin/passwd）
- **脚本化 shell、用户态 init 与开箱注册（v1.0.0）**：osh
  （管道/重定向/后台/变量，38 号 DUP2 接线）、内核 pid 1 监督
  /bin/init 读 /etc/init、/etc/motd；**开箱注册**——出厂镜像
  零账户，getty 空账户分支引导 /bin/register 首启注册向导
  （root 密码 + 首个用户），第一次开机的人自己创建凭据
- 双路控制台输入（PS/2 键盘 + COM1 串口，轮询兜底）驱动的
  交互 shell（Tab 补全 / 命令历史 / 行编辑 / Ctrl+C）
- **v1.1.x 交互与安全补齐**：行编辑、rename/rmdir、PBKDF2、
  守护栈、environ、文本工具箱、身份四元组、procfs（见 §4.13）
- **网络入门（v1.3.0）**：PCI 扫描 + e1000（MMIO + DMA 环）、ARP、
  IPv4、ICMP echo、UDP；socket 走 fd 表；`netd` 轮询收包；
  `/bin/ping` 与 `/bin/nc`；无网卡时照常启动（见 §4.15）
- C + Rust 双语言内核；内建自测试套件（无断言不发布，双核 60 项 /
  单核 60 项 / 无网卡 60 项），
  串口日志可用于 CI

**非目标（1.4+）**
- TCP 与 socket VFS 完整化、RX 中断/NAPI、文件回写 mmap、
  fsck/日志、ATA 中断模式（以上均在 ROADMAP）

## 2. 从模块到 OS 的映射

| 模块（src/） | Novix（os/kernel/） | 变化 |
|---|---|---|
| pcb.c 模拟 PCB | task.c | 真实内核栈 + 真实寄存器帧 + fd 表 + on_cpu 所有权 |
| scheduler*.c 模拟调度 | sched.c + isr.S | 每核 LAPIC timer 抢占，真实栈切换，全局就绪队列 + sched_lock |
| scheduler_context.c 伪造寄存器 | pt_regs（22 qword）+ iretq | 真实保存/恢复 SS..R15 |
| memory.c 虚拟记账 | pmm.c + heap.c + paging.rs + mm/ | 真实物理页（含引用计数）+ 四级页表 + VMA/按需分页/交换 |
| file_system.c 内存链表 mock | fs/vfs.c + fs/ramfs.c + fs/namei.c + fs/devfs.c + fs/procfs.c | inode/f_op/i_op 分层的真 VFS（v0.2.0）+ 管道（fs/pipe.c，v0.5.0）+ 只读 procfs（v1.1.8） |
| （模块无对应物） | drivers/ + fs/fat32.c | v0.8.0 全新：ATA 盘 + FAT32 持久根 + 统一驱动模型 + RTC 墙钟 |
| signal.c 打印日志 | signal.c | 真信号：生成/投递/sigreturn 蹦床三段式（v0.5.0）✅ |
| security.c 明文口令 | user/（login/passwd/register/etc.c）+ sha256.c | 真登录：PBKDF2-HMAC-SHA256 /etc/shadow、getty→login→osh、SUID（v0.9.0）+ 首启注册向导（v1.0.0）✅ |
| smp.c 空壳 | smp/（mp.c + apic.c + smp.c + trampoline.S）| 真多核：AP 启动/自旋锁/IPI/TLB shootdown（v0.7.0）✅ |
| procman ioctl | syscall.c int 0x80 | 真正跨越特权级，52 个编号；原来的假 /proc/procman 由真 procfs（v1.1.8）接棒 |
| comprehensive_test 无断言 | ktest.c | 全部带断言 + CI 退出码，双核 53 项（单核 52） |

## 3. 架构

```
QEMU (x86_64, -smp 2, -m 128M, IDE 硬盘 + RTC localtime)
 └─ Multiboot(kludge) → boot.S（长模式蹦床）→ kmain
      ├─ console (VGA 0xB8000 + COM1 串口，整消息原子写出)
      ├─ GDT64/TSS64（每核私有）, IDT64（共享）, IOAPIC/LAPIC（8259 停用）
      ├─ smp/mp.c: MP 表解析（EBDA/基本内存末 KiB/0xE0000 三段扫描）
      ├─ smp/smp.c: AP 蹦床（复制 0x8000）→ INIT-SIPI-SIPI → ap_entry
      │   每核：私有 GDT/TSS → 共享 IDT → %gs 锚 → LAPIC → per-CPU idle
      ├─ percpu.c: struct cpu{}[] + gs:0 自指锚，this_cpu() 走 %gs
      ├─ PMM 位图 + 每页引用计数 [RAM_TOP 内]，boot 期预留 1024 帧 swap 槽池
      ├─ 内核堆（空闲链表分配器）
      ├─ paging.rs (Rust): 四级页表 PML4/PDPT/PD/PT，内核 2MiB 大页
      │   恒等映射，用户 4KiB，invlpg，COW 克隆，PTE 裸读写
      ├─ mm/vma.c: 每进程 VMA 链（FILE/ANON，惰性映射，相邻匿名段合并）
      ├─ mm/swap.c: kswapd 水位触发扫描，时钟算法（PTE_A 二次机会），
      │   换出/抛弃后广播 TLB shootdown IPI
      ├─ fs/: namei.c 路径解析 + 挂载表（8 槽：遮蔽/合并/卸载）|
      │        vfs.c VFS+fd 表 | ramfs.c 堆 backed 文件系统 + initrd
      │        解包 | fat32.c 持久根文件系统（LFN 读写、簇分配、
      │        独立实例可重挂）| devfs.c /dev 发布 | pipe.c ringbuf
      │        管道（EOF/EPIPE）
      ├─ drivers/: driver.c 统一驱动模型（probe→init→/dev）|
      │           ata.c PIO 主盘（IDENTIFY/LBA28/MBR/FLUSH，ata_lock）
      │           rtc.c CMOS 墙钟（UIP/BCD/boot_time 快照）
      ├─ task.c: PCB/内核栈/首帧伪造/僵尸回收/fork(COW)/exec/waitpid
      ├─ sched.c: 全局就绪队列 + sched_lock + on_cpu 所有权协议；
      │   PRIORITY/RR/FCFS/EDF/RMS + aging，每核本地抢占
      ├─ signal.c: 生成/投递（两投递点）/sigreturn 蹦床/sigprocmask
      ├─ isr.c: 异常分流（ring3 杀进程 128+signo / ring0 panic）、
      │   IPI 处理、dump_regs（CR3/CR2/LAPIC id/GS base 分诊行）
      ├─ syscall.c: int 0x80 → 57 个编号（exit..ping）
      ├─ elf.c: ELF64 登记式加载（FILE VMA 惰性映射）+ argv/envp 压栈
      ├─ ktest.c: 60 项自测（2 CPU；1 CPU / 无网卡同为 60）
      │   ——3 early + 21 mt + 7 fs + 4 vm + 5 smp + 4 disk + 5 uid + 4 osh + 7 net
      └─ shell.c: 串口/键盘交互 shell（20 命令 + Tab 补全 + 历史，
          v0.9.0 起 console=debug 调试后门；v1.0.0 起默认路径是
          内核 pid 1 监督用户态 /bin/init）
用户程序 os/user/（55 个）: crt0 + ulib(malloc/printf/syscall 包装)
  + sha256(用户态孪生) + etc(登录世界共用 /etc 解析)，
  hello, spawner, fault_div, fault_segv, stackovf, filetest, forker,
  forkacct, execer, malloctest, sigtest, masktest, pipetest, memhog,
  getty, login, osh, id, whoami, who, passwd, useradd, register,
  cat, touch, uidtest, euidtest, shadowtest, echo, grep, init, iotest,
  ls, pwd, rm, cp, mv, mkdir, rmdir, date, sleep, uname, clear, env,
  wc, head, tail, which, find, cut, thread_hello, threadmix, smpvm,
  ping, nc
构建期: tools/mkramfs.py 将用户 ELF64 打包为 NRFS initrd 嵌入内核，
        启动时 ramfs_mount_initrd() 解包到 /bin/；tools/mkfatimg.py
        生成 64 MiB FAT32 镜像（MBR + LBA 2048 分区 + LFN 项）作
        IDE 主盘，-append root=/dev/hd0 时 FAT32 根接管（kmain）
```

## 4. 关键机制

### 4.1 统一中断帧 pt_regs（22 qword）
所有中断/异常/系统调用共用一种栈帧布局（`isr.h`）：15 个 GPR +
int_no/err + rip/cs/rflags/rsp/ss。长模式下 CPU **总是**压入
rsp/ss（i386 的"ring3 才有"判断退役）。`isr_common` 汇编保存全部
上下文后调用 C `isr_handler`，其返回值作为新栈指针装回 RSP——
一次 `iretq` 同时完成"恢复"与"切换"。新任务首帧在 C 中伪造：
rip=入口、rflags=0x202(IF)、内核线程 cs=0x08/ss=0x10、用户进程
cs=0x1B|3/ss=0x23|3+用户栈。

### 4.2 上下文切换与任务所有权（v0.7.0）
`schedule()` 在每核的 tick/阻塞点被调用，全程持 sched_lock：
1. 若 prev 仍归本核所有（`on_cpu == c->id`）：保存 `prev->kesp`
   （当前帧地址）、RUNNING 降级 RUNNABLE、**停泊 prev（on_cpu=-1）**
   ——停泊与选定后继在同一临界区原子完成
2. 从全局就绪队列按策略选出 next（条件：RUNNABLE **且** 已停泊，
   `task_pickable()`）；队列空则退到本核私有 idle
3. **收养 next（on_cpu=c->id）**、`next->page_dir != CR3` 则重载、
   TSS RSP0 换栈、用户任务在此投递 pending 信号（CR3 已装载，
   用户栈可写）
4. 返回 `next->kesp`（旧帧或首帧），epilogue `iretq`

所有权协议是 SMP 正确性的基石：任务置 SLEEPING 后、真正切出前
存在窗口，远端核的 tick/task_wake 可能把它翻回 RUNNABLE——没有
所有权标记时第二个核会"偷"走一个仍在原核栈上执行的任务，
双核共写 kesp/共享内核栈（v0.7.0 开发期 kswapd panic 的根因）。
契约全文见根目录 DESIGN.md §5.2。

### 4.3 同步模型（v0.7.0）
- **自旋锁**（`spinlock.h`）：xchg 忙等 + pause；`_irqsave` 变体
  才动中断标志——cli/sti 只护本核，持锁中断重入同一把锁是 SMP
  经典死锁
- **锁次序**（成文于 spinlock.h 头注）：
  `sched_lock > fs_lock/pipe > pmm_lock/heap_lock > console_lock`；
  pmm/heap/console 是叶子锁，持有时不得再取任何锁
- 持锁禁区：阻塞/睡眠、kmalloc（拿 heap_lock，注意次序）、
  kprintf 拿 console_lock（叶子上可用）
- 控制台整条消息单次持锁写出（多核并发输出不交错）；
  panic 直通模式（持锁者死亡时崩溃信息仍可打印）
- 页引用计数（COW 用）全部在 pmm_lock 内增减

### 4.4 地址空间
- 内核恒等：低 2MiB 大页映射，**共享进每一个用户页目录**——
  syscall 在调用者 CR3 上直接解引用用户指针，无需跨 CR3 拷贝
- 用户分区（根 DESIGN.md §1 为权威）：代码 `0x4000_0000` 起、
  brk 堆至 `0x8000_0000`、匿名 mmap 从 `0x8000_0000` 向上、
  栈顶 `0x7FFF_FFFF_E000`（8 页 = 32 KiB；栈下 4 页永不映射，
  即 guard 区，且 mmap 上限 USER_MMAP_LIMIT 压在 guard 之下；
  v1.1.4 起无界递归变成干净的 SIGSEGV）
- VMA 惰性映射：ELF 段只登记 FILE VMA；#PF 命中 → FILE 页从
  inode 读入 / ANON 页清零 / 换出标记（PTE 位 10）从槽读回；
  未命中维持 SIGSEGV。**内核态缺页同路径解析**（syscall 在
  调用者页表上解引用用户指针，ring0 #PF on 用户地址是常态）
- 交换：PMM 预留 1024 帧槽池；kswapd 水位触发，脏 FILE 页按
  MAP_PRIVATE 语义换出（绝不回写 ramfs ELF inode），COW 共享页
  跳过；fork 前 swap_prefault 赎回全部换出页
- TLB 语义（v1.2.0 线程后修订）：一个任务至多在一核运行，但一个
  用户页目录可以同时加载在多核——`CLONE_VM` 线程共享 (mm, page_dir)，
  各自拥有 on_cpu 归属。任务切换必重载 CR3 全量冲刷，但不能据此
  推出"同一页目录只有一核在用"：`refs==1` 的 COW/munmap/缺页本地
  invlpg 即可；`refs>1` 的 COW/munmap/brk 收缩必须广播 shootdown，
  否则兄弟线程的只读 TLB 项会继续读旧帧（`smp_shared_mm` 门禁覆盖
  这一场景）；kswapd 改写**他人** PTE
  时同样广播（对端按 CR3 匹配）。
  shootdown 请求进入 (pd, [lo,hi)) 环形队列（64 项）——
  munmap/brk 收缩整段一次广播，接收端宽范围（>32 页）直接全量
  冲刷，落后超过队列深度则重载 CR3；旧单槽邮箱会被新请求覆盖而
  丢失范围，环形队列消除了这一竞态。fork 的 COW 复制仍为收尾
  一次 CR3 重载（原逐页 invlpg）

### 4.5 SMP 启动（v0.7.0）
- `mp.c` 解析 MP Table（`_MP_` 浮动指针三段扫描 + PCMP 表 CPU
  条目；PCMP 头 44 字节，oem_ptr/oem_size/oem_count 三字段易漏；
  SeaBIOS 在 HTT 开启时每封装只报一个逻辑 CPU，QEMU 需
  `-smp N,sockets=N`）
- `trampoline.S` 位置无关蹦床复制 0x8000，复用内核 PML4；
  BSP 发 INIT-SIPI-SIPI，AP 经长模式进 `ap_entry()`
- AP 初始化次序钉死：**私有 GDT/TSS → 共享 IDT → %gs 锚 →
  LAPIC → per-CPU idle → 门前停泊**（先 GDT 后 IDT：蹦床迷你
  GDT 的 0x08 仍是 32 位描述符；GS 最后：此后才可安全读
  this_cpu()）；BSP `smp_release()` 开门后 AP 解屏蔽 LAPIC
  timer 收养 idle 加入调度
- 时钟：每核 LAPIC timer 100Hz tick + 本地抢占；PIT 退居 BSP
  校准基准

### 4.6 控制台输入（双路 + 兜底 + 行编辑）
- PS/2 键盘（IRQ1）：scancode set 1 → ASCII；COM1 串口（IRQ4）：
  `-serial stdio` 终端输入走这条路，CR→LF 归一化
- 两路汇入同一环形队列；`keyboard_getchar()` 轮询时顺带排水串口
  RX（锁保护），即使中断丢失也能收到字符——CI 场景的关键可靠性
- 行编辑：Backspace（0x08/0x7F 双收）、Tab 补全（命令表 +
  `spawn` 参数经 vfs_dir_foreach 单遍枚举 /bin，多匹配 bash 式列出）、
  ↑/↓ 历史（16 条环形，串口 ESC[A/B 与 PS/2 0x48/0x50 统一翻译）、
  Ctrl+C → SIGINT 给前台任务

### 4.7 文件系统
Linux VFS 的教学级缩影，核心是两类操作表的分离：

- **`inode_operations`（目录树形）**：`lookup/create/mkdir/unlink/
  truncate/readdir/foreach`——路径解析（namei.c）只通过它逐级下钻；
  foreach（v1.2.0）是单遍目录枚举，`vfs_dir_foreach` 一次解析 +
  一次扫描流式交付全部表项（readdir(idx) 逐项取会 O(N²) 重扫；
  FAT 实现为锁内快照 + 锁外交付——ls 的回调会 stat 再进 fat_lock）
- **`file_operations`（打开后行为）**：`read/write/close`——设备、
  普通文件与管道在此统一（"/dev/console 是一个文件"的最小实现）
- **ramfs**：节点树 + 数据缓冲住内核堆，扩容走"分配-复制-释放"
  （堆没有 realloc）
- **fd 表**：PCB 内 `struct file *fd[16]`；fd 0/1/2 = /dev/console；
  `task_exit()` 释放全部 fd（kill 路径由 waitpid 兜底，幂等）
- **管道**：匿名 inode（无路径，f_op 路由）+ ringbuf 4096；空/满
  返回 EAGAIN_RETRY(-2) 由 ulib 包装成阻塞语义；对端全关 →
  EOF 0 / EPIPE -1
- **挂载表**（namei.c，8 槽，v0.8.0）：`vfs_mount` 把任意文件系统
  根钉在父目录名下；lookup 时挂载**遮蔽**底层同名项，`..` 从挂载根
  爬回父目录，readdir 先列挂载点再列本体（`ls /` 里 dev、tmp 与
  FAT 本体同框），`vfs_unmount` 干净拆除
- **FAT32**（fat32.c，v0.8.0）：BPB + 全 FAT 扫描定空闲簇（FSInfo
  只是参考）；`dir_walk` 单遍扫描器统一 lookup/readdir/foreach/
  create/unlink 五路径；LFN 读写（8.3 别名恒大写，`needs_lfn` 须
  大小写敏感比较）；写 = 簇分配 + FAT 链接 + dirent 追加/尺寸回写
  ——链尾缓存 (last_clus, chain_len) 使追加 O(1)（v1.2.0，原每次
  写全链遍历），整簇读写直取直写调用者缓冲、bounce 仅服务部分簇
  ；删 = 0xE5（含 LFN 区间）+ 簇链归还；fat_lock + per-instance
  锁；inode 按 (父簇, sname) 键控缓存
- **根文件系统切换**（kmain.c）：`root=/dev/hd0` 时 FAT32 根取代
  ramfs 根，ramfs 只留 /dev、/tmp 两个目录钉在 FAT 根下；无 FAT
  卷则诚实回退 ramfs
- **已知限制**：inode 无引用计数、无 rmdir（非空目录）、无 fsck/
  日志；权限位与属主只活 in inode 缓存（FAT 不存 Unix 位，boot 期
  fs_perm_fixup 重建，运行期改动不落盘）

### 4.8 信号
三段式（生成/投递/执行），信号集 1..31，SIGKILL 不可捕获不可
屏蔽：

- **生成**（`signal_send`）：目标可捕获 → 挂 `sigpending` 位
  （屏蔽与否投递时才查，POSIX 语义）；否则立即默认终止
- **投递**：仅两处改写 pt_regs——`isr.c` 中断/syscall 返回路径 +
  `sched.c` 切换到目标任务时（须 CR3 已装载，保存帧写到用户栈）；
  内核帧（cs&3 != 3）跳过；每帧只投一个，余下等 sigreturn 后再投
- **执行**：用户栈压 `[sigrestorer | 保存的 pt_regs]`，帧改写
  rip=handler、rdi=signo；handler `ret` 进蹦床 → SYS_SIGRETURN
  恢复原帧。fork 继承 handlers/mask，不继承 pending（POSIX）

### 4.9 磁盘、驱动模型与墙钟（v0.8.0）
- **统一驱动模型**（driver.c）：`device_driver{name, probe, init}` +
  `device{name, mode, f_op}`；boot 期静态总线遍历 probe→init→注册
  表，devfs 经 `ramfs_mknod` 发布成 /dev 节点（console/null/zero/
  hd0——块设备 `<blk>`，f->pos 计扇区的裸块访问）。注册表 boot 后
  只读无需锁；设备 fops 自带硬件锁（hd0→ata_lock，通道级叶子锁：
  寄存器组是共享状态，双核交叠命令会互踩）
- **ATA PIO**（ata.c）：主通道主盘；先嗅总线（空槽位读回 0xFF 即
  无盘）再 IDENTIFY 取扇区数；LBA28 读写 + 写后 FLUSH CACHE 落盘；
  同步轮询（每扇区 200K 次 status 轮询上限），IRQ 模式留 1.x；
  MBR 分区表解析（首个分区 LBA 2048 起）
- **RTC**（rtc.c）：CMOS 0x70/0x71（索引位 7 顺带屏蔽 NMI）；等
  UIP 更新周期过去、整组读回、秒值复读证明稳定；BCD 按 B 寄存器
  DM 位解码、12 小时制 PM 位兜底；世纪寄存器不通用，年 = 2000+yy。
  启动拍 boot_time 快照；`date` 打本地时间 + unix 秒 + uptime
  （无时区机制，诚实标注 local）
- **断电语义**（ktest fat_powercycle）：另起独立 fat32_mount 实例
  读同一张盘——RAM 状态骗不过重挂，只有真到达盘片的数据幸存；
  读完 vfs_unmount 即"关机"

### 4.10 用户与登录（v0.9.0）
"你是谁"的唯一权威来源是 `task->ruid/uid/rgid/gid`（uint16_t，
v1.1.7 起 real/effective 拆分）；
契约全文（继承规则、setuid 语义、SUID、权限检查点）见根目录
DESIGN.md §6。

- **登录链**：v0.9.0 由内核 getty_loop 读 /etc/inittab 拉起 getty；
  v1.0.0 起内核 pid 1 改为监督用户态 /bin/init（见 §4.11），init 读
  /etc/init 脚本执行——
  fork+exec /bin/getty（打 /etc/issue、读用户名）→ 同 pid exec
  /bin/login <name>（/etc/shadow 校验 PBKDF2-HMAC-SHA256，旧
  salted-SHA-256 行登录成功即原地升级；错误用户名
  与错误密码同报 "Login incorrect"；3 次失败 3 秒刹车；成功 →
  写 utmp → setgid/setuid 降落 → chdir(home) → exec(sh, "-sh")）。
  链上每个环节同 pid 换程序，shell 退出即整链归零，init 收尸后
  respawn（SysV 规则）；`console=debug` 保留内核 shell 作调试后门
- **权限检查**（vfs.c `vfs_permitted`）：uid 0 全通过；否则按
  inode 属主比对 owner/group/world 三选一（owner 胜 group 胜
  world）。检查点：open（含 O_CREAT 父目录 W、O_TRUNC/APPEND 的
  W）、unlink、mkdir、chdir（目录 X）；新文件属主 = 创建者
- **FAT32 权限补正**（kmain.c `fs_perm_fixup`）：FAT 不存 Unix
  位，boot 期对 inode 缓存一次性补正——/bin 全部 +x、/bin/passwd
  加 S_ISUID、/etc/shadow 收 0600、/home/<name> 按 /etc/passwd
  chown
- **SUID exec**（task_exec/task_create_user 同规则）：二进制带
  S_ISUID 且属主非调用者 → **euid** 改采文件属主，ruid 留作调用者
  记录（v1.1.7 起 effective/real 拆分）；/bin/passwd 是系统唯一
  SUID 二进制。权限判定看 effective 对，SUID 程序按调用者身份
  裁决时用 access(2)（real 对）
- **密码体系**：PBKDF2-HMAC-SHA256 三份同算法——内核 sha256.c、
  ulib 用户态一份、构建期 tools/mkpasswd.py（salt 8 字符、迭代数
  逐行记录、默认 4096 次，v1.1.3 起）；旧 salted-SHA-256 行在下次
  成功登录时原地升级。v1.0.0 起出厂镜像零账户（见 §4.12），凭据
  只来自首启注册向导与 passwd/useradd；shadow 里仅留 shadow-only
  的 "kck" 锚点行（不是账户，shadow_roundtrip 的宿主/内核哈希
  契约仍以它为证）
- **每进程 cwd**：`task->cwd`（namei 持有 inode 引用），chdir 校验
  X 位；相对路径解析从 cwd 起步；fork/spawn 继承，exec 保持
- **已知限制**：权限补正不落盘（重启重建，运行期 chown/useradd
  同样不持久）；logout 不清 utmp 行；单 tty（COM1）；PBKDF2
  迭代数固定 4096（无自适应调参）

### 4.11 脚本化 shell 与用户态 init（v1.0.0）
- **DUP2（38 号）**：新 fd 并入调用者的打开文件描述（共享偏移），
  目标 fd 隐式 close——osh 管道/重定向的唯一接线方式
- **osh**：fork+exec 每个管道级，父进程持 pipe 两端再逐级 dup2 进
  子进程的 0/1；`$VAR` 在切词前展开；词槽 arena 保证 argv 是规范
  C 字符串；后台作业表 exit 前 kill+reap
- **用户态 init**：内核 pid 1 只做监督（/bin/init 死了就重生）；
  /bin/init 读 /etc/init——一次性行顺序 spawn+wait，首个 respawn
  行监督到底；无脚本时回退 /etc/inittab 契约
- **elf argv 对齐修复**：argv 数组位置钉死在 argc_off+8，v0.9.0 的
  8 字节空洞（arr_beg≡0 mod 16 时 argv[0] 读到未写栈）根除
- **/tmp 0777**：凡人重定向的前提（无 sticky 位，教学取舍）

### 4.12 开箱注册（v1.0.0）
- **零账户出厂镜像**（mkfatimg.py）：/etc/passwd 出厂为空、
  /home 出厂为空，shadow 只留 shadow-only 的 "kck" 锚点行
  （不是账户，不触发也不阻塞注册）；构建期密码生成与
  etc-passwd.txt 账本退役——凭据只来自开机时的人
- **getty 空账户分支**：开机先问 `etc_user_count()`（etc.c，
  与 passwd_scan 同有效性规则）；为 0 就同 pid exec /bin/register
  而不是打印登录提示，注册退出回 init respawn，下一轮循环
  自然给出登录提示
- **/bin/register 两步向导**：① root 密码（没有管理员的系统
  useradd 永远无人能跑）；② 首个普通用户（uid 自 etc_max_uid()+1
  起、下限 100；空用户名 = 跳过，仅 root 系统同样合法）。密码
  两次输入关回显、三轮失败刹车；写入 **shadow 先行**——中断
  重跑只留可按名替换的 shadow 行，绝不留"有 passwd 条目却无法
  登录"的半成品；root 条目先查重再 append；/home/<name> 由向导
  mkdir+chown（与 useradd 同一条运行期路径）
- **存续与幂等**：注册结果落在 FAT32 盘上，重启后 getty 看到非零
  账户数即直奔登录，向导不再出现

### 4.13 v1.1.x 交互与安全补齐

- **行编辑（v1.1.1）**：串口 ESC 序列与 PS/2 扫描码在键盘层统一
  为逻辑键（↑↓←→/Home/End/Ctrl-U/Ctrl-W），内核 shell 与 osh
  共用同一编辑器状态；堆起点改为链接器符号，根除启动期 #DF
- **rename/rmdir（v1.1.2）**：45/46 号系统调用，vfs_rename 原地
  改 inode（两父目录 W 检查）；mv 同挂载走快路径、跨挂载回退
  复制+unlink；FAT unlink 拒绝目录
- **栈守护（v1.1.4）**：用户栈 8 页（32 KiB），栈下 4 页永不映射，
  mmap 上限（USER_MMAP_LIMIT）压在其下；无界递归 → 干净 SIGSEGV
- **环境变量（v1.1.5）**：exec 新栈布局 `[argc][argv][envp][strings]`，
  argv/envp 均 NULL 结尾；crt0 发布 environ；osh 的 export 区分
  赋值与环境导出，$PATH 决定命令查找
- **文本工具箱（v1.1.6）**：wc/head/tail/which/find/cut，纯用户态，
  零内核改动
- **身份四元组（v1.1.7）**：ruid/uid/rgid/gid 拆分 + setreuid/
  setregid/access；SUID 只抬 effective
- **procfs（v1.1.8）**：(name, generator) 静态表 + 每 inode 生成器，
  read 现生成；/proc/{uptime,version,meminfo,cpuinfo}，目录 0555、
  文件 0444，无写路径

### 4.14 线程、作业控制与性能二轮（v1.2.0）

- **clone(2)（50 号）**：CLONE_VM 线程共享引用计数的 (mm, page_dir)
  对（`struct mm.refs` 原子计数），自有内核栈与 fd 表副本；每地址
  空间锁 `mm.lock` 串行共享 CR3 上的并发 fault/sbrk/mmap/kswapd；
  exec 在共享 mm 上拒绝。fork 语义一字未动（完全 COW 复制）
- **最小 pthread**（ulib）：create/join/exit/mutex 四件，
  /bin/thread_hello 双线程互斥计数 20000 分毫不差并自证跨核并行
- **进程组与 Ctrl-C**：setpgid(51)/getpgrp(52)；osh 每个作业一个
  进程组，前台组经 ioctl TCSETPGRP 注册进键盘输入层，Ctrl-C 在
  **入队时**拦截并广播 SIGINT（前台作业 rc=130，后台与提示符存活）
- **销毁单遍**：mm_release 的 swap 槽回收并入页表销毁遍历
  （paging.rs free_pd 经 `mm_swap_slot_release` 放槽）——原按 VA
  预扫每页一次四级查表；前提是 unmap 清零 stale swap 标记
- **exec 的 CR3 顺序（2026-12-14 修复）**：先 `paging_load_cr3(new)`
  再 `mm_release_pd(old_mm, old_pd)`。旧代码先销毁旧目录再切 CR3，
  内核仍在旧页表上执行；另一 CPU 复用并清零被释放的页表帧时，
  内核低区映射消失 → ring0 #PF → #DF → 三重故障（trace 实测）
- **收版前性能二轮（2026-11-02）**：lib 宽化（rep movsq/stosq）、
  目录枚举 foreach 单遍（原 readdir(i) 逐项重扫 O(N²)）、FAT32
  链尾缓存 O(1) 追加 + 整簇直读直写、fork 单次 CR3 重载、TLB
  shootdown 范围环形队列、pmm ctz/next-fit、heap O(1) 空闲计数、
  ATA rep 串指令
- 契约全文见根目录 DESIGN.md §7（mm 引用计数、每地址空间锁、
  进程组路由、教学偏差清单）

### 4.15 网络（v1.3.0）

- **PCI 与设备**：CF8/CFC 配置空间扫描找 `8086:100E`；BAR0 是
  MMIO，落在 boot.S 已建的 [3 GiB, 4 GiB) supervisor 恒等映射内
  （与 APIC 同区，无新映射 API）。复位后从 EEPROM 读 MAC
  （52:54:00:12:34:56），CTRL.SLU 建链，STATUS.LU 判链路。
- **DMA 环**：8 项 TX + 8 项 RX 描述符，环与缓冲区全部来自内核堆
  （恒等映射故 kmalloc 地址即物理地址）。TX 用 `tx_busy[]` 记住
  哪些槽尚未被硬件回写 DD；RX 每次处理把描述符交还（RDT）后轮询
  下一项。**收包是轮询**：`netd` 内核线程每 tick 调一次
  `e1000_poll()`，不在中断上下文——RX 中断与 NAPI 下半部是 v1.4。
- **协议**：ARP 请求/应答 + 4 项缓存（100 ms 限速）、IPv4 首部
  校验和、ICMP echo 请求/应答、UDP（发送校验和置 0）。目标为本机
  地址的 UDP 直接入 socket 队列，127.0.0.1 等价；本机 ping 返回
  0 ms。因此无网卡时回环语义仍成立。
- **socket = 文件**：`socket(2)` 分配 `struct nsock`（内嵌 inode），
  装进 `struct file` 走 `fd_install`；`f_op->read/write/close` 分别
  对应接收、发送（需先 sendto 记住 peer）与释放。`dup2`/fork 继承
  /close 全部复用既有 fd 机制。每 socket 4 条 512 字节队列，
  最多 8 个 socket；未 bind 的首次 sendto 自动取 49152+ 临时端口。
- **五参数 ABI**：sendto/recvfrom 的 sockaddr 指针走 r10、长度走
  r8（int 0x80 破坏 rcx）。ARP 未解析返回 -2（与 pipe 同值），
  ulib 以 usleep 重试；接收空队列 -2，`urecvfrom` 循环即阻塞读。
  内核侧调用者在 `task_sleep_until` 后必须显式 `kyield()`（内核
  线程没有 syscall 返回路径的调度点——v1.3.0 的 netd 自旋教训）。
- **无网卡回退**：`net_init()` 打印 `network disabled` 后返回，
  `net_start()` 不建 netd；gate K 的硬件项打印 skip，回环/自 ping
  照过。`build.py test -nonet`（QEMU `-nic none`）专门验证它。
- **工具**：`/bin/ping`（默认 10.0.2.2，逐包 RTT + 统计）、
  `/bin/nc`（无参数走 127.0.0.1:7000 回环自检，带参数单发 UDP）。
- 契约全文见根目录 DESIGN.md §8。

## 5. 构建与运行
- 编译器：zig cc（clang+lld，`-target x86_64-freestanding`，
  `-mno-red-zone`）+ rustc（`x86_64-unknown-none` staticlib，
  `-C relocation-model=static`）；Windows 下工具链内置于 `tools/`
- `python build.py` 全量构建（保留交互盘，缺失才创建）；
  `build.py image` 显式重建交互 FAT32 盘（清空账户）；
  `build.py run` QEMU 交互（默认 2 CPU）；
  `build.py test [-smp N] [-nonet]` 无人值守自测，校验串口标记、
  零失败汇总和在线 CPU 数，不再只看 isa-debug-exit 退出码；
  `build.py verify` 串跑双核、单核、无网卡和 shell 四套门禁
- `python tools/test_shell.py`：交互式 shell 自动化（131 项检查，
  三会话：console=debug 内核 shell 全量回归 54 项 + 首启注册/
  登录/脚本化/工具箱/线程作业控制/网络 75 项 + 注册账户断电存续
  2 项，会话跑在 2 CPU 上；使用一次性 `build/shell-hd.img`，
  启动时从 build/user 重建，不覆盖交互盘）
- 用户程序构建为 ELF64 后由 `tools/mkramfs.py` 打包 NRFS initrd
  嵌入内核，启动时解包挂到 `/bin/`；`tools/mkfatimg.py` 同步生成
  64 MiB FAT32 镜像（同一批 /bin + novix.txt 标记文件）挂 IDE
  主盘，run/test 以 `-rtc base=localtime -append root=/dev/hd0`
  启动——FAT32 做根，无卷时内核诚实回退 ramfs
- `build.py iso`：grub-mkrescue 生成 novix.iso（宿主缺 grub 工具链
  时如实跳过）；`tools/check_syscalls.py` 随构建/测试/`verify` 比对
  docs/syscall.md 与 syscall.h（ROADMAP 验收 #4）
- 收版硬门槛：`build.py test -smp 2`、`-smp 1`、`-nonet` 三跑 +
  `test_shell.py` 全绿

## 6. 与真实 OS 的差距（v1.3.0）

Novix 在"机制"意义上是真实 OS：真引导、真抢占、真跨特权级、
真多核。但与 Linux 等生产级 OS 相比仍有实质差距，如实列出
（与当初"诚实移除假子系统"同一精神）：

| 维度 | 真实 OS（以 Linux 为参照） | Novix 1.3.0 现状 |
|---|---|---|
| 进程创建 | fork()/exec()/COW、线程 | fork/exec/COW **与线程**已落地（v1.2.0：clone(CLONE_VM) 共享引用计数地址空间、每地址空间锁、ulib pthread 四件）；无 CLONE_FILES/SIGHAND 粒度共享 |
| 文件系统 | VFS + 持久化文件系统 | VFS/ramfs/devfs/procfs/管道/FAT32 持久根（LFN）+ 权限位 + per-task cwd 已落地；rename/rmdir 已有（rmdir 限空目录）、无 fsck、权限不落盘 |
| 虚拟内存 | 按需分页、COW、交换、mmap、brk、rmap | 前四者 + 32 KiB 守护栈已落地；无反向映射、无文件回写 mmap |
| IPC 与信号 | 信号、管道、共享内存、socket | 信号+管道+**UDP socket**（v1.3.0，socket 是普通 fd）已落地；无 shm/TCP |
| 多核与同步 | per-CPU 队列、RCU、可抢占内核 | 单全局就绪队列（教学规模够用）；仅自旋锁 |
| 设备驱动 | 统一驱动模型，磁盘/网络/USB | VGA、COM1、PS/2、PIT/LAPIC、ATA 磁盘、RTC 已统一注册进 /dev；**e1000 由 net.c 直接持有**（v1.3.0，尚未进 driver 注册表）；无 USB/GPU |
| 系统调用 | 300+ | 57 个 |
| 安全 | 用户/权限/能力/LSM、ASLR | (ruid,euid)/(rgid,egid) + 登录链 + 开箱注册 + VFS 权限位 + SUID + access(2) + PBKDF2 已落地；无能力/LSM/ASLR |
| 平台 | 64 位、UEFI/ACPI、真实硬件 | 64 位 ✅；仅 QEMU -kernel；poweroff 依赖 isa-debug-exit |
| 网络 | 完整 TCP/IP 协议栈 | ARP/IPv4/ICMP/UDP + e1000（v1.3.0）；无分片、无 TCP、无 DHCP/DNS，收包是 10 ms 轮询而非中断 |
| 时钟 | HPET/RTC 墙钟、时区 | 每核单调 tick + RTC 墙钟（`date` 打本地时间）；无时区机制 |

上述差距即 ROADMAP 的主要来源：1.4 TCP 与 socket VFS 完整化、
2.0 架构演进（真机引导、man 手册等）。线程与作业控制在 1.2.0 落地
（clone(CLONE_VM) + mm 引用计数/每地址空间锁 + pthread 四件 +
进程组 Ctrl-C 路由，契约见根 DESIGN.md §7）；网络入门在 1.3.0 落地
（e1000 + ARP/IPv4/ICMP/UDP + UDP socket，契约见根 DESIGN.md §8）。
