// Lab 6 challenges, 2512336. All policies use the regular sched_class API.
#include <default_sched.h>
#include "sched_common.h"

static void tail_enqueue(struct run_queue *rq, struct proc_struct *p)
{
    if (p == idleproc || p->rq != NULL)
        return;
    assert(list_empty(&p->run_link));
    attach_proc(rq, p);
    list_add_before(&rq->run_list, &p->run_link);
}

static void unlink_proc(struct run_queue *rq, struct proc_struct *p)
{
    assert(!list_empty(&p->run_link));
    detach_proc(rq, p);
    list_del_init(&p->run_link);
}

static struct proc_struct *front(struct run_queue *rq)
{
    return list_empty(&rq->run_list) ? NULL : le2proc(list_next(&rq->run_list), run_link);
}

static void nonpreemptive_tick(struct run_queue *rq, struct proc_struct *p)
{
    // FIFO and SJF relinquish the CPU on yield, blocking or exit.
    p->burst_ticks++;
}

struct sched_class fifo_sched_class = {
    .name = "FIFO", .init = init_queue, .enqueue = tail_enqueue,
    .dequeue = unlink_proc, .pick_next = front, .proc_tick = nonpreemptive_tick,
};

// A benchmark may supply the known first burst. Otherwise use a one-quantum
// prior and, after each sleep, blend the previous estimate and actual duration.
static void burst_enqueue(struct run_queue *rq, struct proc_struct *p)
{
    if (p == idleproc || p->rq != NULL)
        return;
    if (p->burst_estimate == 0)
        p->burst_estimate = rq->max_time_slice;
    if (p->waking && p->burst_ticks)
    {
        p->burst_estimate = ((uint64_t)p->burst_estimate + p->burst_ticks + 1) / 2;
        p->burst_ticks = 0;
    }
    tail_enqueue(rq, p);
}

static uint32_t remaining(struct proc_struct *p)
{
    return p->burst_estimate > p->burst_ticks ? p->burst_estimate - p->burst_ticks : 1;
}

static struct proc_struct *shortest(struct run_queue *rq)
{
    struct proc_struct *best = NULL;
    list_entry_t *head = &rq->run_list;
    for (list_entry_t *e = list_next(head); e != head; e = list_next(e))
    {
        struct proc_struct *p = le2proc(e, run_link);
        if (!best || remaining(p) < remaining(best))
            best = p;
    }
    return best;
}

static void srtf_tick(struct run_queue *rq, struct proc_struct *p)
{
    p->burst_ticks++;
    struct proc_struct *best = shortest(rq);
    if (best && remaining(best) < remaining(p))
        p->need_resched = 1;
}

struct sched_class sjf_sched_class = {
    .name = "SJF", .init = init_queue, .enqueue = burst_enqueue,
    .dequeue = unlink_proc, .pick_next = shortest, .proc_tick = nonpreemptive_tick,
};

struct sched_class srtf_sched_class = {
    .name = "SRTF", .init = init_queue, .enqueue = burst_enqueue,
    .dequeue = unlink_proc, .pick_next = shortest, .proc_tick = srtf_tick,
};

static struct proc_struct *highest_priority(struct run_queue *rq)
{
    struct proc_struct *best = NULL;
    list_entry_t *head = &rq->run_list;
    for (list_entry_t *e = list_next(head); e != head; e = list_next(e))
    {
        struct proc_struct *p = le2proc(e, run_link);
        if (!best || p->lab6_priority > best->lab6_priority)
            best = p;
    }
    return best;
}

static void prio_tick(struct run_queue *rq, struct proc_struct *p)
{
    consume_tick(p);
    struct proc_struct *best = highest_priority(rq);
    if (best && best->lab6_priority > p->lab6_priority)
        p->need_resched = 1;
}

struct sched_class prio_rr_sched_class = {
    .name = "Priority_RR", .init = init_queue, .enqueue = tail_enqueue,
    .dequeue = unlink_proc, .pick_next = highest_priority, .proc_tick = prio_tick,
};

// Single-CPU, tick-granularity approximation of classic CFS. Keep a sorted
// list instead of an RB-tree so the earliest virtual time is always at front.
#define VR_UNIT (1ULL << 32)
static void fair_enqueue(struct run_queue *rq, struct proc_struct *p)
{
    if (p == idleproc || p->rq != NULL)
        return;
    assert(list_empty(&p->run_link));
    if (p->vruntime < rq->min_vruntime)
        p->vruntime = rq->min_vruntime;
    list_entry_t *head = &rq->run_list, *pos = list_next(head);
    while (pos != head && le2proc(pos, run_link)->vruntime <= p->vruntime)
        pos = list_next(pos);
    attach_proc(rq, p);
    list_add_before(pos, &p->run_link);
}

static struct proc_struct *fair_pick(struct run_queue *rq)
{
    struct proc_struct *p = front(rq);
    if (p)
        rq->min_vruntime = p->vruntime;
    return p;
}

static void fair_tick(struct run_queue *rq, struct proc_struct *p)
{
    uint32_t weight = p->lab6_priority ? p->lab6_priority : 1;
    p->vruntime += VR_UNIT / weight;
    struct proc_struct *left = front(rq);
    uint64_t floor = p->vruntime;
    if (left && left->vruntime < floor)
        floor = left->vruntime;
    if (floor > rq->min_vruntime)
        rq->min_vruntime = floor;
    if (left && p->vruntime - floor >= VR_UNIT / 2)
        p->need_resched = 1;
}

struct sched_class cfs_sched_class = {
    .name = "CFS_simple", .init = init_queue, .enqueue = fair_enqueue,
    .dequeue = unlink_proc, .pick_next = fair_pick, .proc_tick = fair_tick,
};
