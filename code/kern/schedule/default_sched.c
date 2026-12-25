#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

//lab6 function2 2512336
#include "sched_common.h"

static void RR_init(struct run_queue *rq)
{
    init_queue(rq);
}

static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc == idleproc || proc->rq != NULL)
        return;
    assert(list_empty(&proc->run_link));
    attach_proc(rq, proc);
    list_add_before(&rq->run_list, &proc->run_link);
}

static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(!list_empty(&proc->run_link));
    detach_proc(rq, proc);
    list_del_init(&proc->run_link);
}

static struct proc_struct *RR_pick_next(struct run_queue *rq)
{
    if (list_empty(&rq->run_list))
        return NULL;
    return le2proc(list_next(&rq->run_list), run_link);
}

static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    consume_tick(proc);
}

struct sched_class default_sched_class = {
    .name = "RR_scheduler",
    .init = RR_init,
    .enqueue = RR_enqueue,
    .dequeue = RR_dequeue,
    .pick_next = RR_pick_next,
    .proc_tick = RR_proc_tick,
};
