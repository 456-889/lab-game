# Lab 6　进程调度实验报告

赵翊博　2512336　｜　uCore RV64 / Sv39

本实验实现了五个调度类接口，并让同一套内核可以切换七种调度策略。课程的 `make grade` 在 RR 和 Stride 两种配置下均为 **60/60**。默认启动 Stride。原版 `priority.c` 的短测显示，权重从 1 提高到 5 时，循环计数占比从 7.5% 增至 31.0%。固定权重的 30,000 节拍测试中，五个进程获得的节拍数为 2,000、4,000、6,000、8,000、10,000。

依据 [2026 实验指导书的练习要求](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_2_1_exercises.html)、[报告要求](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_5_labs_requirement.html) 和[课程代码](http://oslab.mobisys.top/lab2026/labcode.html)完成。完整提示词见文末附录及[单独的 Markdown 文件](实验提示词.md)。

## 1　从用户程序到调度器

Lab 5 已经能让用户程序通过 `fork` 产生多个执行流。Lab 6 要解决的问题是，这些执行流同时就绪时，谁先占用 CPU，运行多久，以及如何把 CPU 交给下一个进程。我先补齐用户进程的创建、运行与回收，再将时钟接入调度框架。RR 用来验证排队顺序与时间片，Stride 在相同切换机制下改用累计调度值选择进程。最后通过控制到达时刻、服务时间和权重，分开观察响应速度与长期公平性。

### 1.1　前序实验的迁移

| 来源 | 移植内容 | 与本次实验的关系 |
|---|---|---|
| Lab 2 | [物理页管理](kern/mm/default_pmm.c)与 [page_init](kern/mm/pmm.c) | 从 DTB 的范围扣除保留区，按小组 Lab 5 版本使用 First-Fit，匹配当前框架的自检。支持 PCB、内核栈、页表和用户页的分配。 |
| Lab 3 | [陷入入口和返回](kern/trap/trapentry.S) | 从用户态进入时借助 `sscratch` 换到内核栈，保存现场。返回时依据 SPP 准备下一次陷入，最后恢复 sp 并执行 sret。 |
| Lab 4 | [页映射](kern/mm/pmm.c)、[进程上下文](kern/process/switch.S) | 沿用本人的 Sv39 页表遍历、分配失败回滚和大页检查。切换保存并恢复 ra、sp、s0–s11。 |
| Lab 5 | 小组工程中的 [进程管理](kern/process/proc.c)、[VMA 复制](kern/mm/vmm.c)和[系统调用](kern/syscall/syscall.c) | 建立独立地址空间，加载 ELF，回收子进程，并保留 Lab 6 的时间和优先级接口。 |

`do_fork` 在资源准备就绪后才分配 PID、登记父子关系并唤醒进程。`do_wait` 找不到已退出的目标子进程时会进入睡眠。`do_exit` 唤醒等待的父进程并交出 CPU。这三个调用点决定哪些进程能进入就绪队列。移植的验收条件包括完整启动、用户程序可执行、进程可以被回收、退出后的内存总量与创建前一致。

### 1.2　规格和提示词的写法

先从指导书提取入口和后置条件，再查调用者和数据结构，最后把边界条件转成可以运行的断言。附录内按任务给出可复现的提示词。

| 任务 | 输入和前置条件 | 结果与不变量 | 主要验收 |
|---|---|---|---|
| 1-1 | `alloc_proc` 取得一块新 PCB | 旧字段初始化保留，两个队列节点均可独立使用，未入队 | 创建 init、用户进程及多个子进程 |
| 1-2 | 发生 S 态定时器中断 | 重设事件、ticks 加一，有 current 时转交一次 tick | priority 能跨过第 200 个 tick |
| 1-3 | 当前进程可能就绪、睡眠或退出 | 只回排仍就绪的普通进程，空队列选择 idle | 用户程序主动让出、阻塞、唤醒、退出 |
| 2 | 双向链表、合法或已耗尽的时间片 | 尾入首选、摘除后自环、队列归属与数量一致 | 官方 RR 测试和边界测试 |
| 3 | 32 位 stride 和权重 | 取最小值、只计费一次、避免除零和跨界错序 | 官方 Stride 测试、跨界和长期份额测试 |
| 挑战题 | 同一接口和输入序列 | 只改变调度策略，同一定义统计各项指标 | 三组负载、七种策略与时间片对照 |

## 2　功能一　框架、时钟与进程状态

### 2.1　PCB 与时钟更新

[alloc_proc](kern/process/proc.c) 先清零内存，保留 `PROC_UNINIT`、PID −1、启动页表以及进程表和哈希节点的初始化。随后把 `rq` 置空，`run_link` 初始化为自环，`time_slice` 置零，`skew_heap_init` 清空 `lab6_run_pool` 的父子指针。初始 `lab6_stride=0`、`lab6_priority=1`。第一次实际入队时才补齐时间片。扩展策略的预测值和虚拟运行时间随 PCB 一起清零。

[interrupt_handler](kern/trap/trap.c) 在 `IRQ_S_TIMER` 分支先调用 `clock_set_next_event()`，接着递增 `ticks`。只有 `current` 有效时才调用 `sched_class_proc_tick(current)`。这个包装函数将普通进程交给当前调度类，给 idle 直接置重调度标志。时钟路径保留其他中断原因的处理。

### 2.2　调度类和运行队列

[sched.h](kern/schedule/sched.h) 中的 `name` 供启动信息使用。五个函数指针让唤醒、调度和中断路径只依赖接口。策略可以选择不同的数据结构和计费方法，通用代码只需调用选定对象上的函数。

| 接口 | 调用时机 | 责任 |
|---|---|---|
| `init(rq)` | `sched_init` 已确定策略和最大时间片时 | 建立空队列、计数器和策略初值 |
| `enqueue(rq,p)` | 唤醒非当前进程，或当前普通进程仍可运行时 | 登记队列归属、维护节点与时间片 |
| `pick_next(rq)` | 当前状态处理完毕后 | 选出候选者。RR 查看队首，Stride 还要给选中的根计费 |
| `dequeue(rq,p)` | 选中非空候选者后、切换之前 | 从就绪结构摘除并解除队列归属 |
| `proc_tick(rq,p)` | 当前普通进程收到时钟节拍时 | 计费并判断是否提出重调度请求 |

对照小组的 Lab 5 源码，那一版没有独立的 `struct run_queue`。它从 `proc_list` 中当前节点的后继开始环形扫描，遇到可运行者即选中。全局链表还包含睡眠和僵尸进程。Lab 6 保留全局进程表，并新增只保存等待 CPU 的进程的队列。当前进程执行期间已经出队，状态仍可为 `PROC_RUNNABLE`。

- `run_list` 以 `run_link` 串联进程，适合 RR 常数时间的尾插、取首和摘除。
- `lab6_run_pool` 指向斜堆根，适合 Stride 常数时间取最小值，插入和删根均摊为 O(log n)。一个策略使用其中一套节点，进程无须同时进入两套结构。
- `proc_num` 记录排队数量，`max_time_slice` 默认是 5。实现另存最近的 `stride_floor` 和简化 CFS 的 `min_vruntime`，用于放置新到达或唤醒的进程。

### 2.3　初始化、唤醒和算法切换

[kern_entry](kern/init/entry.S) 设置 Sv39 页表和启动栈，跳到 [kern_init](kern/init/init.c)。内核清 BSS、初始化控制台和 DTB，依次完成物理内存、外设中断、异常入口和 VMA 自检。接着 `sched_init` 初始化定时器链表，选定 `sched_class`，将 `rq` 指向静态 `__rq`，设置最大时间片，调用 `init` 并打印类名。之后 `proc_init` 才会创建 idle 和 init，开启时钟与中断，进入 `cpu_idle`。这样第一次唤醒 init 时运行队列已经可用。

[调度框架](kern/schedule/sched.c)中，Lab 5 的 `wakeup_proc` 只需设置就绪状态并清除等待原因。Lab 6 还要在关本地中断期间将非当前进程入队。若只改状态，调度器在队列里找不到刚唤醒的进程。重复唤醒已有警告，调度类也检查 `proc->rq` 防止重复链接。`waking` 只在本次唤醒入队期间有效，用来区分重新就绪与时间片轮转。

在 [Makefile](Makefile) 中，`SCHED=rr` 把 `SCHED_CLASS` 绑定到 `default_sched_class`，默认的 `SCHED=stride` 绑定到 `stride_sched_class`。两者在 [default_sched.h](kern/schedule/default_sched.h) 声明。切换时重新编译调度器绑定代码。添加算法只需提供五个接口、导出类对象并增加编译选项。队列中若已有进程，在线切换还需先冻结队列并迁移节点。本实验在启动时选择策略。

### 2.4　调度流程图

```mermaid
flowchart TD
    A[时钟中断] --> B[保存 trapframe 并进入 trap]
    B --> C[重设时钟并递增 ticks]
    C --> D{current 有效吗}
    D -->|否| R[返回原执行现场]
    D -->|是| E{当前是 idle 吗}
    E -->|是| F[置 need_resched]
    E -->|否| G[调度类 proc_tick 计费]
    G --> H{返回用户态吗}
    H -->|否| R
    H -->|是| I{有 PF_EXITING 吗}
    I -->|是| J[do_exit 置僵尸状态]
    I -->|否| K{need_resched 已置位吗}
    K -->|否| R
    K -->|是| S[schedule 保存并关闭中断 清除标志]
    F --> L[cpu_idle 检查标志]
    L --> S
    M[用户 yield 系统调用置标志] --> K
    N[do_wait 进入睡眠] --> S
    J --> S
    W[wakeup_proc 将非当前进程置为就绪] --> X[调度类 enqueue 加入运行队列]
    S --> O{当前是普通就绪进程吗}
    O -->|是| P[调度类 enqueue 回排]
    O -->|否| Q[调度类 pick_next]
    P --> Q
    X -.供后续选择.-> Q
    Q --> T{找到进程吗}
    T -->|是| U[调度类 dequeue]
    T -->|否| V[选择 idleproc]
    U --> Y[增加 next.runs]
    V --> Y
    Y --> Z{next 与 current 不同吗}
    Z -->|否| AA[恢复本次调用前的中断状态]
    Z -->|是| AB[proc_run 更新 current 和 satp 并刷新 TLB]
    AB --> AC[switch_to 保存旧上下文并恢复新上下文]
    AC -->|首次运行| AD[forkret 到 forkrets 再到 __trapret]
    AC -->|已有现场| AA
    AA --> R
    AD --> R
```

`need_resched` 将请求调度和实际切换分开。用户态陷入后，`trap` 先处理退出请求，再检查重调度标志。内核态中断保留请求，等待合适的调度点。睡眠和退出会直接调用 `schedule`。如果队列里只有当前进程，回排后仍可选中自己，`runs` 加一而 `switch_to` 不执行，因此 `runs` 与实际切换次数可能不同。

## 3　功能二　Round Robin

### 3.1　实现及边界

[default_sched.c](kern/schedule/default_sched.c) 把五个 RR 函数注册到 `default_sched_class`。两种必做算法通过 [sched_common.h](kern/schedule/sched_common.h) 共用时间片和计数维护逻辑。

1. `RR_init` 创建空哨兵并清零计数。若调用者没有提供正时间片上限，就使用 `MAX_TIME_SLICE`。
2. `RR_enqueue` 过滤 idle 和已有队列归属的进程，断言节点已脱链。时间片小于等于零或超过上限才重设，提前让出的进程保留余量。`list_add_before(&rq->run_list, &proc->run_link)` 插在哨兵之前，因而新进程排在队尾。
3. `RR_pick_next` 遇空返回 NULL，非空时用 `list_next` 和 `le2proc` 找到队首 PCB。选择时不改动链表，随后框架调用 `RR_dequeue` 核对归属和数量，摘除节点并用 `list_del_init` 恢复自环。
4. `RR_proc_tick` 在余量为正时扣一。到零时置 `need_resched`，后续 tick 不会把零扣成负数。默认时间片 5 tick，按系统调用每 tick 对应 10 ms 的计时约定，约为 50 ms。

### 3.2　时间片与系统性能

对五个同时到达、各需要 12 tick 的作业，固定服务总量为 60 tick。以下是内核回放结果。响应时间为首次获得 CPU 的时刻减到达时刻，切换次数只计算相邻实际执行任务发生变化的次数。

| RR 时间片 | 平均首次响应 / tick | 平均等待 / tick | 平均周转 / tick | 切换次数 |
|---:|---:|---:|---:|---:|
| 1 | 2.0 | 46.0 | 58.0 | 59 |
| 5 | 10.0 | 44.0 | 56.0 | 14 |
| 10 | 20.0 | 44.0 | 56.0 | 9 |

时间片从 10 减到 1，最后到达队首的任务能更早执行，平均响应时间降至原来的十分之一。代价是更多的上下文切换。在本内核中，每次真正换进程都可能涉及页表切换、TLB 刷新和缓存扰动。回放只统计切换次数，没有把这些开销换算成耗时。RR 适合强调机会均等和交互响应的场景，实现简单，持续就绪的进程能轮流运行。它不区分任务的重要程度，也不能保证实时截止时间。时间片大到超过作业服务时间时，执行顺序会接近 FIFO。

### 3.3　拓展思考

**支持优先级的 RR 提示词**

> 保留 `sched_class` 接口和 RR 时间片规则。每次选择数值最高的就绪优先级，级内按入队先后轮转。较高优先级进程出现时，在下个 tick 请求抢占，保存当前任务剩余时间片。测试同级轮转、高优先级唤醒、低优先级最长等待。再增加等待老化策略，比较开启前后的饥饿风险。

扩展实现中的 `SCHED=prio` 采用严格优先级和同级轮转，保留了低优先级可能饥饿的情形，可作为后续老化实验的对照。

**多核调度提示词**

> 将全局 current、idleproc 和 rq 改为每 CPU 独立状态。为运行队列与进程状态引入自旋锁，规定双队列迁移时按 CPU 编号加锁。唤醒时原子地确定目标 CPU，保证进程不会在两个核上同时运行或入队。支持处理器间重调度中断、负载均衡、亲和性和跨核 TLB 同步。用双核并发唤醒、迁移和退出测试验证唯一归属、计数一致与无死锁。

当前实现只支持单核。本地关中断不能阻止其他核并发访问同一链表或斜堆。

## 4　功能三　Stride Scheduling

### 4.1　从规则到代码

[default_sched_stride.c](kern/schedule/default_sched_stride.c) 用 `stride_sched_class` 连接调度框架。指导书把累计值称作 stride，把一次调度增加的步长称作 pass。为避免混淆，下文以 S 表示累计值，以 d 表示步长。

| 提示词的要求 | 实现及检查依据 |
|---|---|
| 优先级越高，步长越小 | `stride_pick_next` 取堆根，对非零权重 w 使用 `d=max(1, floor(BIG_STRIDE/w))`。权重为零时按 1，极大权重也不会导致步长为零。 |
| 只选择当前最小值 | `stride_init` 清空斜堆。`stride_enqueue` 插入 PCB 内嵌节点。`stride_dequeue` 用 `skew_heap_remove` 移除并清空三个节点指针。 |
| 避免重复计费 | `pick_next` 记录选中前的 S 并执行 S 加 d。框架在同一关中断区间立刻删除此根，合并两棵子堆。下一次回排使用更新后的 S。中间不能再次调用 `pick_next`。 |
| 正确对待新任务和睡眠任务 | 正常回排保留累计值，新建和从睡眠中唤醒时按上次选中前的 `stride_floor` 起步，避免长时间睡眠留下过时的累计值。这种简化会影响频繁睡眠任务的份额。 |
| 跨越 32 位边界仍正确比较 | `proc_stride_comp_f` 对两个无符号值做模减，返回严格的 −1、0、1。[斜堆实现](libs/skew_heap.h) 判断的是 `comp(a,b) == -1`。 |
| 时间片到期后重调度 | `stride_proc_tick` 与 RR 共用扣减规则。边界回放和实机模拟均通过。 |

### 4.2　最大差界和溢出

设当前所有持续就绪的任务处在区间 [m, m+D]，D 是最大步长。初始时各任务累计值相等。一次调度只改变最小值 m，更新后它仍不超过 m+D，也不会低于 m。其余值不变，新的最小值至少为 m，所以新区间长度仍不超过 D。由归纳可得差界。新到达任务按最近一次选择的基准加入，避免从固定的零开始追赶。

在 32 位无符号环上，只有真实差严格小于半圈时，最高位才能唯一确定差值方向。允许最小权重为 1 时，取 `0 < BIG_STRIDE < 2^31` 即可，最大安全整数为 `0x7fffffff`。这里采用 `1U << 24`，对 1 至 5 的实验权重有足够的精度，且长期测试能让多个任务各自跨越回绕点。

例如 A 为 `0xfffffffe`，B 为 `2`，模减 A−B 得到 `0xfffffffc`，最高位置位，因此 A 先执行。若直接比较两个无符号数，会误选刚回绕的 B。

### 4.3　为什么调度次数接近权重比

令进程 i 的权重为 wᵢ，每次得到 CPU 增加 dᵢ，已被选中 nᵢ 次。把累计值展开到不回绕的数轴后，有 Sᵢ = Sᵢ₀ + nᵢdᵢ。累计值的差有固定上界。运行足够久，初始差异和这个上界相对于累计总量都越来越小，因此 nᵢdᵢ ≈ nⱼdⱼ。代入 dᵢ ≈ B/wᵢ，得到 nᵢ/nⱼ ≈ wᵢ/wⱼ。

这个结论先描述调度次数。各进程持续就绪、权重稳定且每次用满相同时长的时间片时，才可近似推出 CPU 时间比例。若进程频繁主动让出，按选择次数计费可能高估它实际用掉的时间。整数步长的截断、极大权重下的最小步长限制也会带来偏差。

## 5　评分与 QEMU 观测

### 5.1　课程评分输出

[原版注入脚本](tools/inject.py) 在临时副本的 `sched_init` 结束处同时测试两种调度类。[评分脚本](tools/grade.sh) 对 RR 和 Stride 各计 10 分，对用户程序运行计 30 分，对初始化输出计 10 分。为验证真实运行的策略也能切换，两种配置各自完整执行一次。两次都是同一份 60 分量表，分数不累加。

**RR 的 make grade 输出**

```text
lab6 injection complete
priority:                (3.9s)
  -check result:                               -RR Scheduler:                             OK
  -Stride Scheduler:                         OK
OK
  -check output:                             OK
Total Score: 60/60
```

**Stride 的 make grade 输出**

```text
lab6 injection complete
priority:                (4.2s)
  -check result:                               -RR Scheduler:                             OK
  -Stride Scheduler:                         OK
OK
  -check output:                             OK
Total Score: 60/60
```

### 5.2　原版 priority.c

[用户程序](user/priority.c) 先把父进程优先级设为 6，再创建五个子进程。每个子进程在第一次获得 CPU 后把权重设为 1 至 5 中的一个，执行同一循环，每累计 4,000 次检查系统时间，超过 2,000 ms 后用退出码返回计数。父进程按 PID 顺序回收。因此表中每一列代表同一权重的子进程，计数是工作量的近似值。

| 调度策略 | 权重 1 | 权重 2 | 权重 3 | 权重 4 | 权重 5 | 程序输出的整数比 |
|---|---:|---:|---:|---:|---:|---|
| [RR](results/rr-qemu.txt) | 988000 | 992000 | 992000 | 956000 | 860000 | 1 1 1 1 1 |
| [Stride](results/stride-qemu.txt) | 372000 | 756000 | 1020000 | 1272000 | 1536000 | 1 2 3 3 4 |
| [简化 CFS](results/cfs-qemu.txt) | 324000 | 676000 | 1020000 | 1328000 | 1604000 | 1 2 3 4 5 |

RR 的五个进程工作量接近。Stride 的五个占比分别约为 7.5%、15.3%、20.6%、25.7%、31.0%，目标是 6.7%、13.3%、20.0%、26.7%、33.3%。偏差最大约 2.3 个百分点。首次派发已经按初始权重计费，随后子进程才设置优先级。短测还包含进程创建、整片调度和结束时的检查间隔。最后以第一个子进程为分母再取整，整数比会放大第一列波动。

QEMU 的末段先出现 `all user-mode processes have quit.` 和 `init check memory pass.`。随后 `init_main` 返回，`kernel_thread_entry` 调用 `do_exit`，触发课程框架的 `initproc exit.` 终止路径，与[指导书运行示例](http://oslab.mobisys.top/lab2026/_book/lab6/lab6_3_5_3_execution_result.html)一致。验收时同时核对前面的回收断言与用户态错误。

### 5.3　固定权重的长期对照

[内核基准](kern/schedule/sched_bench.c) 使用独立的模拟 PCB 和队列，直接调用正式调度类的五个接口。五个任务始终就绪，从第一个 tick 起就使用固定权重。下表来自 [BENCH=1 的原始日志](results/bench-qemu.txt)，统计的是回放节拍，不能当作 QEMU 墙钟运行时间。

| 30,000 tick | 1 | 2 | 3 | 4 | 5 |
|---|---:|---:|---:|---:|---:|
| RR | 6000 | 6000 | 6000 | 6000 | 6000 |
| Stride | 2000 | 4000 | 6000 | 8000 | 10000 |
| 简化 CFS | 2000 | 4001 | 6001 | 8000 | 9998 |

RR 的最大时间片为 5，每个任务获得相同的累计节拍。Stride 中权重 1 的任务被选择 400 次，累计增加 400 × 2²⁴，超过 2³²，出现一次回绕。五个任务各自都会跨越该边界。边界测试还检查了空队列、重复入队、负时间片重置、有效余量保留、耗尽后的重复 tick、零权重和最大无符号权重。

## 6　挑战题与量化比较

### 6.1　Challenge 1　四种额外策略

[extra_sched.c](kern/schedule/extra_sched.c) 中的 FIFO 按就绪先后运行，直到退出、阻塞或主动让出。SJF 在调度点寻找预计剩余时间最短的任务，运行期间不因新任务到达而抢占。SRTF 在每个 tick 结束时比较剩余时间，若队列中有更短者则提出调度请求。Priority RR 先按优先级选择，同级按入队先后轮转，较高优先级可在下个 tick 抢占。

回放给出准确的首次 CPU 服务时间。真实运行没有预知服务时间的接口，SJF 和 SRTF 初次使用一个默认时间片作为估计，睡眠后以旧预测和上次实际节拍数的平均值更新。若长任务超出估计，剩余估计最低为 1，可能长期占用 CPU。因此下面有准确时长提示的表现代表理想条件。

### 6.2　Challenge 2　经典 CFS 的教学实现

依据 [Linux 内核的 CFS 设计说明](https://docs.kernel.org/scheduler/sched-design-CFS.html)实现单核近似。每个实际运行节拍使 64 位 `vruntime` 增加 `floor(2^32 / weight)`。进程按虚拟运行时间从小到大排列，相同值时先入队者优先。新加入者的虚拟时间下限为 `min_vruntime`。当前进程比等待队首多运行至少半个基准虚拟节拍时，设置重调度标志，避免非常小的差距触发切换。

本实现以 tick 计费，有序链表插入 O(n)、取首 O(1)。经典 Linux CFS 使用更高精度的运行时间统计和红黑树，还处理多核负载均衡和任务组。本实验只复现其虚拟时间、最小值选择与抢占粒度机制。

### 6.3　三组工作负载

每组均有五个进程，权重按顺序为 1 至 5。每个 tick 开始时加入到达任务，执行一个 tick 后判断完成或抢占。任务全部为纯 CPU 作业，不含 I/O。W1 与 W2 的总服务时间均为 34，W3 为 60。

| 负载 | 到达时刻 | 服务时长 | 观察目的 |
|---|---|---|---|
| W1 | 0, 0, 0, 0, 0 | 18, 2, 4, 9, 1 | 队首长任务对短任务的影响 |
| W2 | 0, 2, 4, 6, 9 | 18, 2, 4, 9, 1 | 后续短任务到达时能否抢占 |
| W3 | 0, 0, 0, 0, 0 | 12, 12, 12, 12, 12 | 等长任务的响应和轮转开销 |

周转时间等于完成时刻减到达时刻，等待时间等于周转减服务时长，响应时间等于首次运行时刻减到达时刻。原始日志的 wait、turn、resp 是五项总和，以下均值已除以五。最大等待和切换次数保留原值。

| 负载 | 策略 | 平均等待 | 平均周转 | 平均响应 | 最大等待 | 切换次数 |
|---|---|---:|---:|---:|---:|---:|
| W1 | FIFO | 19.0 | 25.8 | 19.0 | 33 | 4 |
| W1 | SJF | 5.4 | 12.2 | 5.4 | 16 | 4 |
| W1 | SRTF | 5.4 | 12.2 | 5.4 | 16 | 4 |
| W1 | Priority RR | 8.2 | 15.0 | 8.2 | 16 | 4 |
| W1 | RR | 12.2 | 19.0 | 7.8 | 17 | 7 |
| W1 | Stride | 8.8 | 15.6 | 5.8 | 16 | 6 |
| W1 | 简化 CFS | 9.2 | 16.0 | 2.6 | 16 | 10 |
| W2 | FIFO | 14.8 | 21.6 | 14.8 | 24 | 4 |
| W2 | SJF | 12.4 | 19.2 | 12.4 | 19 | 4 |
| W2 | SRTF | 4.4 | 11.2 | 1.2 | 16 | 5 |
| W2 | Priority RR | 6.2 | 13.0 | 0.8 | 16 | 7 |
| W2 | RR | 10.0 | 16.8 | 5.6 | 16 | 8 |
| W2 | Stride | 7.2 | 14.0 | 3.6 | 16 | 6 |
| W2 | 简化 CFS | 6.6 | 13.4 | 1.4 | 16 | 10 |
| W3 | FIFO | 24.0 | 36.0 | 24.0 | 48 | 4 |
| W3 | SJF | 24.0 | 36.0 | 24.0 | 48 | 4 |
| W3 | SRTF | 24.0 | 36.0 | 24.0 | 48 | 4 |
| W3 | Priority RR | 24.0 | 36.0 | 24.0 | 48 | 4 |
| W3 | RR | 44.0 | 56.0 | 10.0 | 48 | 14 |
| W3 | Stride | 39.0 | 51.0 | 10.0 | 48 | 13 |
| W3 | 简化 CFS | 35.4 | 47.4 | 2.6 | 48 | 25 |

W1 的 FIFO 平均等待为 19 tick，SJF 为 5.4 tick，降幅约 72%。当所有作业已到达且短作业可识别时，先短后长能减少排队总量。W2 中 SJF 遇到已开始执行的长作业要等它结束，SRTF 将平均响应从 12.4 降到 1.2 tick，多发生一次切换。W3 中 RR 的平均响应为 10，简化 CFS 为 2.6，切换次数从 14 增至 25。降低首响应延迟和减少切换次数是两个不同的优化目标。

FIFO 适合短小、时长接近且能主动交出 CPU 的批任务。SJF 与 SRTF 需要较可信的服务时长预测，持续的短作业流可能让长作业饥饿。严格优先级适合紧急程度明确的任务，也有饥饿风险。RR 适合平等轮转，Stride 适合长期按权重分配，简化 CFS 更关注已消耗的 CPU 时间。

额外的 QEMU 启动中，FIFO、SJF 和 SRTF 在原版 priority 上得到 `1 0 0 0 0`，Priority RR 得到 `1 41 0 0 0`。这个程序的所有进程共享一个结束时刻。非抢占策略下首个任务能运行到接近截止时刻，后续任务可能只来得及做一次 4,000 次循环。SRTF 的初始估计相同，当前进程的剩余估计很快降到 1。严格优先级下，已经调用设权系统调用的子进程可能持续压过尚未获得首次运行机会的其他子进程。整数比中的零表示相对计数取整为零，五个进程都已运行并被回收。

## 7　调试记录与验证证据

### 7.1　发现和修复的问题

| 现象或代码检查结果 | 原因与修复 | 验证 |
|---|---|---|
| 第一次 RR 评分只有 30/60，两种调度器接口均显示 OK | 用户库逐字符执行系统调用，时钟使父进程输出在 `...need to wai` 后发生切换，子进程的 `set priority to 1` 插入其间。将 [用户输出](user/libs/stdio.c) 改为每次最多 128 字节，由 [sys_console_write](kern/syscall/syscall.c) 检查长度和用户地址、复制后输出。超过 128 字节的文本仍可能在块之间交错。 | 原版 priority 程序和评分脚本保持不变，RR 与 Stride 复测均为 60/60。 |
| 移植审查发现按 PID 等待会漏掉先创建的子进程 | `set_links` 将最新子进程放在 `cptr`，从它沿 `yptr` 查找会立刻结束。改为沿 `optr` 遍历较早创建的子进程。 | 能按 PID 3 至 7 回收，forktest 回收 32 个孩子，forktree 输出 31 个节点。 |
| 旧的时钟处理会破坏时间片，且 DEBUG_GRADE 中的旧计时终止逻辑早于用户测试结束 | 移除旧的固定计时退出分支，改为转交调度类，保留正常中断和异常处理。 | 观察到五个退出时间均超过 2,000 ms。 |
| 前序版本直接报告回收成功，且 SLOB 会缓存已归还的小块 | `init_main` 等待所有孩子，检查只剩 idle 和 init，再比较创建前后的空闲物理页字节数加 SLOB 空闲字节数，并对照小块占用量。 | 七种配置均完成退出断言，矩阵与多级 fork 回收通过。 |
| 两版启动页表布局不同，直接移植旧检查会要求不存在的恒等映射 | 按本次 `entry.S` 的第 511 个根级大页检查映射基址、权限和范围，核对非叶项的 U 位清零；销毁页表前检查整张表是否为空。 | 三项物理内存和页表自检通过，并保留别名访问测试。 |

### 7.2　如何复现

验证环境为 Windows 上的 WSL2 Ubuntu、GNU Make 4.4.1、RISC-V GCC 10.2.0、GDB 10.1、QEMU 4.1.1 和 OpenSBI v0.4。原始框架 ZIP 的 SHA-256 为 `c12e4a0fb1b81015706cb48f8a2d46cb01c89f8ef0abd0dcec2df0969580f54d`。编译需要交叉工具链的 bin 目录在 PATH 中，另需 python3、bc、tar 和 timeout。

在解压后的 `labcodes/lab6` 中执行下面任一组命令。验证脚本会建立独立的同级目录，保留构建副本和日志。

```bash
# 完整复测
bash verify.sh

# 分别查看时钟驱动的用户进程调度
make SCHED=rr qemu
make SCHED=stride qemu
make SCHED=cfs qemu

# 独立的内核基准和边界测试
make BENCH=1 qemu

# 分别运行课程评分，使用同级新建的临时目录
make grade SCHED=rr GRADE_TMP="$(mktemp -d "$PWD/../grade.XXXXXXXX")"
make grade SCHED=stride GRADE_TMP="$(mktemp -d "$PWD/../grade.XXXXXXXX")"
```

其他可选策略为 `fifo`、`sjf`、`srtf` 与 `prio`。默认不打开 BENCH。课程评分脚本的临时目录会被清理，使用空的新目录即可。[验证脚本](verify.sh) 自动执行上述验收，并加测以下 11 个程序。原始课程的 `user/testbss.c` 故意在数组边界外写入，编译器会发出数组越界警告。实测在打印 `testbss may pass.` 后出现预期的用户态写缺页，cause 为 0x0f，进程退出并完成回收。

| 检查点 | 用户程序 | 结果 |
|---|---|---|
| 用户入口、主动调度和退出 | hello、yield、exit | 通过 |
| 多进程计算与回收 | matrix、forktest、forktree | 通过 |
| 抢占和退出请求 | spin、waitkill | 通过 |
| 地址空间和参数检查 | pgdir、badarg、testbss | 通过 |

结果文件包括 [RR 评分](results/rr-grade.txt)、[Stride 评分](results/stride-grade.txt)、[基准输出](results/bench-qemu.txt)及[回归摘要](results/regression.txt)。

## 8　与操作系统原理的对应

| 原理 | 本次内核中的具体体现 | 实验范围 |
|---|---|---|
| 调度机制与策略分离 | 框架维护状态和切换路径，函数指针决定具体排队和选择规则 | 统一接口允许编译期换策略，运行中不迁移队列 |
| 就绪、运行、阻塞 | `current` 区分正在执行者，`rq` 标识排队归属 | 就绪和运行在 PCB 中共用 RUNNABLE 枚举值 |
| 抢占与临界区 | 时钟置标志，返回用户态或调度点处理；本地关中断保护队列 | 内核没有任意指令处抢占和跨核互斥 |
| 上下文切换 | trapframe 保存陷入现场，context 保存内核函数续执行所需寄存器 | 调度次数、实际切换次数和 CPU 时间分别统计 |
| 公平性与性能 | RR 比较机会均等，Stride 比较权重份额，CFS 近似比较已获服务量 | 响应、周转、公平和开销在不同负载下表现不同 |

本实验未覆盖的原理包括多核亲和性和 NUMA 负载均衡、实时任务的可调度性判定与截止期限保证、锁竞争时的优先级继承、完整的 I/O 等待队列以及分组 CPU 配额。若继续扩展，最有价值的对照是固定权重并改变主动阻塞频率，比较按派发计费的 Stride 与按实际 tick 计费的简化 CFS。

## 附录　完整实验提示词

本次会话的原始请求为「根据实验指导书的内容将lab6作完」。下文把实际采用的任务拆解、代码约束和验收条件写成可复现的完整提示词。各段可以连同通用要求一起使用。

### 通用要求

```text
请在 oslab 的 2026 年 uCore RV64 Lab 6 框架中工作。先读 lab6_2_1_exercises、lab6_5_labs_requirement 和调度算法章节，核对 Makefile、sched.h、proc.h、trap.c、libs/skew_heap.h 和 tools 的测试。目标是实现内核中可运行的调度器，并在 QEMU 中验证。保留 Lab 6 的四处标记，将其中的 YOUR CODE 填为 2512336。沿用课程工具链和所有评分用例，禁止替换、绕过测试或直接打印测试期望值。只在 D 盘的工作副本中改动和测试。按文件说明改动，给出真实命令、观测结果和限制。
```

### 前置任务　迁移 Lab 2–5

```text
比对当前框架、小组 Lab 5 和已有 Lab 4 代码。Lab 2 按 DTB 和内核直接映射上界初始化物理页，用与当前 default_check 匹配的 First-Fit 分配器。Lab 3 恢复陷入入口及寄存器，区分 U/S 态并正确设置 sscratch。Lab 4 移植 Sv39 页操作、内核栈、进程上下文和 switch_to，非叶页表项只给 V，核对启动根级大页。Lab 5 移植 fork、exec、wait、exit、yield、kill、系统调用和地址空间复制。保留 Lab 6 新增的取时间及设置优先级接口。
逐项核对创建和退出路径。子进程链从 cptr 沿 optr 遍历，阻塞与退出均通过 schedule 交出 CPU。用 init_main 等待全部用户进程并检查进程数、物理页及 SLOB 可用空间。默认运行 priority，保留 TEST 宏指定用户程序的能力。不要把 Lab 5 的全表扫描或每 tick 强制重调度照搬进来。
```

### 功能一　进程初始化与时钟中断

```text
任务 1-1。在 kern/process/proc.c 的 alloc_proc 中保留原有 PCB 初始化和失败返回。依据 proc.h 显式设置 rq 为空，run_link 自环，time_slice 为 0，使用 skew_heap_init 清空 lab6_run_pool，lab6_stride 为 0，lab6_priority 为 1。新字段不能使新进程在资源就绪前入队。
任务 1-2。在 kern/trap/trap.c 的 IRQ_S_TIMER 分支调用 clock_set_next_event，递增 ticks，再在 current 非空时调用 sched_class_proc_tick(current)。保留其它中断处理。保证时钟超过 200 次仍正常运行，不在中断里选择算法或直接切换进程。
任务 1-3。按实际框架补齐 schedule，保存并关闭本地中断，清标志，只将仍可运行的普通进程送回队列，用 pick_next 选择并立即 dequeue，队空选 idle，更新 runs，仅在目标改变时调用 proc_run，恢复原中断状态。说明各个函数指针何时调用，比较 Lab 5 和 Lab 6，画出从中断到返回的流程，包含阻塞、主动让出及空队列分支。
```

### 功能二　Round Robin

```text
在 kern/schedule/default_sched.c 实现 RR_init、RR_enqueue、RR_dequeue、RR_pick_next、RR_proc_tick，注册 default_sched_class，名字为 RR_scheduler。初始化空队列，保留已配置的正时间片，未设置则用 MAX_TIME_SLICE。使用双向链表的哨兵，list_add_before 插到尾部，list_next 和 le2proc 只查看队首，list_del_init 负责摘除并恢复自环。同步维护 rq 和 proc_num，禁止 idle 与重复入队，出队断言归属有效。
时间片无效或耗尽才重置，保留合法余量。每次 tick 至多扣 1，耗尽置 need_resched，防止下溢。验证队列空、单元素、重复入队、两个进程的次序、时间片余量及耗尽。用 RR 实际启动并执行 make grade 和 priority，记录分数、原始计数和误差，讨论时间片、优先级和 SMP。
```

### 功能三　Stride

```text
在 kern/schedule/default_sched_stride.c 完成 proc_stride_comp_f、stride_init、stride_enqueue、stride_dequeue、stride_pick_next、stride_proc_tick，定义名为 stride_scheduler 的 stride_sched_class。在 sched_init 默认选中该类，并保留切回 RR 的编译开关。
使用 libs/skew_heap.h 的最小斜堆，利用 le2proc 从节点取 PCB，比较器严格返回 -1、0、1。用 uint32_t 模减法的高位比较跨回绕的值，保证最大步长小于 2^31。空堆返回 NULL，非空取根，按 BIG_STRIDE / 有效权重计费，权重为零按 1，步长至少 1。框架随后立刻摘除该根并重置节点，避免重复计费或破坏堆序。新建和唤醒时参考当前虚拟时间，正常时间片结束后保留累计值。时间片处理与 RR 一致。
检查 0xfffffffe 与 2 的跨界比较、零权重、大权重、重复插入、节点重用和多次回绕。实际运行原版 priority.c，再用固定权重 1 至 5 的长期测试检查 CPU 分配，解释步长差界、比例证明和短窗口偏差。
```

### 扩展练习与验收

```text
Challenge 1。在同一套 sched_class 接口下实现非抢占 FIFO、SJF、按短剩余时间抢占的 SRTF，以及高优先级优先、同级轮转的 Priority RR。区分测试提供的已知作业时长与真实进程的历史预测。准备同时到达、分批到达、等长任务三组数据，用真实回调重放，计算平均等待、平均周转、平均响应、最大等待和切换次数。再比较 RR 时间片为 1、5、10 的变化。
Challenge 2。实现单核教学版 CFS。用 64 位加权虚拟运行时间、有序链表、单调的 min_vruntime 和抢占粒度近似经典 CFS。说明与 Linux 实现的差异。扩展代码通过编译参数选择，基准测试默认关闭，隔离模拟队列和真实运行队列。
分别在干净副本评分 RR 和 Stride，启动所有策略，补测 matrix、spin、waitkill、forktree 等程序。若串口文本被抢占打断，分析系统调用边界并用有长度限制的批量输出解决。保留原始评分脚本和用户测试，报告中逐项标明运行输出、失败原因和修复证据。
```
