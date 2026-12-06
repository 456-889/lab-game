# 提示词记录（prompt.md）

本文件记录本实验完成过程中使用的关键提示词（prompt），以及每个练习的 spec 是如何写的。
实验报告第三节引用了本文件。

> 约定：以下 prompt 均以“给 AI 的原始指令”形式给出；spec 部分是我从
> 《OS 实验指导书》对应章节提炼出的、可直接用来约束 AI 输出的要点。

---

## 0. 总体流程类提示词

**P0-1（任务启动）**

> http://oslab.mobisys.top/lab2026/_book 完成实验5打包放在桌面。

**P0-2（先摸清骨架，不急着写代码）**

> 先读 lab5_2_1 的练习说明和 lab5 骨架，列出所有需要填写的函数（文件、函数签名、
> 行号、注释原文），不要修改任何代码。特别标出 lab2/lab3/lab4 需要移植的位置。

**P0-3（环境先行）**

> 用 WSL + riscv64-unknown-elf 工具链在本机完成 `make` 与 `qemu-system-riscv64`
> 的启动验证，先保证“空骨架能跑起来”，再逐个功能实现。

**P0-4（移植顺序）**

> 按 lab2 → lab3 → lab4 → lab5 的顺序补齐依赖，每完成一层就 `make` 一次并启动观察，
> 不要最后一起来调试。

---

## 1. 功能一：系统调用（kern/syscall/syscall.c、kern/trap/trap.c）

### spec 写法

- `syscall()`：无参数、无返回值；从 `current->tf` 取 `a0` 作系统调用号、`a1~a5` 作参数；
  用 `syscalls[]` 分发表；编号越界或表项为空时返回 `-E_INVAL`；结果写回 `tf->gpr.a0`。
- 9 个 `sys_*`：统一签名 `static int sys_xxx(uint64_t arg[])`。
  - `sys_exit` → `do_exit(arg[0])`；
  - `sys_fork` → 取 `current->tf` 与 `tf->gpr.sp` 作子进程用户栈，`do_fork(0, stack, tf)`；
  - `sys_wait` → `code_store` 非空时先 `user_mem_check(mm, ptr, sizeof(int), 1)`，再 `do_wait`；
  - `sys_exec` → 对 `name`/`binary` 做 `user_mem_check` 后 `do_execve`；
  - `sys_yield/sys_kill/sys_getpid/sys_putc/sys_pgdir` 分别转 `do_yield/do_kill/current->pid/cputchar/print_pgdir`。
- `exception_handler(tf)`：只在 `CAUSE_USER_ECALL` 时 `tf->epc += 4` 再调 `syscall()`；
  用户态异常（非法指令/断点/缺页/访问错误）→ `do_exit(-E_KILLED)`，内核态异常 → panic。

### 提示词

**P1-1**

> 读 kern/syscall/syscall.c，`syscalls[]` 与 `NUM_SYSCALLS` 已给出，请实现 `syscall()`：
> 从 `current->tf` 取 a0 为调用号、a1~a5 为参数，转发给 `syscalls[num]`，
> 越界或空项返回 -E_INVAL，返回值写回 `tf->gpr.a0`。注意 arg 数组是 arg[0..4] 对应 a1..a5。

**P1-2**

> 实现 9 个 sys_* 函数。要求：`sys_wait` 的 code_store、`sys_exec` 的 name/binary
> 都要做 `user_mem_check`（写权限用 1）；`sys_fork` 必须把用户栈指针与当前 trapframe 传给 do_fork。

**P1-3**

> 修改 `exception_handler`：RISC-V 的用户态 ecall 是 `CAUSE_USER_ECALL`，
> 必须在 syscall 之前把 epc 前移 4 字节，否则返回用户态会再次执行 ecall。
> 其余异常：用户态直接 `do_exit(-E_KILLED)`，内核态 print + panic。

---

## 2. 功能二：第一个用户进程（kern/process/proc.c）

### spec 写法

