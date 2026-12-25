// Optional in-kernel replay. Only called by "make BENCH=1 qemu".
// The mock PCBs and queues are separate from the boot CPU's real run queue.
#include <default_sched.h>
#include <proc.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>

enum { N = 5 };
static struct proc_struct procs[N];

static void reset_jobs(void)
{
    memset(procs, 0, sizeof(procs));
    for (int i = 0; i < N; ++i)
    {
        struct proc_struct *p = &procs[i];
        p->pid = 100 + i;
        p->state = PROC_RUNNABLE;
        list_init(&p->run_link);
        skew_heap_init(&p->lab6_run_pool);
        p->lab6_priority = i + 1;
    }
}

static void check_edges(void)
{
    struct run_queue q = {0};
    struct sched_class *rr = &default_sched_class, *s = &stride_sched_class;
    reset_jobs();
    struct proc_struct *a = procs, *b = procs + 1;
    rr->init(&q);
    assert(!rr->pick_next(&q));
    a->time_slice = -1;
    b->time_slice = 2;
    rr->enqueue(&q, a);
    rr->enqueue(&q, a);
    rr->enqueue(&q, b);
    assert(q.proc_num == 2 && rr->pick_next(&q) == a && a->time_slice == MAX_TIME_SLICE);
    rr->dequeue(&q, a);
    assert(!a->rq && list_empty(&a->run_link) && rr->pick_next(&q) == b);
    rr->dequeue(&q, b);
    rr->proc_tick(&q, b);
    assert(!b->need_resched && b->time_slice == 1);
    rr->proc_tick(&q, b);
    rr->proc_tick(&q, b);
    assert(b->need_resched && !b->time_slice && !q.proc_num);
    s->init(&q);
    assert(!s->pick_next(&q));
    a->lab6_stride = 0xfffffffeU;
    a->lab6_priority = 0;
    b->lab6_stride = 2;
    b->lab6_priority = 0xffffffffU;
    s->enqueue(&q, b);
    s->enqueue(&q, a);
    s->enqueue(&q, a);
    assert(q.proc_num == 2 && s->pick_next(&q) == a && a->lab6_stride < 0xfffffffeU);
    s->dequeue(&q, a);
    s->enqueue(&q, a);
    assert(s->pick_next(&q) == b && b->lab6_stride == 3);
    s->dequeue(&q, b);
    s->dequeue(&q, a);
    assert(!a->rq && !b->rq && !q.proc_num && !q.lab6_run_pool);
    cprintf("[bench] edges PASS\n");
}

struct job {
    int arrival, service;
};

static const struct job workloads[][N] = {
    {{0,18}, {0,2}, {0,4}, {0,9}, {0,1}},
    {{0,18}, {2,2}, {4,4}, {6,9}, {9,1}},
    {{0,12}, {0,12}, {0,12}, {0,12}, {0,12}},
};

static void replay(struct sched_class *sc, int test, int quantum)
{
    const struct job *jobs = workloads[test];
    struct run_queue q = {0};
    struct proc_struct *running = NULL;
    int left[N], last = -1, changes = 0, completed = 0;
    int wait = 0, turnaround = 0, response = 0, maxwait = 0;
    reset_jobs();
    q.max_time_slice = quantum;
    sc->init(&q);
    for (int now = 0; completed < N; ++now)
    {
        assert(now < 1000);
        for (int i = 0; i < N; ++i)
        {
            if (jobs[i].arrival == now)
            {
                left[i] = jobs[i].service;
                procs[i].burst_estimate = left[i];
                procs[i].waking = 1;
                sc->enqueue(&q, &procs[i]);
                procs[i].waking = 0;
            }
        }
        if (!running)
        {
            running = sc->pick_next(&q);
            if (!running)
            {
                assert(!q.proc_num);
                continue;
            }
            sc->dequeue(&q, running);
            assert(!running->rq);
        }
        int id = running - procs;
        assert(id >= 0 && id < N && left[id] > 0);
        if (last >= 0 && last != id)
            ++changes;
        last = id;
        if (left[id] == jobs[id].service)
            response += now - jobs[id].arrival;

        sc->proc_tick(&q, running);
        if (--left[id] == 0)
        {
            int elapsed = now + 1 - jobs[id].arrival;
            int delay = elapsed - jobs[id].service;
            wait += delay;
            turnaround += elapsed;
            if (delay > maxwait)
                maxwait = delay;
            ++completed;
            running = NULL;
        }
        else if (running->need_resched)
        {
            running->need_resched = 0;
            sc->enqueue(&q, running);
            running = NULL;
        }
    }
    assert(q.proc_num == 0 && sc->pick_next(&q) == NULL);
    if (quantum != MAX_TIME_SLICE)
        cprintf("[quantum=%d] ", quantum);
    cprintf("[bench] W%d %s wait=%d turn=%d resp=%d maxwait=%d switches=%d\n",
            test + 1, sc->name, wait, turnaround, response, maxwait, changes);
}

// Charge 30,000 ticks, including multiple 32-bit stride wraps, using the
// production callbacks. Dispatching the same task twice still costs a slice.
static void shares(struct sched_class *sc)
{
    struct run_queue q = {0};
    int count[N] = {0};
    reset_jobs();
    sc->init(&q);
    for (int i = 0; i < N; ++i)
        sc->enqueue(&q, &procs[i]);
    struct proc_struct *p = NULL;
    for (int tick = 0; tick < 30000; ++tick)
    {
        if (!p)
        {
            p = sc->pick_next(&q);
            assert(p && p->rq == &q);
            sc->dequeue(&q, p);
        }
        count[p - procs]++;
        sc->proc_tick(&q, p);
        if (p->need_resched)
        {
            p->need_resched = 0;
            sc->enqueue(&q, p);
            p = NULL;
        }
    }
    cprintf("[bench] share %s", sc->name);
    for (int i = 0; i < N; ++i)
    {
        int target = sc == &default_sched_class ? 6000 : 2000 * (i + 1);
        assert(count[i] >= target - 15 && count[i] <= target + 15);
        cprintf(" %d", count[i]);
        if (procs[i].rq)
            sc->dequeue(&q, &procs[i]);
    }
    assert(!q.proc_num && !q.lab6_run_pool && list_empty(&q.run_list));
    cprintf("\n");
}

void sched_benchmark(void)
{
    struct sched_class *policies[] = {
        &fifo_sched_class, &sjf_sched_class, &srtf_sched_class, &prio_rr_sched_class,
        &default_sched_class, &stride_sched_class, &cfs_sched_class,
    };
    check_edges();
    for (int w = 0; w < sizeof(workloads) / sizeof(workloads[0]); ++w)
        for (int i = 0; i < sizeof(policies) / sizeof(policies[0]); ++i)
            replay(policies[i], w, MAX_TIME_SLICE);
    replay(&default_sched_class, 2, 1);
    replay(&default_sched_class, 2, 10);
    shares(&default_sched_class);
    shares(&stride_sched_class);
    shares(&cfs_sched_class);
    cprintf("[bench] PASS\n");
}
