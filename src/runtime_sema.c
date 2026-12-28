/* Kernel semaphores: 32-bit IDs, counted tokens and FIFO waiters.
 * Priority-ordered semaphores are approximated by FIFO order. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
typedef struct Waiter {
    int32_t need, result;
    int32_t done; /* set last, under the lock: the waiter returns without the lock on Windows */
#ifndef _WIN32
    pthread_cond_t event;
#endif
    struct Waiter *next;
} Waiter;
typedef struct Sema {
    uint32_t id, attr;
    int32_t count, initial, maximum;
    Waiter *first;
    struct Sema *next;
} Sema;
/* Windows: the thread that signals wakes the waiters after it leaves the lock, and a woken waiter
 * does not need the lock again. With a condition variable the woken thread went straight for
 * the lock its waker still held, and the game's main thread then waited for it in turn. */
#ifdef _WIN32
static SRWLOCK lock=SRWLOCK_INIT;
static void enter(void) { AcquireSRWLockExclusive(&lock); }
static void leave(void) { ReleaseSRWLockExclusive(&lock); }
#else
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static void enter(void) { pthread_mutex_lock(&lock); }
static void leave(void) { pthread_mutex_unlock(&lock); }
#endif
/* Waiters to wake once the lock is free. Only their addresses are kept: a waiter can return, and
 * its stack go, before the wake. */
typedef struct { void *address[16]; unsigned count; } Wakes;
static void wake_now(Wakes *k) {
#ifdef _WIN32
    for (unsigned i=0;i<k->count;++i) WakeByAddressSingle(k->address[i]);
#endif
    k->count=0;
}
static Sema *registry;
static uint32_t next_id=1;
static size_t created, deleted, acquired, signaled, timed_out;
/* A found semaphore moves to the front. New ones went in front, so the ones made at boot
 * sat behind every one made since, each wait and signal walking past them under the one lock
 * (from Awakenchan 0.9.34 beta 9.9). Not for the diagnostic snapshot, which leaves the order
 * alone. SPARTAN_SEMA_FRONT=0: the list keeps its order, as before. */
static Sema *find_ordered(uint32_t id,int reorder) {
    static int front=-1;
    if (front<0) { const char *e=getenv("SPARTAN_SEMA_FRONT"); front=!(e && e[0]=='0'); }
    Sema **link=&registry;
    for (Sema *s=registry;s;link=&s->next,s=s->next) {
        if (s->id!=id) continue;
        if (reorder && front && link!=&registry) { *link=s->next; s->next=registry; registry=s; }
        return s;
    }
    return NULL;
}
static Sema *find(uint32_t id) { return find_ordered(id,1); }
#ifndef _WIN32
static void host_check(int e) {
    if (e) { fprintf(stderr,"STOP: semaphore host error %d\n",e); exit(21); }
}
#endif
/* Under the lock, with `w` already off its list. */
static void finish(Waiter *w,int32_t result,Wakes *k) {
    w->result=result;
#ifdef _WIN32
    if (k->count==sizeof(k->address)/sizeof(*k->address)) wake_now(k);
    k->address[k->count++]=&w->done;
    __atomic_store_n(&w->done,1,__ATOMIC_RELEASE);
#else
    (void)k;
    w->done=1;
    host_check(pthread_cond_signal(&w->event));
#endif
}
/* Waits use this clock for their deadlines. winpthreads condition variables accept only
 * CLOCK_REALTIME (pthread_condattr_setclock(CLOCK_MONOTONIC) fails with EINVAL). */
#ifdef _WIN32
#define WAIT_CLOCK CLOCK_REALTIME
#else
#define WAIT_CLOCK CLOCK_MONOTONIC
#endif
static uint64_t now_ns(void) {
    struct timespec t;
    if (clock_gettime(WAIT_CLOCK,&t)) { perror("clock_gettime"); exit(1); }
    return (uint64_t)t.tv_sec*1000000000+(uint64_t)t.tv_nsec;
}
#ifdef _WIN32
/* A worker of the game that finds no job gets one again within microseconds when frames are short.
 * It stays awake that long before it sleeps: its waker, the game's main thread, is spared the
 * system call that wakes a sleeper, and the job starts sooner. With fewer than 12 hardware
 * threads the threads that draw need the time. SPARTAN_SEMA_SPIN_US overrides the time, 0 turns
 * it off. */