- `alloc_proc`：`kmalloc` + 全字段清零，`state = PROC_UNINIT`、`pid = -1`、
  `pgdir = boot_pgdir_pa`、两个链表 `list_init`。
- `kernel_thread(fn, arg, clone_flags)`：在栈上构造 trapframe，
  `gpr.s0 = fn`、`gpr.s1 = arg`、`epc = kernel_thread_entry`、
  `status = (sstatus | SPP | SPIE) & ~SIE`，然后 `do_fork(clone_flags | CLONE_VM, 0, &tf)`。
- `user_main`：`KERNEL_EXECVE(hello)`（有 `-DTEST` 时用 `KERNEL_EXECVE2`）。
- `init_main`：打印 → `kernel_thread(user_main)` → `do_wait` → 打印 `all user-mode processes have quit.`
  与 `init check memory pass.` → 循环 `do_wait(0,NULL)`。
- `load_icode`：建 mm + setup_pgdir → 解析 ELF 的 `PT_LOAD` 段并 `mm_map` + 逐页分配/清零/拷贝/映射
  → 用户栈 VMA + 预分配 256 页 → 写 satp → 构造返回用户态的 trapframe。
- `do_execve`：`user_mem_check(name)` → 拷出名字 → 回收旧 mm（切回内核页表、`mm_count_dec`）
  → `load_icode` → `set_proc_name`。
- `kernel_execve`：`do_execve` 成功后 `forkrets(current->tf)`，**不能 return**。
- `do_wait`：`pid == 0` 表示任意子进程；遍历 `cptr/yptr` 找 `PROC_ZOMBIE` 子进程并回收；
  无子进程返回 `-E_BAD_PROC`；否则睡眠等待，被唤醒后若 `PF_EXITING` 返回 `-E_KILLED`。

### 提示词

**P2-1**

> 按指导书功能二实现 `alloc_proc`/`kernel_thread`/`user_main`/`init_main`。
> 注意 `kernel_thread` 的 trapframe 要在内核栈上构造，`epc` 指向 `kernel_thread_entry`，
> 状态位设 SPP|SPIE 并清 SIE。

**P2-2**

> 实现 `load_icode`：先说明 ELF 各个 field 的含义与 PT_LOAD 段的处理顺序，
> 再写代码。要求页面必须手动 memset 清零（alloc_page 不清零），
> 用户栈映射 256 页。最后写 satp、构造 trapframe（status 清 SPP 置 SPIE、epc=e_entry、sp=USTACKTOP）。

**P2-3（关键约束提示）**

> `kernel_execve` 不能普通 return：内核线程的 C 栈帧最终要回到 `forkrets`，
> 必须通过 `__trapret` 完成 sret 到用户态。请按这个约束改。

---

## 3. 功能三：复制用户进程（do_fork / copy_mm / dup_mmap / copy_range）

### spec 写法

- `do_fork(clone_flags, stack, tf)`：`alloc_proc` → `copy_mm` → `copy_thread` → 临界区内
  `get_pid`/`hash_proc`/`set_links`/`wakeup_proc`；任一步失败逐级回收并返回错误码。
- `copy_mm`：内核线程（`current->mm == NULL`）不建 mm；`CLONE_VM` 共享并 `mm_count_inc`；
  否则 `mm_create` + `setup_pgdir` + `lock_mm` + `dup_mmap` + `mm_count_inc`。
- `dup_mmap(to, from)`：遍历 from 的 vma 链表，`vma_create` + `insert_vma_struct` + `copy_range`。
- `copy_range(to, from, start, end, share)`：逐页 `get_pte(from)`，`alloc_page` +
  `memcpy(page2kva)` + `page_insert(to, ..., perm)`；`share=1` 时共享页面（本实验未走该路径）。

### 提示词

**P3-1**

> 实现 `copy_range`：对 [start,end) 逐页处理，父页表里没有映射的页跳过；
> 判断 “页是否有效” 不能只看 pte 是否非 0，要检查 PTE_V 并用 pte2page 取物理页。
> 权限沿用父页的 R/W/X/U 位。

