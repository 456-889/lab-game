#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>
#include <stdio.h>

//lab6 function3 2512336
#include "sched_common.h"

// All live passes lie within one step, strictly less than half the uint32_t ring.
#define BIG_STRIDE (1U << 24)

static int proc_stride_comp_f(void *a, void *b)
{
    struct proc_struct *p = le2proc(a, lab6_run_pool);
    struct proc_struct *q = le2proc(b, lab6_run_pool);
    uint32_t delta = p->lab6_stride - q->lab6_stride;
    if (delta == 0)
        return 0;
    // skew_heap_merge checks for exactly -1, not just a negative number.
    return (delta & (1U << 31)) ? -1 : 1;
}

static void stride_init(struct run_queue *rq)
{
    init_queue(rq);
}

static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc == idleproc || proc->rq != NULL)
        return;
    // New and waking tasks join at the current virtual time. A task
    // requeued by schedule() keeps the service already charged to it.
    if (proc->waking)
        proc->lab6_stride = rq->stride_floor;
    attach_proc(rq, proc);
    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool, &proc->lab6_run_pool,
                                         proc_stride_comp_f);
}

static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(rq->lab6_run_pool != NULL);
    detach_proc(rq, proc);
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool, &proc->lab6_run_pool,
                                         proc_stride_comp_f);
    skew_heap_init(&proc->lab6_run_pool);
}

static struct proc_struct *stride_pick_next(struct run_queue *rq)
{
    if (rq->lab6_run_pool == NULL)
        return NULL;
    struct proc_struct *p = le2proc(rq->lab6_run_pool, lab6_run_pool);
    rq->stride_floor = p->lab6_stride;
    uint32_t weight = p->lab6_priority ? p->lab6_priority : 1;
    uint32_t step = BIG_STRIDE / weight;
    // schedule() removes this root immediately, before the next heap operation.
    p->lab6_stride += step ? step : 1;
    return p;
}

static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    consume_tick(proc);
}

struct sched_class stride_sched_class = {
    .name = "stride_scheduler",
    .init = stride_init,
    .enqueue = stride_enqueue,
    .dequeue = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
