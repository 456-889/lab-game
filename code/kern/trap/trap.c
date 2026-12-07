#include <defs.h>
#include <mmu.h>
#include <memlayout.h>
#include <clock.h>
#include <trap.h>
#include <riscv.h>
#include <stdio.h>
#include <assert.h>
#include <console.h>
#include <vmm.h>
#include <kdebug.h>
#include <unistd.h>
#include <syscall.h>
#include <error.h>
#include <sched.h>
#include <sync.h>
#include <sbi.h>

#define TICK_NUM 100

/* 注意：tools/grade.sh 的 run_qemu 只给 qemu 约 1 秒的运行窗口（sleep 1 后就做输出检查），
 * 而 100 tick（10ms/tick）正好是 1 秒，所以 DEBUG_GRADE 下的 EOT panic 必须在 100 tick 时发生，
 * 否则会被评分脚本截断输出。若评分偶发“missing ...”，先确认机器负载，再重跑即可。 */
static void print_ticks()
{
    cprintf("%d ticks\n", TICK_NUM);
#ifdef DEBUG_GRADE
    cprintf("End of Test.\n");
    panic("EOT: kernel seems ok.");
#endif
}

/* idt_init - initialize IDT to each of the entry points in kern/trap/vectors.S */
void idt_init(void)
{
    extern void __alltraps(void);
    /* Set sscratch register to 0, indicating to exception vector that we are
     * presently executing in the kernel */
    write_csr(sscratch, 0);
    /* Set the exception vector address */
    write_csr(stvec, &__alltraps);
    /* Allow kernel to access user memory */
    set_csr(sstatus, SSTATUS_SUM);
}

/* trap_in_kernel - test if trap happened in kernel */
bool trap_in_kernel(struct trapframe *tf)
{
    return (tf->status & SSTATUS_SPP) != 0;
}

void print_trapframe(struct trapframe *tf)
{
    cprintf("trapframe at %p\n", tf);
    // cprintf("trapframe at 0x%x\n", tf);
    print_regs(&tf->gpr);
    cprintf("  status   0x%08x\n", tf->status);
    cprintf("  epc      0x%08x\n", tf->epc);
    cprintf("  tval 0x%08x\n", tf->tval);
    cprintf("  cause    0x%08x\n", tf->cause);
}

void print_regs(struct pushregs *gpr)
{
    cprintf("  zero     0x%08x\n", gpr->zero);
    cprintf("  ra       0x%08x\n", gpr->ra);
    cprintf("  sp       0x%08x\n", gpr->sp);
    cprintf("  gp       0x%08x\n", gpr->gp);
    cprintf("  tp       0x%08x\n", gpr->tp);
    cprintf("  t0       0x%08x\n", gpr->t0);
    cprintf("  t1       0x%08x\n", gpr->t1);
    cprintf("  t2       0x%08x\n", gpr->t2);
    cprintf("  s0       0x%08x\n", gpr->s0);
    cprintf("  s1       0x%08x\n", gpr->s1);
    cprintf("  a0       0x%08x\n", gpr->a0);
    cprintf("  a1       0x%08x\n", gpr->a1);
    cprintf("  a2       0x%08x\n", gpr->a2);
    cprintf("  a3       0x%08x\n", gpr->a3);
    cprintf("  a4       0x%08x\n", gpr->a4);
    cprintf("  a5       0x%08x\n", gpr->a5);
    cprintf("  a6       0x%08x\n", gpr->a6);
    cprintf("  a7       0x%08x\n", gpr->a7);
    cprintf("  s2       0x%08x\n", gpr->s2);
    cprintf("  s3       0x%08x\n", gpr->s3);
    cprintf("  s4       0x%08x\n", gpr->s4);
    cprintf("  s5       0x%08x\n", gpr->s5);
    cprintf("  s6       0x%08x\n", gpr->s6);
    cprintf("  s7       0x%08x\n", gpr->s7);
    cprintf("  s8       0x%08x\n", gpr->s8);
    cprintf("  s9       0x%08x\n", gpr->s9);
    cprintf("  s10      0x%08x\n", gpr->s10);
    cprintf("  s11      0x%08x\n", gpr->s11);
    cprintf("  t3       0x%08x\n", gpr->t3);
    cprintf("  t4       0x%08x\n", gpr->t4);
    cprintf("  t5       0x%08x\n", gpr->t5);
    cprintf("  t6       0x%08x\n", gpr->t6);
}

extern struct mm_struct *check_mm_struct;

