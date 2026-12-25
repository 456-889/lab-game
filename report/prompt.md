# Lab 6 进程调度实验提示词

赵翊博　2512336

本次会话的原始请求为「根据实验指导书的内容将lab6作完」。下文把实际采用的任务拆解、代码约束和验收条件写成可复现的完整提示词。各段可以连同通用要求一起使用。

## 通用要求

```text
请在 oslab 的 2026 年 uCore RV64 Lab 6 框架中工作。先读 lab6_2_1_exercises、lab6_5_labs_requirement 和调度算法章节，核对 Makefile、sched.h、proc.h、trap.c、libs/skew_heap.h 和 tools 的测试。目标是实现内核中可运行的调度器，并在 QEMU 中验证。保留 Lab 6 的四处标记，将其中的 YOUR CODE 填为 2512336。沿用课程工具链和所有评分用例，禁止替换、绕过测试或直接打印测试期望值。只在 D 盘的工作副本中改动和测试。按文件说明改动，给出真实命令、观测结果和限制。
```

## 前置任务　迁移 Lab 2–5

```text
比对当前框架、小组 Lab 5 和已有 Lab 4 代码。Lab 2 按 DTB 和内核直接映射上界初始化物理页，用与当前 default_check 匹配的 First-Fit 分配器。Lab 3 恢复陷入入口及寄存器，区分 U/S 态并正确设置 sscratch。Lab 4 移植 Sv39 页操作、内核栈、进程上下文和 switch_to，非叶页表项只给 V，核对启动根级大页。Lab 5 移植 fork、exec、wait、exit、yield、kill、系统调用和地址空间复制。保留 Lab 6 新增的取时间及设置优先级接口。
逐项核对创建和退出路径。子进程链从 cptr 沿 optr 遍历，阻塞与退出均通过 schedule 交出 CPU。用 init_main 等待全部用户进程并检查进程数、物理页及 SLOB 可用空间。默认运行 priority，保留 TEST 宏指定用户程序的能力。不要把 Lab 5 的全表扫描或每 tick 强制重调度照搬进来。
```

## 功能一　进程初始化与时钟中断

```text
任务 1-1。在 kern/process/proc.c 的 alloc_proc 中保留原有 PCB 初始化和失败返回。依据 proc.h 显式设置 rq 为空，run_link 自环，time_slice 为 0，使用 skew_heap_init 清空 lab6_run_pool，lab6_stride 为 0，lab6_priority 为 1。新字段不能使新进程在资源就绪前入队。
任务 1-2。在 kern/trap/trap.c 的 IRQ_S_TIMER 分支调用 clock_set_next_event，递增 ticks，再在 current 非空时调用 sched_class_proc_tick(current)。保留其它中断处理。保证时钟超过 200 次仍正常运行，不在中断里选择算法或直接切换进程。
任务 1-3。按实际框架补齐 schedule，保存并关闭本地中断，清标志，只将仍可运行的普通进程送回队列，用 pick_next 选择并立即 dequeue，队空选 idle，更新 runs，仅在目标改变时调用 proc_run，恢复原中断状态。说明各个函数指针何时调用，比较 Lab 5 和 Lab 6，画出从中断到返回的流程，包含阻塞、主动让出及空队列分支。
```

## 功能二　Round Robin

```text
在 kern/schedule/default_sched.c 实现 RR_init、RR_enqueue、RR_dequeue、RR_pick_next、RR_proc_tick，注册 default_sched_class，名字为 RR_scheduler。初始化空队列，保留已配置的正时间片，未设置则用 MAX_TIME_SLICE。使用双向链表的哨兵，list_add_before 插到尾部，list_next 和 le2proc 只查看队首，list_del_init 负责摘除并恢复自环。同步维护 rq 和 proc_num，禁止 idle 与重复入队，出队断言归属有效。
时间片无效或耗尽才重置，保留合法余量。每次 tick 至多扣 1，耗尽置 need_resched，防止下溢。验证队列空、单元素、重复入队、两个进程的次序、时间片余量及耗尽。用 RR 实际启动并执行 make grade 和 priority，记录分数、原始计数和误差，讨论时间片、优先级和 SMP。
```

## 功能三　Stride

```text
在 kern/schedule/default_sched_stride.c 完成 proc_stride_comp_f、stride_init、stride_enqueue、stride_dequeue、stride_pick_next、stride_proc_tick，定义名为 stride_scheduler 的 stride_sched_class。在 sched_init 默认选中该类，并保留切回 RR 的编译开关。
使用 libs/skew_heap.h 的最小斜堆，利用 le2proc 从节点取 PCB，比较器严格返回 -1、0、1。用 uint32_t 模减法的高位比较跨回绕的值，保证最大步长小于 2^31。空堆返回 NULL，非空取根，按 BIG_STRIDE / 有效权重计费，权重为零按 1，步长至少 1。框架随后立刻摘除该根并重置节点，避免重复计费或破坏堆序。新建和唤醒时参考当前虚拟时间，正常时间片结束后保留累计值。时间片处理与 RR 一致。
检查 0xfffffffe 与 2 的跨界比较、零权重、大权重、重复插入、节点重用和多次回绕。实际运行原版 priority.c，再用固定权重 1 至 5 的长期测试检查 CPU 分配，解释步长差界、比例证明和短窗口偏差。
```

## 扩展练习与验收

```text
Challenge 1。在同一套 sched_class 接口下实现非抢占 FIFO、SJF、按短剩余时间抢占的 SRTF，以及高优先级优先、同级轮转的 Priority RR。区分测试提供的已知作业时长与真实进程的历史预测。准备同时到达、分批到达、等长任务三组数据，用真实回调重放，计算平均等待、平均周转、平均响应、最大等待和切换次数。再比较 RR 时间片为 1、5、10 的变化。
Challenge 2。实现单核教学版 CFS。用 64 位加权虚拟运行时间、有序链表、单调的 min_vruntime 和抢占粒度近似经典 CFS。说明与 Linux 实现的差异。扩展代码通过编译参数选择，基准测试默认关闭，隔离模拟队列和真实运行队列。
分别在干净副本评分 RR 和 Stride，启动所有策略，补测 matrix、spin、waitkill、forktree 等程序。若串口文本被抢占打断，分析系统调用边界并用有长度限制的批量输出解决。保留原始评分脚本和用户测试，报告中逐项标明运行输出、失败原因和修复证据。
```
