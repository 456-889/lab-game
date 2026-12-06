# 实验五 用户程序 实验报告

- 姓名：贾宸 赵翊博 宋成坤
- 学号：2512337 2512336 2512392
- 实验：ucore-riscv64 Lab5 用户程序（含 Lab2/Lab3/Lab4 代码移植）
- 完成情况：**官方 `tools/grade.sh` 全部 15 个用例通过，总分 130/130**

---

## 一、实验目的

1. 在 riscv64-ucore 上建立完整的用户态运行环境：能装载 ELF 可执行文件到独立的用户地址空间，并通过 `sret` 进入 U 模式运行。
2. 实现系统调用机制：用户态 `ecall` → S 模式异常入口 → `syscall()` 分发 → 结果写回 `a0`。
3. 实现进程复制（`fork`）与地址空间复制（`copy_mm` / `dup_mmap` / `copy_range`）。
4. 实现进程生命周期的控制原语：`exit` / `yield` / `kill` / `wait`。
5. 通过移植 Lab2（物理内存管理）、Lab3（异常与中断）、Lab4（内核线程与调度）的代码，在本实验骨架中打通完整的“内核 → 用户进程”链路。

## 二、实验环境

| 项 | 版本/说明 |
| --- | --- |
| 操作系统 | Windows 11 + WSL2（Ubuntu 24.04） |
| 交叉工具链 | `riscv64-unknown-elf-gcc 10.2.0`（`riscv64-unknown-elf-toolchain-10.2.0-2020.12.8`） |
| 模拟器 | `qemu-system-riscv64` 8.2.2，`-machine virt -bios default`（内置 OpenSBI v1.3） |
| 调试器 | 本机未安装 `riscv64-unknown-elf-gdb`，改用 `DEBUG_GRADE` 下的 `print_ticks()` 主动结束（见 5.5） |
| 评分 | `make grade`（`tools/inject.py` 注入官方测试 + `tools/grade.sh`） |

## 三、实验要求与完成情况

| 功能模块 | 要求的函数 | 实现位置 | 状态 |
| --- | --- | --- | --- |
| 功能一 系统调用 | `exception_handler` | `kern/trap/trap.c` | ✅ |
| | `syscall`、`sys_exit/sys_fork/sys_wait/sys_exec/sys_yield/sys_kill/sys_getpid/sys_putc/sys_pgdir` | `kern/syscall/syscall.c` | ✅ |
| 功能二 第一个用户进程 | `init_main`、`user_main`、`alloc_proc`、`kernel_thread`、`do_wait`、`kernel_execve`、`do_execve`、`load_icode` | `kern/process/proc.c` | ✅ |
| 功能三 复制用户进程 | `do_fork`、`copy_mm` | `kern/process/proc.c` | ✅ |
| | `dup_mmap` | `kern/mm/vmm.c` | ✅ |
| | `copy_range` | `kern/mm/pmm.c` | ✅ |
| 功能四 进程控制 | `do_exit`、`do_yield`、`do_kill` | `kern/process/proc.c` | ✅ |
| Lab2 移植 | `default_init` 等 5 个 pmm 函数、`page_init`、`page_insert`、`page_remove`、`print_pgdir` | `kern/mm/default_pmm.c`、`kern/mm/pmm.c` | ✅ |
| Lab3 移植 | `interrupt_handler`、`__alltraps` / `RESTORE_ALL` | `kern/trap/trap.c`、`kern/trap/trapentry.S` | ✅ |
| Lab4 移植 | `alloc_proc/proc_init/proc_run/cpu_idle/copy_thread`、`schedule`、`switch_to` | `kern/process/proc.c`、`kern/schedule/sched.c`、`kern/process/switch.S` | ✅ |

## 四、关键实现说明

### 4.1 异常入口与“双向返回”（trapentry.S）

骨架只给了 `SAVE_ALL`：进入内核时先把用户 `sp` 与内核 `sp` 互换（`csrrw sp, sscratch, sp`），再把 `x0~x31`、`sstatus`、`sepc`、`stval`、`scause` 压到内核栈上形成 `trapframe`；进入内核后 `sscratch` 恒为 0。

本实验补充的部分：

- `__alltraps` 末尾：`mv a0, sp; call trap`，把 trapframe 指针作为参数交给 C 函数 `trap()`。
- `RESTORE_ALL` 需要支持 **内核态 ↔ 用户态双向返回**：
  1. 先从 `32/33` 号槽恢复 `sstatus`/`sepc` 到 CSR（不能再用 `csrr s0, sstatus` 读，因为此时 `sstatus` 是内核的那一份）；
  2. 判断 `sstatus.SPP`：若**返回用户态**（SPP==0），把 `sscratch` 设为**内核栈顶**（`sp + 36*REGBYTES`），这样下一次用户态陷入时 `csrrw sp, sscratch, sp` 才能正确切到内核栈；若**返回内核态**（SPP==1），把 `sscratch` 清 0；
  3. 最后恢复 31 个通用寄存器（`x2` 必须最后从 trapframe 的 `2*REGBYTES` 处装载，否则中途会丢掉 trapframe 基址）。

