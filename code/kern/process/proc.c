#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab6 function1-1 2512336 update alloc_proc
// alloc_proc - alloc a proc_struct and init all fields of proc_struct
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        memset(proc, 0, sizeof(struct proc_struct));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&(proc->list_link));
        list_init(&(proc->hash_link));
        proc->rq = NULL;
        list_init(&proc->run_link);
        proc->time_slice = 0;
        skew_heap_init(&proc->lab6_run_pool);
        proc->lab6_stride = 0;
        proc->lab6_priority = 1;
    }
    return proc;
}

//lab5 function2 小组迁移 update alloc_proc
// lab5 中进程拥有独立的用户地址空间（mm）以及父子/兄弟进程关系链，
// 上面 alloc_proc 中的 memset 已把 mm、cptr、yptr、optr、exit_code、
// wait_state、flags 等新字段一并清零；pgdir 先指向内核页表，
// 之后 copy_mm / load_icode 再换成该进程自己的页表。

// proc_run - make process "proc" running on cpu
// NOTE: before call proc_run, caller must ensure that "proc" is
//       in the PROC_RUNNABLE state and the physical page table base
//       (proc->pgdir) has been set up.
void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        struct proc_struct *prev = current;
        local_intr_save(intr_flag);
        current = proc;
        // 切换页表：satp = MODE(Sv39) | (页表物理地址 >> 12)
        write_csr(satp, ((uintptr_t)SATP_MODE_SV39 << 60) |
                            ((uintptr_t)proc->pgdir >> RISCV_PGSHIFT));
        flush_tlb();
        switch_to(&(prev->context), &(proc->context));
        local_intr_restore(intr_flag);
    }
}

// cpu_idle - at the kern level, this function will be used to switch to idleproc
void cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return strncpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}

// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}

//lab5 function2 小组迁移 update kernel_thread
// kernel_thread - create a kernel thread whose execution starts at fn(arg)
//   执行流：do_fork -> 子进程首次被调度 -> forkrets(子进程 tf) -> __trapret
//           -> sret 到 entry.S 中的 kernel_thread_entry -> jalr s0(fn)
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.epc = (uintptr_t)kernel_thread_entry;
    // 内核线程运行在内核态：SSTATUS_SPP 置位，且返回时打开中断（SPIE）
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 小组迁移 update copy_mm
// copy_mm - set up the memory management field of the new process
//   1) 内核线程（current->mm == NULL）没有用户地址空间；
//   2) CLONE_VM 表示线程，直接共享当前进程的 mm；
//   3) 否则新建 mm 与页目录，并复制当前进程的全部 vma 与页面。
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    if (current->mm == NULL)
    {
        proc->mm = NULL;
        proc->pgdir = boot_pgdir_pa;
        return 0;
    }
    if (clone_flags & CLONE_VM)
    {
        mm_count_inc(current->mm);
        proc->mm = current->mm;
        proc->pgdir = current->pgdir;
        return 0;
    }

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    lock_mm(current->mm);
    int ret = dup_mmap(mm, current->mm);
    unlock_mm(current->mm);
    if (ret != 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return ret;
    }

    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}

// copy_thread - copy the trapframe of current process into child's kernel stack
static void
copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    // 在内核栈顶往下放一个 trapframe，作为子进程第一次被调度时的现场
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;

    proc->tf->gpr.a0 = 0; // 子进程的 fork 返回值为 0
    /*
     * 内核线程（stack == 0）第一次被调度时，sret 之后 sp 取的就是这里的 gpr.sp，
     * 因此必须让它停在 trapframe 的底部，而不能是内核栈顶：否则 kernel_thread_entry
     * / user_main / do_execve 的栈帧会落在 trapframe 内部，load_icode 最后的
     * memset(tf, 0, sizeof(struct trapframe)) 会把这些仍在使用的栈上局部变量清成 0，
     * 表现为 tf->epc = elf->e_entry 时用 a5 = 0 去取 elf 头（load page fault, tval = 0x18）。
     */
    proc->tf->gpr.sp = (stack == 0) ? (uintptr_t)proc->tf : stack;

    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}

//lab5 function2 小组迁移
// user_main - kernel thread used to create the first user process
//   （定义放在文件后面，因为要用到 KERNEL_EXECVE 宏）
static int user_main(void *arg);