**P3-2**

> 实现 `dup_mmap` 与 `copy_mm`，注意 vma 链表要按**逆序**插入才能保持地址有序
> （`insert_vma_struct` 自带排序检查）。mm 的引用计数在真正共享时 +1。

**P3-3**

> 实现 `do_fork`：指定三步创建顺序与临界区要求；失败路径说明每一级要回收什么
> （kstack、页目录、mm、proc）。

---

## 4. 功能四：进程控制（do_exit / do_yield / do_kill）

### spec 写法

- `do_exit(error_code)`：禁止 idleproc/initproc 退出；回收用户地址空间（见下）；
  置 `PF_EXITING`、`PROC_ZOMBIE`、`exit_code`；唤醒等待的父进程；子进程过继给 initproc；
  `schedule()` 后不再返回。
- `do_yield()`：置 `need_resched = 1`，返回 0。
- `do_kill(pid)`：非法 pid / idleproc / 自己 → `-E_INVAL`；否则置 `PF_EXITING`，
  若目标在睡眠则唤醒；返回 0。
- **地址空间回收规则**：`mm_count_dec(mm) == 0` 时才 `exit_mmap + put_pgdir + mm_destroy`，
  否则只解绑；切回内核页表必须在回收之前。

### 提示词

**P4-1**

> 实现 `do_exit`：把当前进程的内核态资源、用户态资源分别列清楚再写代码。
> 回收 mm 时必须先切回 `boot_pgdir_pa`（否则当前指令所在页表被释放），
> 且要考虑 mm 被共享的情况。

**P4-2**

> 实现 `do_yield` 与 `do_kill`，并说明 `PF_EXITING` 在 `trap()` 返回路径上
> 什么时候被真正转换成 `do_exit`。

---

## 5. 调试类提示词（本实验耗时最多的部分）

**D-1（启动静默复位）**

> ucore 打印到 `check_pgdir() succeeded!` 之后机器静默重启，-d int 日志里只有
> supervisor_ecall，没有 S 模式异常。请推测可能的复位路径并给出验证方案。

**D-2（页错误 tval=0x18）**

> 启动到 `this initproc, pid = 1` 后 panic：cause 0xd、epc 落在 do_execve 内联的
> `ld a3,24(a5)`、tval=0x18。请从寄存器与栈布局推断 a5 为什么是 0。

**D-3（用户态缺页）**

> hello 用户程序在 epc=0x80016a 处缺页，readelf 显示 LOAD 段 VirtAddr=0x800020，
> 与页边界不对齐。请说明 load_icode 应该如何按页粒度装载。

**D-4（fork 断言失败）**

> forktest 在子进程退出时 `kern/mm/vmm.c:235 assertion failed: mm_count(mm) == 0`。
> 请说明 ucore 中 mm_count 的语义，以及 load_icode/do_exit/do_execve 三处应该如何配合。

---

## 6. 提示词写作经验（可复用）

1. **先 spec 后代码**：把“函数契约 + 约束 + 失败路径”写成条目再让 AI 写实现，
   比“帮我实现 load_icode”有效得多。
2. **一次只改一个功能层**：按 lab2→lab3→lab4→lab5 分层，每层都保证能启动，
   否则错误会互相掩盖。
3. **要求 AI 先给定位方案**：遇到 panic 时先问“可能原因 + 如何验证”，
   拿到证据（寄存器、反汇编、-d int 日志）再改代码，避免盲改。
4. **把环境差异写进 prompt**：例如“QEMU 8.2.2 + 自带 OpenSBI，只有 -kernel 才会
   从 0x80200000 启动”“本机没有 riscv64-unknown-elf-gdb”，能省掉大量试错。
5. **禁止 AI 猜 API**：要求只用骨架中已存在的函数与宏（`page_insert`、`mm_map`、
   `KSTACKSIZE` 等），拿不准就让它先 `grep` 骨架。