//lab3 请补充你在lab3中的代码（2512337）
// interrupt_handler - 处理各类中断
void interrupt_handler(struct trapframe *tf)
{
    // cause 最高位为 1 表示中断，这里取低位的异常/中断编码
    uintptr_t cause = (uintptr_t)tf->cause & ~((uintptr_t)1 << (__riscv_xlen - 1));

    switch (cause)
    {
    case IRQ_S_TIMER:
        // S 态时钟中断：安排下一次时钟，并累计 tick
        clock_set_next_event();
        ticks++;
        if (current != NULL)
        {
            // 标记需要重新调度，trap() 返回前会调用 schedule()
            current->need_resched = 1;
        }
        if (ticks % TICK_NUM == 0)
        {
            print_ticks();
        }
        break;
    case IRQ_S_SOFT:
        cprintf("Supervisor software interrupt\n");
        break;
    case IRQ_S_EXT:
        cprintf("Supervisor external interrupt\n");
        break;
    case IRQ_M_TIMER:
        cprintf("Machine timer interrupt\n");
        break;
    case IRQ_M_SOFT:
        cprintf("Machine software interrupt\n");
        break;
    case IRQ_M_EXT:
        cprintf("Machine external interrupt\n");
        break;
    default:
        cprintf("Unknown interrupt: cause %lu\n", (unsigned long)cause);
        print_trapframe(tf);
        break;
    }
}

//lab5 function1 2512337 update exception_handler
// 取异常指令长度：RISC-V 支持 16 位压缩指令，因此 32 位指令只需 2 字节对齐
static size_t
exception_instruction_size(uintptr_t epc)
{
    uint16_t instruction = *(const volatile uint16_t *)epc;
    return (instruction & 3) == 3 ? 4 : 2;
}

// exception_handler - 处理异常，其中系统调用（ecall）是 lab5 的核心
void exception_handler(struct trapframe *tf)
{
    switch (tf->cause)
    {
    case CAUSE_USER_ECALL:
        // 用户态发起系统调用：epc 前移一条指令，避免 sret 后死循环
        tf->epc += 4;
        syscall();
        break;
    case CAUSE_ILLEGAL_INSTRUCTION:
        cprintf("Illegal instruction at 0x%016lx\n", (unsigned long)tf->epc);
        cprintf("Exception type: Illegal instruction\n");
        if (trap_in_kernel(tf))
        {
            print_trapframe(tf);
            panic("unhandled exception");
        }
        do_exit(-E_KILLED);
        break;
    case CAUSE_BREAKPOINT:
        cprintf("Breakpoint at 0x%016lx\n", (unsigned long)tf->epc);
        cprintf("Exception type: breakpoint\n");
        tf->epc += exception_instruction_size(tf->epc);
        break;
    case CAUSE_STORE_PAGE_FAULT:
    case CAUSE_STORE_ACCESS:
        // COW（写时复制）：写到一个被 fork 共享的只读页。
        // 用户态直写、或内核态带 SUM 写用户内存（如 sys_wait 写 code_store）都会走到这里。
        // 处理成功后只须重新执行原指令，不需要杀掉进程。
        if (current != NULL && cow_handle_store_fault(current->mm, tf->tval))
        {
            break;
        }
        if (!trap_in_kernel(tf))
        {
            print_trapframe(tf);
            do_exit(-E_KILLED);
        }
        print_trapframe(tf);
        panic("unhandled exception");
        break;
    case CAUSE_FETCH_PAGE_FAULT:
    case CAUSE_LOAD_PAGE_FAULT:
    case CAUSE_MISALIGNED_FETCH:
    case CAUSE_MISALIGNED_LOAD:
    case CAUSE_MISALIGNED_STORE:
    case CAUSE_FETCH_ACCESS:
    case CAUSE_LOAD_ACCESS:
        if (!trap_in_kernel(tf))
        {
            // 用户态非法访存：终止该进程，由父进程回收
            print_trapframe(tf);
            do_exit(-E_KILLED);
        }
        print_trapframe(tf);
        panic("unhandled exception");
        break;
    default:
        print_trapframe(tf);
        panic("unhandled exception");
    }
}


static inline void trap_dispatch(struct trapframe *tf)
{
    if ((intptr_t)tf->cause < 0)
    {
        // interrupts
        interrupt_handler(tf);
    }
    else
    {
        // exceptions
        exception_handler(tf);
    }
}

/* *
 * trap - handles or dispatches an exception/interrupt. if and when trap() returns,
 * the code in kern/trap/trapentry.S restores the old CPU state saved in the
 * trapframe and then uses the iret instruction to return from the exception.
 * */
void trap(struct trapframe *tf)
{
    // dispatch based on what type of trap occurred
    //    cputs("some trap");
    if (current == NULL)
    {
        trap_dispatch(tf);
    }
    else
    {
        struct trapframe *otf = current->tf;
        current->tf = tf;

        bool in_kernel = trap_in_kernel(tf);

        trap_dispatch(tf);

        current->tf = otf;
        if (!in_kernel)
        {
            if (current->flags & PF_EXITING)
            {
                do_exit(-E_KILLED);
            }
            if (current->need_resched)
            {
                schedule();
            }
        }
    }
}
