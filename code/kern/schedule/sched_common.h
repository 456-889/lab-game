#ifndef __KERN_SCHEDULE_COMMON_H__
#define __KERN_SCHEDULE_COMMON_H__

#include <proc.h>
#include <sched.h>
#include <assert.h>

static inline void init_queue(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->lab6_run_pool = NULL;
    rq->stride_floor = 0;
    rq->min_vruntime = 0;
    rq->proc_num = 0;
    if (rq->max_time_slice <= 0)
        rq->max_time_slice = MAX_TIME_SLICE;
}

static inline void attach_proc(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL);
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
        proc->time_slice = rq->max_time_slice;
    proc->rq = rq;
    rq->proc_num++;
}

static inline void detach_proc(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0);
    proc->rq = NULL;
    rq->proc_num--;
}

static inline void consume_tick(struct proc_struct *proc)
{
    if (proc->time_slice > 0)
        proc->time_slice--;
    if (proc->time_slice <= 0)
        proc->need_resched = 1;
}
#endif