// init_main - the second kernel thread used to create the first user process
static int
init_main(void *arg)
{
    cprintf("this initproc, pid = %d, name = \"%s\"\n", current->pid, get_proc_name(current));
    cprintf("To U: \"%s\".\n", (const char *)arg);
    cprintf("To U: \"en.., Bye, Bye. :)\"\n");

    size_t free_before = nr_free_pages() * PGSIZE + slob_free_bytes();
    size_t allocated_before = kallocated();
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0)
    {
        panic("create user_main failed.\n");
    }
    struct proc_struct *p = find_proc(pid);
    if (p != NULL)
    {
        set_proc_name(p, "user_main");
    }
    // Reap the initial user process as well as any adopted children.
    int result;
    while ((result = do_wait(0, NULL)) == 0)
        schedule();
    assert(result == -E_BAD_PROC && nr_process == 2 && current->cptr == NULL);
    assert(list_next(&proc_list) == &initproc->list_link &&
           list_prev(&proc_list) == &initproc->list_link);
    cprintf("all user-mode processes have quit.\n");
    // SLOB caches whole pages, so count both free frames and unused SLOB bytes.
    assert(nr_free_pages() * PGSIZE + slob_free_bytes() == free_before);
    assert(kallocated() == allocated_before);
    cprintf("init check memory pass.\n");
    return 0;
}

//lab5 function3 小组迁移
// do_fork - create a new process/thread
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc;
    bool intr_flag;

    if (nr_process >= MAX_PROCESS)
    {
        goto fork_out;
    }

    ret = -E_NO_MEM;
    if ((proc = alloc_proc()) == NULL)
    {
        goto fork_out;
    }
    proc->parent = current;

    if (setup_kstack(proc) != 0)
    {
        goto bad_fork_cleanup_proc;
    }
    if (copy_mm(clone_flags, proc) != 0)
    {
        goto bad_fork_cleanup_kstack;
    }
    copy_thread(proc, stack, tf);

    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);
        set_links(proc); // 链入进程表，并维护父子/兄弟关系
        wakeup_proc(proc);
    }
    local_intr_restore(intr_flag);

    ret = proc->pid;

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}

//lab5 function4 小组迁移
// do_exit - called by sys_exit
int do_exit(int error_code)
{
    if (current == idleproc)
    {
        panic("idleproc exit.\n");
    }
    if (current == initproc)
    {
        panic("initproc exit.\n");
    }

    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        // 先切回内核页表，再回收用户地址空间，否则当前指令的页表会消失
        write_csr(satp, ((uintptr_t)SATP_MODE_SV39 << 60) |
                            ((uintptr_t)boot_pgdir_pa >> RISCV_PGSHIFT));
        flush_tlb();
        current->mm = NULL;
        current->pgdir = boot_pgdir_pa;
        // mm 可能还被别的进程共享（CLONE_VM / 父子进程），最后一个引用者才回收
        if (mm_count_dec(mm) == 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
    }

    current->flags |= PF_EXITING;
    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;

    bool intr_flag;
    local_intr_save(intr_flag);
    {
        struct proc_struct *proc = current->parent;
        if (proc->wait_state == WT_CHILD)
        {
            wakeup_proc(proc);
        }
        // 把自己剩下的孩子过继给 initproc
        while (current->cptr != NULL)
        {
            struct proc_struct *orphan = current->cptr;
            current->cptr = orphan->optr;
            orphan->yptr = NULL;
            if ((orphan->optr = initproc->cptr) != NULL)
            {
                initproc->cptr->yptr = orphan;
            }
            orphan->parent = initproc;
            initproc->cptr = orphan;
            if (orphan->state == PROC_ZOMBIE && initproc->wait_state == WT_CHILD)
            {
                wakeup_proc(initproc);
            }
        }
    }
    local_intr_restore(intr_flag);

    schedule();

    panic("do_exit will not return!! %d.\n", current->pid);
    return 0;
}

// do_yield - give up the cpu, let the scheduler pick another process
int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

// do_kill - mark the process as exiting; it will be terminated on its next trap
int do_kill(int pid)
{
    struct proc_struct *proc;
    if (pid <= 0 || (proc = find_proc(pid)) == NULL)
    {
        return -E_INVAL;
    }
    if (proc == idleproc || proc == current)
    {
        return -E_INVAL;
    }
    proc->flags |= PF_EXITING;
    if (proc->state == PROC_SLEEPING)
    {
        wakeup_proc(proc);
    }
    return 0;
}

#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)

//lab5 function2 小组迁移
// user_main - 作为内核线程被执行，立即 execve 成第一个用户进程
static int kernel_execve(const char *name, unsigned char *binary, size_t size);

static int
user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    KERNEL_EXECVE(priority);
#endif
    panic("user_main execve failed.\n");
}

// kernel_execve - 装载用户程序并直接返回到用户态
//   NOTE: 不能以普通函数返回的方式回到 user_main，必须通过 trapframe
//   交给 __trapret 完成 sret，否则 stvec/sscratch 与页表状态都是错的。
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret == 0)
    {
        forkrets(current->tf); // 不会返回
    }
    return ret;
}

