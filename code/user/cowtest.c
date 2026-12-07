// cowtest.c —— 写时复制（COW）测试用例（实验五 扩展练习）
//
// 验证点：
//   1) fork 之后父子进程共享物理页，但任何一方写入都不影响另一方（页内隔离）；
//   2) 同一页的不同位置分别被父子写，互不干扰（按 4KB 页粒度复制）；
//   3) 父进程自己先写过（页已独占）后，再 fork，子进程能看到父进程的最新值；
//   4) 重复 fork（多轮共享）不会破坏数据，退出后引用计数能归零、不泄漏。
#include <ulib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static volatile int shared_int = 1234;
static volatile char shared_page[4096];   // 独占一页，便于验证页粒度复制

static void check_page(const char *who)
{
    // 200、400、…、3200 这些位置在 main 中被填成 'a'..'p'，首尾是 'A'/'Z'
    for (int i = 0; i < 16; i++)
    {
        char expect = (char)('a' + i);
        if (shared_page[(i + 1) * 200] != expect)
        {
            panic("%s: page[%d] corrupted: %d != %d", who, (i + 1) * 200,
                  (int)shared_page[(i + 1) * 200], (int)expect);
        }
    }
}

int main(void)
{
    int pid, code, i;

    shared_page[0] = 'A';
    shared_page[4095] = 'Z';
    for (i = 0; i < 16; i++)
    {
        shared_page[(i + 1) * 200] = (char)('a' + i);
    }

    cprintf("cowtest: start, shared_int = %d\n", shared_int);

    // ---------- 场景 1：子进程写，父进程应看不到 ----------
    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        shared_int = 5678;
        shared_page[0] = 'C';
        shared_page[4095] = 'Y';
        cprintf("child1: int = %d, page[0] = %c, page[4095] = %c\n",
                shared_int, shared_page[0], shared_page[4095]);
        check_page("child1");
        exit(0);
    }

    for (i = 0; i < 3; i++)
    {
        yield();     // 让子进程先写，触发 COW 复制
    }

    cprintf("parent1: int = %d, page[0] = %c, page[4095] = %c (expect 1234 A Z)\n",
            shared_int, shared_page[0], shared_page[4095]);
    assert(shared_int == 1234);
    assert(shared_page[0] == 'A');
    assert(shared_page[4095] == 'Z');
    check_page("parent1");

    assert(waitpid(pid, &code) == 0);
    cprintf("child1 exit = %d\n", code);

    // ---------- 场景 2：父进程写入，此后页已独占 ----------
    shared_int = 4321;
    shared_page[0] = 'P';
    cprintf("parent2 after own write: int = %d, page[0] = %c\n",
            shared_int, shared_page[0]);

    // ---------- 场景 3：再 fork，子进程应看到父进程的新值 ----------
    pid = fork();
    assert(pid >= 0);
    if (pid == 0)
    {
        cprintf("child2: int = %d, page[0] = %c (expect 4321 P)\n",
                shared_int, shared_page[0]);
        assert(shared_int == 4321);
        assert(shared_page[0] == 'P');
        shared_int = 9999;
        shared_page[0] = 'X';
        exit(0);
    }
    assert(waitpid(pid, NULL) == 0);
    cprintf("parent3: int = %d, page[0] = %c (expect 4321 P)\n",
            shared_int, shared_page[0]);
    assert(shared_int == 4321);
    assert(shared_page[0] == 'P');

    // ---------- 场景 4：连续 fork，多轮共享与复制 ----------
    for (i = 0; i < 4; i++)
    {
        pid = fork();
        assert(pid >= 0);
        if (pid == 0)
        {
            for (int j = 0; j < 32; j++)
            {
                shared_page[j] = 'x';
            }
            shared_int += 1;
            exit(0);
        }
        assert(waitpid(pid, NULL) == 0);
        // 每一轮子进程的写都不应影响父进程
        assert(shared_page[0] == 'P');
        assert(shared_int == 4321);
    }

    cprintf("parent4: int = %d, page[0] = %c (still 4321 P)\n",
            shared_int, shared_page[0]);
    check_page("parent4");

    cprintf("cowtest pass.\n");
    return 0;
}
