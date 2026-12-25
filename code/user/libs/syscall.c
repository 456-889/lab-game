#include <defs.h>
#include <unistd.h>
#include <syscall.h>

// All the user wrappers in this lab take at most two arguments.
// Keep pointers at XLEN width and never fetch nonexistent varargs.
static inline int syscall(uintptr_t num, uintptr_t first, uintptr_t second)
{
    register uintptr_t a0 asm("a0") = num;
    register uintptr_t a1 asm("a1") = first;
    register uintptr_t a2 asm("a2") = second;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2) : "memory");
    return (int)a0;
}

int sys_console_write(const char *data, size_t size)
{
    return syscall(SYS_console_write, (uintptr_t)data, size);
}

int
sys_exit(int64_t error_code) {
    return syscall(SYS_exit, error_code, 0);
}

int
sys_fork(void) {
    return syscall(SYS_fork, 0, 0);
}

int
sys_wait(int64_t pid, int *store) {
    return syscall(SYS_wait, pid, (uintptr_t)store);
}

int
sys_yield(void) {
    return syscall(SYS_yield, 0, 0);
}

int
sys_kill(int64_t pid) {
    return syscall(SYS_kill, pid, 0);
}

int
sys_getpid(void) {
    return syscall(SYS_getpid, 0, 0);
}

int
sys_putc(int64_t c) {
    return syscall(SYS_putc, c, 0);
}

int
sys_pgdir(void) {
    return syscall(SYS_pgdir, 0, 0);
}

int
sys_gettime(void) {
    return syscall(SYS_gettime, 0, 0);
}

void
sys_lab6_set_priority(uint64_t priority)
{
    syscall(SYS_lab6_set_priority, priority, 0);
}