// perm_of_elf - p_flags -> 页表权限位
static uint32_t
perm_of_elf(uint32_t flags)
{
    uint32_t perm = PTE_U;
    if (flags & ELF_PF_R)
    {
        perm |= PTE_R;
    }
    if (flags & ELF_PF_W)
    {
        perm |= PTE_W;
    }
    if (flags & ELF_PF_X)
    {
        perm |= PTE_X;
    }
    return perm;
}

// vma_flags_of_elf - p_flags -> vma 权限位
static uint32_t
vma_flags_of_elf(uint32_t flags)
{
    uint32_t vm_flags = 0;
    if (flags & ELF_PF_R)
    {
        vm_flags |= VM_READ;
    }
    if (flags & ELF_PF_W)
    {
        vm_flags |= VM_WRITE;
    }
    if (flags & ELF_PF_X)
    {
        vm_flags |= VM_EXEC;
    }
    return vm_flags;
}

// load_icode - load an ELF executable image into the current process
static int
load_icode(unsigned char *binary, size_t size)
{
    struct mm_struct *old_mm = current->mm;
    int ret = -E_NO_MEM;
    struct mm_struct *mm;

    // 1. 建立新的 mm 与一级页表（先继承内核映射）
    if ((mm = mm_create()) == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    // 2. 校验 ELF 头
    struct elfhdr *elf = (struct elfhdr *)binary;
    if (size < sizeof(*elf) || elf->e_magic != ELF_MAGIC ||
        elf->e_phentsize != sizeof(struct proghdr) || elf->e_phoff > size ||
        elf->e_phnum > (size - elf->e_phoff) / sizeof(struct proghdr))
    {
        ret = -E_INVAL_ELF;
        goto bad_elf_cleanup_pgdir;
    }
    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);

    // 3. 按 program header 逐个装载 segment
    for (int i = 0; i < elf->e_phnum; i++, ph++)
    {
        if (ph->p_type != ELF_PT_LOAD)
        {
            continue;
        }
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
            ph->p_filesz > size - ph->p_offset || ph->p_va > USERTOP ||
            ph->p_memsz > USERTOP - ph->p_va)
        {
            ret = -E_INVAL_ELF;
            goto bad_cleanup_mmap;
        }
        if (ph->p_memsz == 0)
        {
            continue;
        }
        uint32_t vm_flags = vma_flags_of_elf(ph->p_flags);

        /*
         * tools/user.ld 把用户程序链接在 0x800020，p_va 与 p_offset 都不是页对齐的
         * （0x1020 / 0x800020），所以映射必须以页为粒度，并且把文件内容放到页内
         * 相应偏移处，否则程序会被整体错位 0x20 字节，执行到一半就缺页。
         */
        uintptr_t va_start = ROUNDDOWN(ph->p_va, PGSIZE);
        uintptr_t va_end = ROUNDUP(ph->p_va + ph->p_memsz, PGSIZE);
        ret = mm_map(mm, va_start, va_end - va_start, vm_flags, NULL);
        if (ret != 0)
        {
            goto bad_cleanup_mmap;
        }

        for (uintptr_t va = va_start; va < va_end; va += PGSIZE)
        {
            struct Page *page = alloc_page();
            if (page == NULL)
            {
                ret = -E_NO_MEM;
                goto bad_cleanup_mmap;
            }
            // alloc_page 返回的页面内容不确定，bss 段要求清零
            memset(page2kva(page), 0, PGSIZE);
            if (va < ph->p_va + ph->p_filesz)
            {
                // 页内起点：第一页要跳过 p_va 之前的那段空隙
                uintptr_t inpage = (ph->p_va > va) ? (ph->p_va - va) : 0;
                uintptr_t v0 = va + inpage; // 本页要拷贝的第一个虚拟地址
                size_t copy_size = ph->p_va + ph->p_filesz - v0;
                if (copy_size > PGSIZE - inpage)
                {
                    copy_size = PGSIZE - inpage;
                }
                // 虚拟地址 v 对应的文件偏移是 p_offset + (v - p_va)
                memcpy(page2kva(page) + inpage,
                       binary + ph->p_offset + (v0 - ph->p_va), copy_size);
            }
            if (page_insert(mm->pgdir, page, va, perm_of_elf(ph->p_flags)) != 0)
            {
                free_page(page);
                ret = -E_NO_MEM;
                goto bad_cleanup_mmap;
            }
        }
    }

    // 4. 建立用户栈 vma，并预先分配好物理页面
    ret = mm_map(mm, USTACKTOP - USTACKPAGE * PGSIZE, USTACKPAGE * PGSIZE,
                 VM_READ | VM_WRITE | VM_STACK, NULL);
    if (ret != 0)
    {
        goto bad_cleanup_mmap;
    }
    for (size_t i = 0; i < USTACKPAGE; i++)
    {
        struct Page *page = alloc_page();
        if (page == NULL)
        {
            ret = -E_NO_MEM;
            goto bad_cleanup_mmap;
        }
        memset(page2kva(page), 0, PGSIZE);
        if (page_insert(mm->pgdir, page, USTACKTOP - (USTACKPAGE - i) * PGSIZE,
                        PTE_U | PTE_R | PTE_W) != 0)
        {
            free_page(page);
            ret = -E_NO_MEM;
            goto bad_cleanup_mmap;
        }
    }

    uintptr_t entry = elf->e_entry;
    // 5. 一切就绪，正式切换到这个进程的地址空间
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    // 这个 mm 现在被当前进程使用：引用计数从 0 变 1（fork 时 copy_mm 会再加）
    mm_count_inc(mm);
    write_csr(satp, ((uintptr_t)SATP_MODE_SV39 << 60) |
                        ((uintptr_t)current->pgdir >> RISCV_PGSHIFT));
    flush_tlb();

    if (old_mm != NULL && mm_count_dec(old_mm) == 0)
    {
        exit_mmap(old_mm);
        put_pgdir(old_mm);
        mm_destroy(old_mm);
    }

    // 6. 设置返回用户态的 trapframe，入口地址须在旧映射释放之前保存。
    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(struct trapframe));
    tf->status = (read_csr(sstatus) & ~(SSTATUS_SPP | SSTATUS_SIE)) | SSTATUS_SPIE;
    tf->epc = entry;
    tf->gpr.sp = USTACKTOP;
    tf->gpr.a0 = 0;
    return 0;

