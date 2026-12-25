#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>
#include <clock.h>

#include <vmm.h>
#include <error.h>

//lab5 系统调用
// sys_exit - 退出当前进程
static int
sys_exit(uint64_t arg[])
{
    return do_exit((int)arg[0]);
}

// sys_fork - 复制当前进程（父进程得到子进程 pid，子进程得到 0）
static int
sys_fork(uint64_t arg[])
{
    struct trapframe *tf = current->tf;
    // 子进程的用户栈与父进程当前栈位置一致
    uintptr_t stack = tf->gpr.sp;
    return do_fork(0, stack, tf);
}

// sys_wait - 等待子进程退出；code_store 是用户态指针，必须做合法性检查
static int
sys_wait(uint64_t arg[])
{
    int pid = (int)arg[0];
    int *code_store = (int *)arg[1];
    if (code_store != NULL &&
        !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(int), 1))
    {
        return -E_INVAL;
    }
    return do_wait(pid, code_store);
}

// sys_exec - 用新的 ELF 镜像替换当前进程的地址空间
static int
sys_exec(uint64_t arg[])
{
    const char *name = (const char *)arg[0];
    size_t len = (size_t)arg[1];
    unsigned char *binary = (unsigned char *)arg[2];
    size_t size = (size_t)arg[3];

    if (current->mm != NULL)
    {
        if (!user_mem_check(current->mm, (uintptr_t)name, len, 0))
        {
            return -E_INVAL;
        }
        if (!user_mem_check(current->mm, (uintptr_t)binary, size, 0))
        {
            return -E_INVAL;
        }
    }
    return do_execve(name, len, binary, size);
}

// sys_yield - 主动让出 CPU
static int
sys_yield(uint64_t arg[])
{
    return do_yield();
}

// sys_kill - 结束指定进程
static int
sys_kill(uint64_t arg[])
{
    return do_kill((int)arg[0]);
}

// sys_getpid - 返回当前进程 pid
static int
sys_getpid(uint64_t arg[])
{
    return current->pid;
}

// sys_putc - 输出一个字符（用户态 printf 最终走到这里）
static int
sys_putc(uint64_t arg[])
{
    cputchar((int)arg[0]);
    return 0;
}

// sys_pgdir - 打印当前进程的页目录内容
static int
sys_pgdir(uint64_t arg[])
{
    print_pgdir();
    return 0;
}




// Keep short messages intact across timer preemption. Bound the time in S mode.
static int sys_console_write(uint64_t arg[])
{
    char buf[CONSOLE_CHUNK];
    size_t len = arg[1];
    if (len == 0)
        return 0;
    if (len > sizeof(buf) || current->mm == NULL ||
        !copy_from_user(current->mm, buf, (const void *)arg[0], len, 0))
        return -E_INVAL;
    for (size_t i = 0; i < len; ++i)
        cputchar(buf[i]);
    return (int)len;
}

static int sys_gettime(uint64_t arg[]){
    return (int)ticks*10;
}
static int sys_lab6_set_priority(uint64_t arg[]){
    uint64_t priority = (uint64_t)arg[0];
    lab6_set_priority(priority);
    return 0;
}
static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_console_write]     sys_console_write,
    [SYS_pgdir]             sys_pgdir,
    [SYS_gettime]           sys_gettime,
    [SYS_lab6_set_priority]  sys_lab6_set_priority,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

// syscall - 系统调用的统一入口
//   a0 = 调用号，a1 ~ a5 = 参数；返回值写回 a0
void syscall(void)
{
    struct trapframe *tf = current->tf;
    uint64_t num = tf->gpr.a0;

    if (num >= NUM_SYSCALLS || syscalls[num] == NULL)
    {
        // 不存在的系统调用号不能当合法请求处理
        tf->gpr.a0 = (uint64_t)(int)(-E_INVAL);
        return;
    }

    uint64_t arg[5] = {tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5};
    tf->gpr.a0 = (uint64_t)syscalls[num](arg);
}