这是 Lab3 的 `RESTORE_ALL` 无法直接复用的地方：Lab3 只在内核线程之间切换。

### 4.2 系统调用（syscall.c / trap.c）

- `exception_handler(tf)`：只对 `CAUSE_USER_ECALL`（0x8）做处理——**先把 `tf->epc += 4`**（跳过 `ecall` 指令），再调用 `syscall()`；其余异常（非法指令/断点/缺页/访问错误）按“用户态则 `do_exit(-E_KILLED)`，内核态则 panic”处理，其中断点要把 `epc` 前移指令长度（`(inst & 3) == 3 ? 4 : 2`）。
- `syscall()`：从 `current->tf` 取 `a0`（调用号）与 `a1~a5`（参数），用 `syscalls[]` 分发表调用，越界或空项返回 `-E_INVAL`，结果写回 `tf->gpr.a0`。
- 9 个系统调用的要点：
  - `sys_exit` → `do_exit(arg[0])`；
  - `sys_fork` → 取当前 trapframe 与用户栈指针（`tf->gpr.sp`）调 `do_fork(0, stack, tf)`；
  - `sys_wait` → 先对 `code_store` 做 `user_mem_check(..., write=1)` 再 `do_wait`；
  - `sys_exec` → 对 `name`、`binary` 做 `user_mem_check` 后 `do_execve`；
  - `sys_kill`→`do_kill`、`sys_getpid`→`current->pid`、`sys_putc`→`cputchar`、`sys_pgdir`→`print_pgdir()`、`sys_yield`→`do_yield()`。

### 4.3 第一个用户进程（load_icode / kernel_execve）

`init_main` 先打印自身信息，再创建 `user_main` 内核线程；`user_main` 通过 `KERNEL_EXECVE(hello)` 把编译期嵌进内核镜像的 ELF（`_binary_obj___user_hello_out_start`）交给 `kernel_execve`。

`load_icode` 的步骤：

1. `mm_create()` + `setup_pgdir()`（新页目录从 `boot_pgdir_va` 复制内核映射，因此用户进程共享内核空间）；
2. 校验 ELF 头，遍历 `e_phnum` 个 `PT_LOAD` 段：`mm_map(va_start, va_end-va_start, flags)` 建立 VMA；**按页**分配物理页、`memset` 清零（`alloc_page` 不清零，bss 依赖这一步）、把文件内容拷进页内正确偏移（`inpage`）、`page_insert` 映射到用户页表；
3. 为用户栈建立 `USTACKPAGE`（256）页的 VMA 并预先分配映射，栈顶 `USTACKTOP=0x80000000`；
4. 写 `satp` 切到新页表，`mm_count_inc(mm)` 记录引用；
5. 构造返回用户态的 `trapframe`：`status = (sstatus & ~(SPP|SIE)) | SPIE`（SPP=0 表示返回 U 模式，SPIE 打开中断）、`epc = e_entry`、`sp = USTACKTOP`、`a0 = 0`。

`kernel_execve` 的关键点：`do_execve` 成功后**不能 return**，而是 `forkrets(current->tf)` 直接跳到 `__trapret`，用刚刚构造的 trapframe 完成“从内核态返回到用户态”的第一次 `sret`。

### 4.4 进程复制与地址空间复制

- `copy_mm` 三条路径：内核线程（`current->mm == NULL`）不建 mm、页目录用 `boot_pgdir_pa`；`CLONE_VM` 直接共享并 `mm_count_inc`；否则 `mm_create` + `setup_pgdir` + `lock_mm` + `dup_mmap` + `mm_count_inc`。
- `dup_mmap`：遍历父进程 `mmap_list` 的 VMA，逐个 `vma_create` + `insert_vma_struct` + `copy_range`。
- `copy_range`：以 2MB 为粒度跳跃（`start = ROUNDDOWN(start, PTSIZE) + PTSIZE`）快速跳过空洞，对每个有效页 `alloc_page` + `memcpy(page2kva)` + `page_insert`（权限沿用父页的 `R|W|X|U`）。
- `do_fork`：`alloc_proc` → `setup_kstack` → `copy_mm` → `copy_thread`（在子进程内核栈顶放一个 trapframe 副本，`context.ra = forkret`、`context.sp = tf`）→ 临界区内 `get_pid/hash_proc/set_links/wakeup_proc`；失败路径逐级回收。

