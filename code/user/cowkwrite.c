// cowkwrite.c —— COW 的“内核写入”路径测试（实验五 扩展练习）
//
// 背景：内核在 S 模式下借助 SUM 位可以直接读写用户内存（例如 sys_wait
// 把子进程退出码写进用户的 code_store）。如果这次写入命中的是一个
// 被 fork 共享、因而只读的 COW 页，内核自己也会触发 store page fault。
// 这个用例把页面保持在“仍与存活子进程共享”的状态，再让内核往里写。
#include <ulib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int code_slot[1024]; // 独占一页（4KB），fork 前没有被写过

int main(void)
{
    int pid_busy, pid_quick, code = -1;

    cprintf("cowkwrite: start\n");

    // 子进程 1：一直活着，让 code_slot 所在页保持共享状态
    pid_busy = fork();
    assert(pid_busy >= 0);
    if (pid_busy == 0)
    {
        while (1)
        {
            yield();
        }
    }

    // 子进程 2：马上以 7 退出，产生一个可回收的僵尸进程
    pid_quick = fork();
    assert(pid_quick >= 0);
    if (pid_quick == 0)
    {
        exit(7);
    }

    // 父进程自己先不碰 code_slot，此时它仍是只读 COW 页（与 pid_busy 共享）。
    // 下面这个 waitpid 会让内核把退出码写进 code_slot，从而触发内核态 COW 页错误。
    assert(waitpid(pid_quick, &code_slot[0]) == 0);
    cprintf("cowkwrite: kernel wrote code_slot[0] = %d (expect 7)\n", code_slot[0]);
    assert(code_slot[0] == 7);

    // 父进程自己再写，此时页已独占
    code_slot[1] = 42;
    assert(code_slot[1] == 42);

    // 收掉一直活着的子进程
    assert(kill(pid_busy) == 0);
    assert(waitpid(pid_busy, NULL) == 0);

    cprintf("cowkwrite pass.\n");
    return 0;
}