bad_cleanup_mmap:
    exit_mmap(mm);
bad_elf_cleanup_pgdir:
    put_pgdir(mm);
    mm_destroy(mm);
    return ret;
}

// do_execve - 用新的 ELF 镜像替换当前进程的地址空间
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *mm = current->mm;

    // name 来自用户空间时必须先做合法性检查
    if (mm != NULL && user_mem_check(mm, (uintptr_t)name, len, 0) == 0)
    {
        return -E_INVAL;
    }
    if (len > PROC_NAME_LEN)
    {
        len = PROC_NAME_LEN;
    }
    char local_name[PROC_NAME_LEN + 1];
    memset(local_name, 0, sizeof(local_name));
    memcpy(local_name, name, len);

    // Keep the old mapping alive until the new ELF is fully loaded.
    int ret = load_icode(binary, size);
    if (ret == 0)
    {
        set_proc_name(current, local_name);
    }
    return ret;
}

// do_wait - 等待（并回收）一个子进程
//   pid == 0 表示等待任意一个子进程，pid > 0 表示等待指定 pid 的子进程
int do_wait(int pid, int *code_store)
{
    struct proc_struct *proc;
    bool intr_flag;
    local_intr_save(intr_flag);

    while (1)
    {
        bool has_child = 0;
        for (proc = current->cptr; proc != NULL; proc = proc->optr)
        {
            if (pid != 0 && proc->pid != pid)
            {
                continue;
            }
            has_child = 1;
            if (proc->state != PROC_ZOMBIE)
            {
                continue;
            }
            // 找到并回收僵尸子进程
            if (code_store != NULL)
            {
                *code_store = proc->exit_code;
            }
            unhash_proc(proc);
            remove_links(proc);
            put_kstack(proc);
            kfree(proc);
            local_intr_restore(intr_flag);
            return 0;
        }

        if (!has_child)
        {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }

        // 有子进程但还没退出，睡眠等待被唤醒
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();

        if (current->flags & PF_EXITING)
        {
            local_intr_restore(intr_flag);
            return -E_KILLED;
        }
    }
}

// proc_init - set up the first kernel thread idleproc "idle" by proc_init()
void proc_init(void)
{
    list_init(&proc_list);
    for (int i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    if ((idleproc = alloc_proc()) == NULL)
    {
        panic("cannot alloc idleproc.\n");
    }
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;

    // 创建第二个内核线程 initproc，它的第一个动作是创建第一个用户进程
    int pid = kernel_thread(init_main, "Hello world!!", 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }
    initproc = find_proc(pid);
    if (initproc == NULL)
    {
        panic("cannot find initproc.\n");
    }
    set_proc_name(initproc, "init");
}

// For lab6, set the process's priority (bigger value will get more CPU time)
void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    if (priority == 0)
        current->lab6_priority = 1;
    else
        current->lab6_priority = priority;
}