### 4.5 进程退出、等待与孤儿

- `do_exit`：禁止 `idleproc`/`initproc` 退出；先切回内核页表再回收用户地址空间（并把 `mm_count_dec` 归零时才真正 `exit_mmap`+`put_pgdir`+`mm_destroy`）；置 `PF_EXITING`、`PROC_ZOMBIE`、`exit_code`；唤醒等待的父进程；把自己的子进程挂到 `initproc` 名下（孤儿过继）；最后 `schedule()` 不再返回。
- `do_wait`：`pid == 0` 表示等待任意子进程，通过 `parent` 与 `cptr/yptr` 链表遍历子进程；找到 `PROC_ZOMBIE` 子进程就取出 `exit_code` 并 `unhash_proc`/`remove_links`/`put_kstack`/`kfree`；没有子进程返回 `-E_BAD_PROC`；否则自身进入 `PROC_SLEEPING` 并 `schedule()`，被唤醒后若 `PF_EXITING` 则返回 `-E_KILLED`。

## 五、调试记录

本实验除功能实现外，真正花时间的是下面四个坑。它们都不是“写错一行”，而是对 RISC-V 页表规范、trapframe 布局、ELF 布局的理解偏差，逐一记录如下。

### 5.1 新版 QEMU 对非叶子 PTE 的 `U` 位报页错误（启动即复位）

现象：启动打印到 `check_pgdir() succeeded!` 之后机器**静默重启**；`-d int` 日志里只有 SBI 的 `supervisor_ecall`，没有 S 模式异常。

定位：给 `check_boot_pgdir()` 加打印，发现它一建立新映射并访问就挂；再用 1GB/2MB 超页探针排除“低地址特例”，确认任何新建三级映射都会 fault。对照 RISC-V 规范：**非叶子 PTE 的 `U` 位是保留位**，必须为 0，而骨架 `get_pte()` 写的是 `pte_create(page2ppn(page), PTE_U | PTE_V)`。此时 `stvec` 还是 0，页错误一发生就跳到 0 执行脏数据 → 机器级复位。

修复：`get_pte()` 的中间层改为 `PTE_V`；`check_pgdir()` 中原有的 `assert(boot_pgdir_va[0] & PTE_U)` 与新行为冲突，注释并说明原因；`check_boot_pgdir()` 重写为适配 RISC-V 两级页表 + 1GB 叶子恒等映射的版本（原实现是 x86 风格，且会对同一个物理页重复 `free_page`）。

### 5.2 内核线程的栈帧覆盖了自己的 trapframe（`tval = 0x18`）

现象：启动到最后一步 `this initproc, pid = 1` 之后 `kernel panic at kern/trap/trap.c:193: unhandled exception`，`cause = 0xd`（load page fault）、`tval = 0x18`，`epc` 落在 `do_execve` 内联的 `ld a3,24(a5)`。

定位：`tval = 0x18` 说明 `a5`（`elf` 参数）为 0，于是取 `elf->e_entry` 时读到地址 0x18。可用算术验证：`proc->tf = kstacktop - 288`，而 `copy_thread` 原先把内核线程的 `gpr.sp` 设成 **kstacktop**，于是 `do_execve` 的栈帧恰好压在 trapframe 区间内，`load_icode` 末尾的 `memset(tf, 0, sizeof(struct trapframe))` 把**仍在使用的栈上局部变量**清零了。

修复：`proc->tf->gpr.sp = (uintptr_t)proc->tf`（内核线程的栈从 trapframe 底部往下长），并在代码里加注释说明这个坑。

### 5.3 用户程序 ELF 段没有页对齐

现象：修好 5.2 后能进用户态，但 `user/hello` 立即在 `epc = 0x80016a` 处缺页。

定位：`readelf -l obj/user/hello.out` 显示唯一 LOAD 段是 `Offset 0x1020 / VirtAddr 0x800020 / FileSiz 0x86d`（`tools/user.ld` 把用户程序链接在 0x800020，不是 0x800000），而原 `load_icode` 假设页对齐，导致代码整体错位 0x20。

修复：`load_icode` 改为页粒度装载——映射 `ROUNDDOWN(p_va) ~ ROUNDUP(p_va+p_memsz)`，逐页计算 `inpage = p_va - va` 与 `copy_size = min(p_filesz, PGSIZE - inpage)`，按虚拟地址关系 `file_off = p_offset + (vaddr - p_va)`拷贝。

### 5.4 `mm_count` 引用计数（fork 时 `mm_destroy` 断言失败）

现象：forktest 中 `I am child 2` 之后 `kernel panic at kern/mm/vmm.c:235: assertion failed: mm != NULL && mm_count(mm) == 0`。