static void stay_awake(const Waiter *w) {
    static LONGLONG ticks=-1;
    LONGLONG limit=__atomic_load_n(&ticks,__ATOMIC_RELAXED);
    LARGE_INTEGER t;
    if (limit<0) {
        const char *e=getenv("SPARTAN_SEMA_SPIN_US");
        DWORD_PTR process=0,system=0;
        const int threads=GetProcessAffinityMask(GetCurrentProcess(),&process,&system) ? __builtin_popcountll(process) : 0;
        const int us=e ? atoi(e) : threads>=12 ? 60 : 0;
        QueryPerformanceFrequency(&t);
        limit=us>0 ? t.QuadPart*us/1000000 : 0;
        __atomic_store_n(&ticks,limit,__ATOMIC_RELAXED);
    }
    if (!limit) return;
    QueryPerformanceCounter(&t);
    const LONGLONG end=t.QuadPart+limit;
    do {
        for (int i=0;i<8;++i) {
            if (__atomic_load_n(&w->done,__ATOMIC_ACQUIRE)) return;
            __builtin_ia32_pause();
        }
        QueryPerformanceCounter(&t);
    } while (t.QuadPart<end);
}
#endif
static ABI int32_t sem_create(uint32_t *out,const char *name,uint32_t attr,
                              int32_t initial,int32_t maximum,const void *options) {
    if (!out || !name || attr>2 || initial<0 || maximum<=0 || initial>maximum) return ERR(22);
    if (options) { fputs("STOP: semaphore options are not implemented\n",stderr); exit(21); }
    Sema *s=calloc(1,sizeof(*s));
    if (!s) return ERR(12);
    enter();
    if (next_id==UINT32_MAX) { leave(); free(s); return ERR(28); }
    s->id=next_id++; s->attr=attr; s->count=s->initial=initial; s->maximum=maximum;
    s->next=registry; registry=s; *out=s->id; ++created;
    printf("Runtime: semaphore id=%u, attr=%u, initial=%d, max=%d\n",s->id,attr,initial,maximum);
    leave();
    return 0;
}
static int32_t wait_count(uint32_t id,int32_t need,uint32_t *timeout,int block) {
    enter();
    Sema *s=find(id);
    int32_t result=0;
    if (!s) result=ERR(3);
    else if (need<=0 || need>s->maximum) result=ERR(22);
    else if (s->count>=need) { s->count-=need; ++acquired; }
    else if (!block) result=ERR(16);
    else if (timeout && !*timeout) { result=ERR(60); ++timed_out; }
    else {
        /* Priority-ordered semaphores (attr 2) are served FIFO: there is no
           PS4 priority scheduler, host threads run at equal priority. */
        static int trace=-1;
        if (trace<0) trace=getenv("SPARTAN_TRACE_SEMA")!=NULL;
        if (trace) fprintf(stderr,"Runtime: blocking wait on semaphore %u (need %d, count %d)\n",id,need,s->count); /* deadlock diagnosis */
        Waiter w={.need=need};
        Waiter **tail=&s->first;
        while (*tail) tail=&(*tail)->next;
        *tail=&w;
        uint64_t deadline=timeout ? now_ns()+(uint64_t)*timeout*1000 : 0;
#ifdef _WIN32
        leave();
        if (!timeout || *timeout>=1000) stay_awake(&w);
        while (!__atomic_load_n(&w.done,__ATOMIC_ACQUIRE)) {
            const uint64_t now=timeout ? now_ns() : 0;
            if (timeout && now>=deadline) {
                /* Still on the list means nobody finished it, and that its semaphore lives. */
                enter();
                if (!w.done) {
                    Waiter **p=&s->first;
                    while (*p!=&w) p=&(*p)->next;
                    *p=w.next; w.result=ERR(60); w.done=1; ++timed_out;
                }
                leave();
                break;
            }
            int32_t waiting=0;
            const DWORD ms=timeout ? (DWORD)((deadline-now+999999)/1000000) : INFINITE;
            WaitOnAddress(&w.done,&waiting,sizeof(waiting),ms);
        }
#else
        pthread_condattr_t attr;
        host_check(pthread_condattr_init(&attr));
        host_check(pthread_condattr_setclock(&attr,WAIT_CLOCK));
        host_check(pthread_cond_init(&w.event,&attr));
        host_check(pthread_condattr_destroy(&attr));
        struct timespec end={.tv_sec=(time_t)(deadline/1000000000),.tv_nsec=(long)(deadline%1000000000)};
        while (!w.done) {
            int e=timeout ? pthread_cond_timedwait(&w.event,&lock,&end) : pthread_cond_wait(&w.event,&lock);
            if (e==ETIMEDOUT && !w.done) {
                Waiter **p=&s->first;
                while (*p!=&w) p=&(*p)->next;
                *p=w.next; w.result=ERR(60); w.done=1; ++timed_out;
            } else if (e!=ETIMEDOUT) host_check(e);
        }
        host_check(pthread_cond_destroy(&w.event));
        leave();
#endif
        if (timeout) {
            uint64_t now=now_ns();
            *timeout=w.result ? 0 : (uint32_t)(now>=deadline ? 0 : (deadline-now)/1000);
        }
        return w.result;
    }
    leave();
    return result;
}
static ABI int32_t sem_wait(uint32_t id,int32_t need,uint32_t *timeout) {
    const uint64_t wait_start=runtime_wait_begin();
    const int32_t r=wait_count(id,need,timeout,1);
    runtime_wait_end("semaphore wait",wait_start,"id",id);
    return r;
}
static ABI int32_t sem_poll(uint32_t id,int32_t need) { return wait_count(id,need,NULL,0); }
static ABI int32_t sem_signal(uint32_t id,int32_t count) {
    Wakes wakes; wakes.count=0;
    enter();
    Sema *s=find(id);
    int32_t result=0;
    if (!s) result=ERR(3);
    else if (count<=0 || count>s->maximum-s->count) result=ERR(22);
    else {
        s->count+=count; ++signaled;
        Waiter **p=&s->first;
        while (*p) {
            Waiter *w=*p;
            if (w->need>s->count) { p=&w->next; continue; }
            s->count-=w->need; *p=w->next; ++acquired;
            finish(w,0,&wakes);
        }
    }
    leave();
    wake_now(&wakes);
    return result;
}
static int32_t wake_all(Sema *s,int32_t result,Wakes *wakes) {
    int32_t count=0;
    while (s->first) {
        Waiter *w=s->first; s->first=w->next;
        ++count;
        finish(w,result,wakes);
    }
    return count;
}
static ABI int32_t sem_cancel(uint32_t id,int32_t count,int32_t *waiters) {
    Wakes wakes; wakes.count=0;
    enter();
    Sema *s=find(id);
    int32_t result=0;
    if (!s) result=ERR(3);
    else if (count>s->maximum) result=ERR(22);
    else {
        int32_t n=wake_all(s,ERR(85),&wakes);
        if (waiters) *waiters=n;
        s->count=count<0 ? s->initial : count;
    }
    leave();
    wake_now(&wakes);
    return result;
}
static ABI int32_t sem_delete(uint32_t id) {
    Wakes wakes; wakes.count=0;
    enter();
    Sema **p=&registry;
    while (*p && (*p)->id!=id) p=&(*p)->next;
    if (!*p) { leave(); return ERR(3); }
    Sema *s=*p; *p=s->next; ++deleted;
    wake_all(s,ERR(13),&wakes);
    free(s); /* a finished waiter does not touch it again */
    leave();
    wake_now(&wakes);
    return 0;
}
/* Read-only test/diagnostic snapshot, not exposed to guest code. */
unsigned runtime_sema_waiters(uint32_t id) {
    enter();
    Sema *s=find_ordered(id,0); unsigned n=0;
    if (s) for (Waiter *w=s->first;w;w=w->next) ++n;
    leave();
    return n;
}
uintptr_t runtime_sema_resolve(const char *name) {
    if (!strcmp(name,"188x57JYp0g#libkernel")) return (uintptr_t)sem_create;
    if (!strcmp(name,"Zxa0VhQVTsk#libkernel")) return (uintptr_t)sem_wait;
    if (!strcmp(name,"4czppHBiriw#libkernel")) return (uintptr_t)sem_signal;
    if (!strcmp(name,"12wOHk8ywb0#libkernel")) return (uintptr_t)sem_poll;
    if (!strcmp(name,"4DM06U2BNEY#libkernel")) return (uintptr_t)sem_cancel;
    if (!strcmp(name,"R1Jvn8bSCW8#libkernel")) return (uintptr_t)sem_delete;
    return 0;
}
void runtime_sema_report(void) {
    enter();
    printf("Runtime: semaphores created=%zu, deleted=%zu, acquired=%zu, signals=%zu, timeouts=%zu\n",
           created,deleted,acquired,signaled,timed_out);
    leave();
}