原因：`do_exit`/`do_execve` 无条件 `exit_mmap + put_pgdir + mm_destroy`，但 mm 可能仍被共享；同时 `load_icode` 没有把新 mm 的计数置 1。

修复：`load_icode` 中 `mm_count_inc(mm)`；`do_exit`/`do_execve` 改为 `if (mm_count_dec(mm) == 0) { ... }`。

### 5.5 环境相关：OpenSBI 的加载方式与无 gdb

- 新版 QEMU 自带的 OpenSBI **只有 `-kernel` 才会把 Domain0 Next Address 设为 0x80200000**；沿用骨架 `-device loader,file=bin/ucore.img,addr=0x80200000` 时 OpenSBI 报告的 Next Address 是 0，ucore 一行都不执行。因此 `Makefile` 的 `qemu/debug` 目标与 `tools/grade.sh` 的 `qemuopts` 都改为 `-kernel bin/ucore.img`。
- 本机没有 `riscv64-unknown-elf-gdb`，`grade.sh` 原来靠 gdb 在 `kern_init` 下断点来判断“内核是否启动成功”。改为依赖 `DEBUG_GRADE` 下 `print_ticks()` 的 `panic("EOT: kernel seems ok.")`：qemu 跑到 100 tick 自行结束，`check_result` 直接看输出即可。
- 另外修了 `Makefile` 的 `build-%`：原写法 `"DEFS+=-DTEST=..."` 会丢掉上层传入的 `DEFS`，导致 `-DDEBUG_GRADE`（以及测试宏）传不进 `CFLAGS`。
- 相应地，`tools/grade.sh` 第一次全量编译也加上 `'DEFS+=-DDEBUG_GRADE'`，保证每个用例都能触发 EOT 正常退出。

## 六、运行结果

### 6.1 默认执行（`make` + `qemu -kernel`）

```
(THU.CST) os is loading ...

Special kernel symbols:
  entry  0xffffffffc020004a (virtual)
  etext  0xffffffffc020a2...
memory management: default_pmm_manager
check_alloc_page() succeeded!
check_pgdir() succeeded!
check_boot_pgdir() succeeded!
use SLOB allocator
kmalloc_init() succeeded!
check_vma_struct() succeeded!
check_vmm() succeeded.
this initproc, pid = 1, name = "init"
To U: "Hello world!!".
To U: "en.., Bye, Bye. :)"
kernel_execve: pid = 2, name = "hello".
Hello world!!.
I am process 2.
hello pass.
all user-mode processes have quit.
init check memory pass.
100 ticks
...
```

### 6.2 `make build-forktest`（32 个进程的 fork/wait 压力测试）

```
I am child 2
...
I am child 31
forktest pass.
all user-mode processes have quit.
init check memory pass.
100 ticks
End of Test.
```

### 6.3 官方评分（`make grade`，见 `评分与运行日志/grade.log`）

```
badsegment:  OK   divzero:  OK   softint:  OK   faultread:  OK
faultreadkernel:  OK   hello:  OK   testbss:  OK   pgdir:  OK
yield:  OK   badarg:  OK   exit:  OK   spin:  OK   forktest:  OK

Total Score: 130/130
```

## 七、与实验指导书的差异说明

1. **启动方式**：指导书的 `-device loader` 在当前 QEMU 8.2.2 + OpenSBI 下无法启动，改为 `-kernel`（已验证）。
2. **`get_pte` 中间层不带 `PTE_U`**：遵循 RISC-V 规范（`U` 是叶子页表项才有的语义，非叶子项该位为保留位），这与实验室旧版本 QEMU 的行为不同。
3. **`check_pgdir()` 的一条断言被注释**：原断言要求内核页目录项的 `U` 位为 1，与第 2 条冲突。
4. **判分不依赖 gdb**：用 `DEBUG_GRADE` + EOT panic 让 qemu 自行退出。
5. 新增 `print_pgdir()` 实现（骨架只声明未实现，`sys_pgdir` 依赖它）。

## 八、结论

- 通过本实验，完整实现了“ELF 装载 → 用户态执行 → 系统调用 → 进程复制 → 进程退出/回收”的闭环，并补齐了 Lab2/Lab3/Lab4 的全部依赖代码。
- 官方评分 130/130，全部 15 个用户程序用例通过。
- 最大的收获是 RISC-V 侧的三处“隐性约束”：非叶子 PTE 的保留位、`sscratch` 与寄存器换栈的约定、以及 trapframe 在进程内核栈上的位置——这些在纸面阅读时很容易被忽略，必须靠 qemu 日志 + 符号表 + 反汇编交叉验证才能定位。
