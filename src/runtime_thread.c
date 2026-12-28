/* Guest threads on host pthreads. Each guest thread owns a FreeBSD-style TCB
 * (variant II: static TLS below the TCB). The loader rewrites the eboot's
 * `mov rax, fs:[0]` into `mov rax, gs:[0]`, so GS base = guest TCB while glibc
 * keeps FS. Priorities/affinity are recorded, not enforced by a PS4 scheduler.
 * Windows: GS is the TEB and cannot be moved. The guest TCB lives in a TLS slot of the TEB
 * instead, and the loader rewrites the load to `mov rax, gs:[0x1480+8*slot]` (TlsSlots),
 * the same 9-byte instruction with another displacement. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <asm/prctl.h>
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define ATTR_MAGIC UINT32_C(0x41545452)
#define STACK_MARGIN (256*1024)
#define MIN_STACK (64*1024)
#define DEFAULT_STACK (1024*1024)
#define DEFAULT_PRIO 700

typedef void *(ABI *GuestEntry)(void *);
typedef struct ThreadAttr {
    uint32_t magic;
    int detached, policy, prio, inherit;
    uint64_t stack, guard, affinity;
    struct ThreadAttr *next;
} ThreadAttr;
typedef struct GuestThread {
    /* Guest-visible TCB is allocated separately; this is the ScePthread handle. */
    uint64_t *tcb;
    unsigned char *tls_block;
    /* Linux stack mapping handed to pthread_attr_setstack (Windows stacks are
     * placed by pthread itself, so these stay NULL/0 there). Reclaimed once,
     * after the thread is dead, by free_thread_resources(); the record itself
     * is deliberately kept, so post-exit queries (prio, affinity, name) still
     * find the handle. */
    void *stack_memory;
    size_t stack_bytes;
    int stack_low_mapped, resources_freed, reaper_claimed;
    pthread_t host;
    GuestEntry entry;
    void *argument, *result;
    ThreadAttr attr;
    char name[32];
    int detached, finished, joined, host_owned;
#ifdef _WIN32
    spartanport_jmp_buf exit_jump; /* no SEH unwinding through guest frames */
#else
    jmp_buf exit_jump;
#endif
    struct GuestThread *next;
} GuestThread;

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static ThreadAttr *attributes;
static GuestThread *threads;
static _Thread_local GuestThread *current;

static int slow_wait_ms(void) {
    static int threshold_ms=-1;
    if (threshold_ms<0) { const char *e=getenv("SPARTAN_SLOW_WAITS"); threshold_ms=e ? atoi(e) : 0; }
    return threshold_ms;
}
/* SPARTAN_WAIT_SUMS=1 (measurement): total blocked time per thread and kind of wait, every 5 s. */
static int wait_sums(void) {
    static int on=-1;
    if (on<0) { const char *e=getenv("SPARTAN_WAIT_SUMS"); on=e && e[0]=='1'; }
    return on;
}
typedef struct { const char *thread, *what; char detail[24]; uint64_t ns, count; } WaitSum;
static WaitSum wait_table[48];
static pthread_mutex_t wait_lock=PTHREAD_MUTEX_INITIALIZER;
static uint64_t wait_window;
static void wait_sum_add(const char *thread,const char *what,const char *detail,uint64_t ns,uint64_t now) {
    pthread_mutex_lock(&wait_lock);
    int slot=-1;
    for (int i=0;i<48 && slot<0;++i) {
        WaitSum *w=&wait_table[i];
        if (!w->what) { w->thread=thread; w->what=what; snprintf(w->detail,sizeof(w->detail),"%s",detail ? detail : ""); slot=i; }
        else if (w->thread==thread && w->what==what && !strncmp(w->detail,detail ? detail : "",sizeof(w->detail)-1)) slot=i;
    }
    if (slot>=0) { wait_table[slot].ns+=ns; ++wait_table[slot].count; }
    if (!wait_window) wait_window=now;
    if (now-wait_window>=5000000000ull) {
        const double seconds=(now-wait_window)/1e9;
        fprintf(stderr,"Wait sums (ms blocked per second, waits per second):");
        for (int shown=0;shown<30;++shown) {
            int best=-1;
            for (int i=0;i<48;++i) if (wait_table[i].ns && (best<0 || wait_table[i].ns>wait_table[best].ns)) best=i;
            if (best<0) break;
            WaitSum *w=&wait_table[best];
            fprintf(stderr," [%s] %s %s %.1f ms %.0f/s;",w->thread,w->what,w->detail,w->ns/1e6/seconds,w->count/seconds);
            w->ns=0; w->count=0;
        }
        fprintf(stderr,"\n");
        for (int i=0;i<48;++i) { wait_table[i].ns=0; wait_table[i].count=0; }
        wait_window=now;
    }
    pthread_mutex_unlock(&wait_lock);
}
uint64_t runtime_wait_begin(void) {
    if (slow_wait_ms()<=0 && !wait_sums()) return 0;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec;
}
void runtime_wait_end(const char *what,uint64_t start,const char *detail,long long arg) {
    if (!start) return;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    const uint64_t now=(uint64_t)t.tv_sec*1000000000ull+(uint64_t)t.tv_nsec, ns=now-start;
    if (wait_sums()) {
        const int saved=errno;
        wait_sum_add(current ? current->name : "host",what,detail,ns,now);
        errno=saved;
    }
    if (slow_wait_ms()<=0 || ns<(uint64_t)slow_wait_ms()*1000000ull) return;
    static unsigned logged;
    if (__atomic_fetch_add(&logged,1,__ATOMIC_RELAXED)>=4000) return;
    /* Callers read errno after this (a failed read returns -errno); a failed log write must not
     * change it. */
    const int saved_errno=errno;
    fprintf(stderr,"Slow wait: %s %.1f ms, thread '%s' %s %lld\n",what,ns/1e6,
            current ? current->name : "host",detail ? detail : "",arg);
    errno=saved_errno;
}
static _Thread_local int32_t guest_errno;
static const unsigned char *tls_template;
static uint64_t tls_filesz, tls_memsz, tls_align=16;
static size_t created, joined_count, exited;

void runtime_set_main_tls(const void *data,uint64_t filesz,uint64_t memsz,uint64_t align) {
    tls_template=data; tls_filesz=filesz; tls_memsz=memsz; tls_align=align ? align : 16;
}
static void set_host_name(const char *name);
static uint64_t tls_offset(void) { return (tls_memsz+tls_align-1)&~(tls_align-1); }
#ifdef _WIN32
/* TEB TlsSlots[64] start at gs:0x1480; slots 64+ live elsewhere and cannot be used. */
static DWORD tls_slot=TLS_OUT_OF_INDEXES;
uint32_t runtime_thread_tcb_offset(void) {
    if (tls_slot==TLS_OUT_OF_INDEXES) {
        tls_slot=TlsAlloc();
        if (tls_slot>=64) { fprintf(stderr,"STOP: no TEB TLS slot below 64 (got %lu)\n",tls_slot); exit(21); }
    }
    return 0x1480+8*(uint32_t)tls_slot;
}
static void set_gs(void *base) {
    runtime_thread_tcb_offset();
    if (!TlsSetValue(tls_slot,base)) { fprintf(stderr,"STOP: TlsSetValue failed (%lu)\n",GetLastError()); exit(21); }
}
#else
static void set_gs(void *base) {
    if (syscall(SYS_arch_prctl,ARCH_SET_GS,(unsigned long)base)) { perror("STOP: arch_prctl(ARCH_SET_GS)"); exit(21); }
}
#endif
/* Build TCB/static TLS for the calling host thread and point GS at it. */
static void attach(GuestThread *t) {
    uint64_t offset=tls_offset();
    size_t total=offset+256;
    unsigned char *block=runtime_low_alloc(total);
    if (!block) { fputs("Cannot allocate guest TLS\n",stderr); exit(1); }
    memset(block,0,total);
    if (tls_filesz) memcpy(block,tls_template,tls_filesz);
    uint64_t *tcb=(uint64_t *)(block+offset);
    static uint64_t dtv[3];
    tcb[0]=(uint64_t)(uintptr_t)tcb;         /* tcb_self */
    tcb[1]=(uint64_t)(uintptr_t)dtv;         /* tcb_dtv (static module only) */
    tcb[2]=(uint64_t)(uintptr_t)t;           /* tcb_thread */
    t->tls_block=block; t->tcb=tcb;
    set_gs(tcb);
    current=t;
}
static GuestThread *new_thread(void) {
    GuestThread *t=runtime_low_alloc(sizeof(*t));
    if (!t) return NULL;
    t->attr=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.stack=DEFAULT_STACK,.affinity=0x7f};
    return t;
}
static void publish(GuestThread *t) {
    pthread_mutex_lock(&lock); t->next=threads; threads=t; pthread_mutex_unlock(&lock);
}
/* Host threads that call into guest code without being created by the guest
 * (the main thread, test threads) get a record on first use. */
GuestThread *runtime_thread_current(void) {
    if (current) return current;
    GuestThread *t=new_thread();
    if (!t) { fputs("Cannot allocate guest thread\n",stderr); exit(1); }
    t->host=pthread_self(); t->host_owned=1;
    snprintf(t->name,sizeof(t->name),"host");
    attach(t); publish(t);
    return t;
}
/* Host threads that call guest code (HLE decoders invoking guest callbacks) need
 * a TCB/TLS like guest threads; the record lives until process exit. */
void runtime_thread_attach_host(const char *name) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "host");
}
void runtime_thread_attach_main(void) {
    GuestThread *t=runtime_thread_current();
    snprintf(t->name,sizeof(t->name),"main");
    set_host_name(t->name);
}
/* Records are never removed (games create threads again during every load), so a found
 * thread moves to the front: the threads the game asks about (priorities, affinity) are not
 * behind every finished one (from Awakenchan 0.9.34 beta 9.9). SPARTAN_THREAD_FRONT=0: the list
 * keeps its order, as before. */
static GuestThread *find_thread(void *handle) {
    static int front=-1;
    if (front<0) { const char *e=getenv("SPARTAN_THREAD_FRONT"); front=!(e && e[0]=='0'); }
    /* The game asks about the same few threads all the time, on every thread at once: the last
     * ones found, without the lock (a record stays valid until the process ends). */
    static _Thread_local GuestThread *recent[16];
    GuestThread **known=&recent[((uintptr_t)handle>>6)%16];
    if (handle && *known==handle) return *known;
    GuestThread *found=NULL;
    pthread_mutex_lock(&lock);
    GuestThread **link=&threads;
    for (GuestThread *t=threads;t;link=&t->next,t=t->next) {
        if (t!=handle) continue;
        found=t;
        if (front && link!=&threads) { *link=t->next; t->next=threads; threads=t; }
        break;
    }
    pthread_mutex_unlock(&lock);
    if (found) *known=found;
    return found;
}
static ThreadAttr *find_attr(ThreadAttr **slot) {
    if (!slot || !*slot) return NULL;
    ThreadAttr *found=NULL;
    pthread_mutex_lock(&lock);
    for (ThreadAttr *a=attributes;a;a=a->next) if (a==*slot && a->magic==ATTR_MAGIC) { found=a; break; }
    pthread_mutex_unlock(&lock);
    return found;
}

static ABI void *thread_self(void) { return runtime_thread_current(); }
static ABI int32_t *guest_error(void) { return &guest_errno; }
int32_t *runtime_errno(void) { return &guest_errno; }

static ABI int32_t attr_init(ThreadAttr **out) {
    if (!out) return ERR(22);
    ThreadAttr *a=runtime_low_alloc(sizeof(*a));
    if (!a) return ERR(12);
    *a=(ThreadAttr){.magic=ATTR_MAGIC,.policy=1,.prio=DEFAULT_PRIO,.inherit=4,.stack=DEFAULT_STACK,.guard=4096,.affinity=0x7f};
    pthread_mutex_lock(&lock); a->next=attributes; attributes=a; pthread_mutex_unlock(&lock);
    *out=a; return 0;
}
static ABI int32_t attr_destroy(ThreadAttr **slot) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    pthread_mutex_lock(&lock);
    ThreadAttr **link=&attributes;
    while (*link!=a) link=&(*link)->next;
    *link=a->next; a->magic=0;
    pthread_mutex_unlock(&lock);
    runtime_low_free(a); *slot=NULL; return 0;
}
static ABI int32_t attr_get(void *thread,ThreadAttr **out) {
    ThreadAttr *a=find_attr(out);
    if (!a || !thread) return ERR(22);
    GuestThread *t=find_thread(thread);
    if (!t) return ERR(3);
    ThreadAttr *next=a->next;
    *a=t->attr; a->magic=ATTR_MAGIC; a->next=next;
    a->detached=t->detached;
    return 0;
}
static ABI int32_t attr_set_stack(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || size<16384) return ERR(22);
    a->stack=size; return 0;
}
static ABI int32_t attr_get_stack(ThreadAttr **slot,uint64_t *size) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !size) return ERR(22);
    *size=a->stack; return 0;
}
static ABI int32_t attr_set_detach(ThreadAttr **slot,int state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (state!=0 && state!=1)) return ERR(22);
    a->detached=state; return 0;
}
static ABI int32_t attr_get_detach(ThreadAttr **slot,int *state) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !state) return ERR(22);
    *state=a->detached; return 0;
}
static ABI int32_t attr_set_policy(ThreadAttr **slot,int policy) {
    ThreadAttr *a=find_attr(slot);
    if (!a || policy<1 || policy>3) return ERR(22);
    a->policy=policy; return 0;
}
static ABI int32_t attr_set_inherit(ThreadAttr **slot,int inherit) {
    ThreadAttr *a=find_attr(slot);
    if (!a || (inherit!=0 && inherit!=4)) return ERR(22);
    a->inherit=inherit; return 0;
}
static ABI int32_t attr_set_param(ThreadAttr **slot,const int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    a->prio=*param; return 0;
}
static ABI int32_t attr_get_param(ThreadAttr **slot,int *param) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !param) return ERR(22);
    *param=a->prio; return 0;
}
static ABI int32_t attr_set_affinity(ThreadAttr **slot,uint64_t mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->affinity=mask; return 0;
}
static ABI int32_t attr_affinity(ThreadAttr **slot,uint64_t *mask) {
    ThreadAttr *a=find_attr(slot);
    if (!a || !mask) return ERR(22);
    *mask=a->affinity; return 0;
}
static ABI int32_t attr_set_guard(ThreadAttr **slot,uint64_t size) {
    ThreadAttr *a=find_attr(slot);
    if (!a) return ERR(22);
    a->guard=size; return 0;
}

/* Linux thread names hold 15 characters; longer ones would be rejected. */
static void set_host_name(const char *name) {
    char host[16]={0};
    memcpy(host,name,strnlen(name,sizeof(host)-1));
    pthread_setname_np(pthread_self(),host);
#ifdef _WIN32
    /* winpthreads only names the thread for an attached debugger; the CPU report reads this. */
    wchar_t wide[32];
    if (MultiByteToWideChar(CP_UTF8,0,name,-1,wide,32)) SetThreadDescription(GetCurrentThread(),wide);
#endif
}
/* The game's job workers take their queue with a bare spinlock (0x5a57f0: lock cmpxchg, no pause
 * or yield). On a 4-thread host the holder gets preempted and the others spin whole quanta,
 * starving the GPU command processor (#209: GPU 17% -> 72% with the workers below normal).
 * The game's own scePthreadSetprio (it raises them to 256) stays recorded only.
 * Threads the game creates with a high PS4 priority (below 400: brbDriver, the sound driver at 306,
 * and Fios I/O) run above normal, or the audio output starves on 4 threads (48 ms gaps). */
enum { HIGH_GUEST_PRIO = 400 };
static void set_host_priority(const char *name,int guest_prio) {
    int lower=!strncmp(name,"WorkerThread",12);
    if (!lower && guest_prio>=HIGH_GUEST_PRIO) return;
#ifdef _WIN32
    if (!SetThreadPriority(GetCurrentThread(),lower ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_ABOVE_NORMAL))
        printf("Runtime: cannot change the priority of '%s' (%lu)\n",name,GetLastError());
#else
    /* Raising needs CAP_SYS_NICE; without it the thread keeps the normal priority. */
    if (setpriority(PRIO_PROCESS,(id_t)syscall(SYS_gettid),lower ? 5 : -5) && lower)
        printf("Runtime: cannot change the priority of '%s' (%d)\n",name,errno);
#endif
}
#ifdef _WIN32
#define exit_setjmp(t) spartanport_setjmp((t)->exit_jump)
#define exit_longjmp(t) spartanport_longjmp((t)->exit_jump,1)
#else
#define exit_setjmp(t) setjmp((t)->exit_jump)
#define exit_longjmp(t) longjmp((t)->exit_jump,1)
#endif
/* The PS4 runs its threads with flush-to-zero and denormals-are-zero set in MXCSR, and the x87
 * control word Linux also uses; a Linux or Windows thread starts with both flags clear (MXCSR
 * 0x1f80). Game code gets different results with them clear (very small values stay as denormals
 * instead of becoming 0, and a physics step can drift or blow up from there) and runs slower on
 * denormals. The values are the ones dumped from real hardware, as in shadPS4 (shadPS4#3568,
 * StevenMiller123, found by red-prig): set on the game's main thread before its first code, and
 * on each thread it creates. */
void runtime_orbis_fpu(void) {
#if defined(__x86_64__)
    const uint32_t mxcsr=0x9fc0;
    const uint16_t fpucw=0x037f;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    __asm__ volatile("fldcw %0" : : "m"(fpucw));
#endif
}
/* Reclaim a dead guest thread's stack mapping and TLS block. Only ever called
 * after the thread is known dead (pthread_join returned, in thread_join or in
 * the detached-thread reaper below), never by the thread itself: a thread
 * cannot unmap the stack it is still running on, and its GS base still points
 * at the TLS block until it is gone. The record, name and attr are kept, so
 * find_thread and the prio/affinity getters keep working for exited threads.
 * Idempotent: the first caller clears the pointers under lock, so a second
 * caller (join after detach, or vice versa) frees nothing twice. */
static void free_thread_resources(GuestThread *t) {
    void *tls, *stack;
    size_t stack_bytes;
    int low_mapped;
    pthread_mutex_lock(&lock);
    if (t->resources_freed) { pthread_mutex_unlock(&lock); return; }
    t->resources_freed=1;
    tls=t->tls_block; t->tls_block=NULL; t->tcb=NULL;
    stack=t->stack_memory; stack_bytes=t->stack_bytes; low_mapped=t->stack_low_mapped;
    t->stack_memory=NULL; t->stack_bytes=0; t->stack_low_mapped=0;
    pthread_mutex_unlock(&lock);
    if (tls) runtime_low_free(tls);
    if (low_mapped && stack) runtime_low_unmap(stack,stack_bytes);
}
/* Detached guest threads must stay joinable at host level: pthread_detach
 * would leave nobody able to tell when the thread died, so its stack/TLS
 * could never be reclaimed safely. Instead a tiny detached reaper thread
 * blocks in pthread_join and reclaims the resources the moment the guest
 * thread exits. The reaper's own stack is a normal pthread stack, freed by
 * pthread on its exit. Host-owned threads never get a reaper (they live to
 * process exit and thread_join rejects them). */
static void *reaper_start(void *p) {
    GuestThread *t=p;
    void *value=NULL;
    if (pthread_join(t->host,&value)) {
        fprintf(stderr,"Runtime: thread reaper could not join '%s'\n",t->name);
        return NULL;
    }
    free_thread_resources(t);
    return NULL;
}
static void spawn_reaper(GuestThread *t) {
    pthread_t reaper;
    /* One reaper per thread: the creator and a guest thread that detaches itself right after
     * creation can both get here, and two reapers would join the same host thread. */
    pthread_mutex_lock(&lock);
    if (t->reaper_claimed) { pthread_mutex_unlock(&lock); return; }
    t->reaper_claimed=1;
    pthread_mutex_unlock(&lock);
    if (pthread_create(&reaper,NULL,reaper_start,t)) {
        fprintf(stderr,"Runtime: cannot spawn thread reaper for '%s'; its stack/TLS will be retained\n",t->name);
        return;
    }
    pthread_detach(reaper);
}
static void *host_start(void *p) {
    GuestThread *t=p;
    runtime_orbis_fpu();
    attach(t);
    set_host_name(t->name);
    set_host_priority(t->name,t->attr.prio);
    if (!exit_setjmp(t)) t->result=t->entry(t->argument);
    runtime_thread_keys_cleanup();
    pthread_mutex_lock(&lock); t->finished=1; ++exited; pthread_mutex_unlock(&lock);
    return t->result;
}
static int32_t create(GuestThread **out,ThreadAttr **attr_slot,GuestEntry entry,void *argument,const char *name) {
    if (!out || !entry) return ERR(22);
    ThreadAttr *a=NULL;
    if (attr_slot && !(a=find_attr(attr_slot))) return ERR(22);
    GuestThread *t=new_thread();
    if (!t) return ERR(12);
    if (a) { t->attr=*a; t->attr.next=NULL; }
    t->entry=entry; t->argument=argument; t->detached=t->attr.detached;
    snprintf(t->name,sizeof(t->name),"%s",name ? name : "guest");
    pthread_attr_t host;
    pthread_attr_init(&host);
    uint64_t stack=t->attr.stack<MIN_STACK ? MIN_STACK : t->attr.stack;
    /* Stacks below 1 TiB as on PS4; guest code may pack stack addresses. */
    size_t stack_bytes=(size_t)stack+STACK_MARGIN;
#ifdef _WIN32
    /* Windows places the stack itself (low: no high-entropy ASLR) and commits all of it:
     * guest code has no stack probes and would step over the guard page. */
    pthread_attr_setstacksize(&host,stack_bytes);
    t->stack_memory=NULL; t->stack_bytes=0; t->stack_low_mapped=0;
#else
    void *stack_memory=runtime_low_map(stack_bytes,PROT_READ|PROT_WRITE);
    if (stack_memory) pthread_attr_setstack(&host,stack_memory,stack_bytes);
    else pthread_attr_setstacksize(&host,stack_bytes);
    /* Recorded before pthread_create so the joiner/reaper can reclaim it;
     * host_start never touches these fields. */
    t->stack_memory=stack_memory; t->stack_bytes=stack_bytes; t->stack_low_mapped=stack_memory ? 1 : 0;
#endif
    publish(t);
    /* Publish the handle before the thread can run and inspect itself. */
    *out=t;
    int e=pthread_create(&t->host,&host,host_start,t);
    pthread_attr_destroy(&host);
    if (e) { fprintf(stderr,"STOP: host pthread_create failed: %d\n",e); exit(21); }
    /* Guest-detached, but host-joinable: a reaper reclaims the stack/TLS on
     * exit. pthread_detach here would make that impossible. */
    if (t->detached) spawn_reaper(t);
    pthread_mutex_lock(&lock); ++created; pthread_mutex_unlock(&lock);
    printf("Runtime: guest thread '%s' created (stack=%llu, prio=%d)\n",t->name,(unsigned long long)stack,t->attr.prio);
    return 0;
}
static ABI int32_t thread_create(GuestThread **out,ThreadAttr **attr,GuestEntry entry,void *argument,const char *name) {
    return create(out,attr,entry,argument,name);
}
static ABI int32_t thread_join(GuestThread *t,void **result) {
    if (!find_thread(t) || t->host_owned) return ERR(3);
    if (t==current) return ERR(11);
    if (t->detached || t->joined) return ERR(22);
    t->joined=1;
    void *value=NULL;
    const uint64_t wait_start=runtime_wait_begin();
    int e=pthread_join(t->host,&value);
    runtime_wait_end("thread join",wait_start,t->name,0);
    if (e) { fprintf(stderr,"STOP: host pthread_join failed: %d\n",e); exit(21); }
    if (result) *result=t->result;
    pthread_mutex_lock(&lock); ++joined_count; pthread_mutex_unlock(&lock);
    /* The thread is dead and this is its only joiner, so its stack mapping
     * and TLS block can be reclaimed now (the record itself is kept). */
    free_thread_resources(t);
    return 0;
}
static ABI int32_t thread_detach(GuestThread *t) {
    if (!find_thread(t)) return ERR(3);
    if (t->detached) return ERR(22);
    t->detached=1;
    if (t->host_owned) return 0;
    /* Already joined: resources are already reclaimed, no reaper needed.
     * Otherwise a reaper joins and reclaims on exit; pthread_detach would
     * leave the stack/TLS unreclaimable. */
    if (!t->joined) spawn_reaper(t);
    return 0;
}
static ABI __attribute__((noreturn)) void thread_exit(void *value) {
    GuestThread *t=runtime_thread_current();
    if (t->host_owned) { fputs("STOP: pthread_exit on host-owned/main thread\n",stderr); exit(21); }
    t->result=value;
    /* No host unwinder: guest frames have no registered FDEs. */
    exit_longjmp(t);
}
static ABI int32_t thread_yield(void) { runtime_thread_count_yield(0); sched_yield(); return 0; }
static ABI int32_t thread_get_prio(GuestThread *t,int *prio) {
    if (!find_thread(t)) return ERR(3);
    if (!prio) return ERR(22);
    *prio=t->attr.prio; return 0;
}
static ABI int32_t thread_set_prio(GuestThread *t,int prio) {
    if (!find_thread(t)) return ERR(3);
    t->attr.prio=prio; return 0;
}
static ABI int32_t thread_set_affinity(GuestThread *t,uint64_t mask) {
    if (!find_thread(t)) return ERR(3);
    t->attr.affinity=mask; return 0;
}
static ABI int32_t thread_get_affinity(GuestThread *t,uint64_t *mask) {
    if (!find_thread(t)) return ERR(3);
    if (!mask) return ERR(22);
    *mask=t->attr.affinity; return 0;
}
static ABI int32_t thread_rename(GuestThread *t,const char *name) {
    if (!find_thread(t)) return ERR(3);
    if (!name) return ERR(22);
    snprintf(t->name,sizeof(t->name),"%s",name);
    if (t==current) { set_host_name(t->name); set_host_priority(t->name,t->attr.prio); }
    return 0;
}
static ABI int32_t thread_equal(GuestThread *a,GuestThread *b) { return a==b; }

/* POSIX (libScePosix) variants return positive errno values. */
static int32_t posix(int32_t r) { return r ? (int32_t)((uint32_t)r&0xffff) : 0; }
static ABI int32_t posix_attr_init(ThreadAttr **a) { return posix(attr_init(a)); }
static ABI int32_t posix_attr_destroy(ThreadAttr **a) { return posix(attr_destroy(a)); }
static ABI int32_t posix_attr_set_detach(ThreadAttr **a,int s) { return posix(attr_set_detach(a,s)); }
static ABI int32_t posix_attr_set_stack(ThreadAttr **a,uint64_t s) { return posix(attr_set_stack(a,s)); }
static ABI int32_t posix_attr_set_param(ThreadAttr **a,const int *p) { return posix(attr_set_param(a,p)); }
static ABI int32_t posix_create(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg) { return posix(create(t,a,e,arg,"posix")); }
static ABI int32_t posix_create_name(GuestThread **t,ThreadAttr **a,GuestEntry e,void *arg,const char *name) { return posix(create(t,a,e,arg,name)); }
static ABI int32_t posix_join(GuestThread *t,void **r) { return posix(thread_join(t,r)); }

uintptr_t runtime_thread_resolve(const char *name) {
    static const struct { const char *nid; void *fn; } table[]={
        {"aI+OeCz8xrQ#libkernel",thread_self}, {"EotR8a3ASf4#libkernel",thread_self},
        {"9BcDykPmo1I#libkernel",guest_error},
        {"nsYoNRywwNg#libkernel",attr_init}, {"62KCwEMmzcM#libkernel",attr_destroy},
        {"x1X76arYMxU#libkernel",attr_get}, {"8+s5BzZjxSg#libkernel",attr_affinity},
        {"UTXzJbWhhTE#libkernel",attr_set_stack}, {"-Wreprtu0Qs#libkernel",attr_set_detach},
        {"4+h9EzwKF4I#libkernel",attr_set_policy}, {"DzES9hQF4f4#libkernel",attr_set_param},
        {"3qxgM4ezETA#libkernel",attr_set_affinity}, {"eXbUSpEaTsA#libkernel",attr_set_inherit},
        {"JaRMy+QcpeU#libkernel",attr_get_detach}, {"-fA+7ZlGDQs#libkernel",attr_get_stack},
        {"FXPWHNk8Of0#libkernel",attr_get_param}, {"El+cQ20DynU#libkernel",attr_set_guard},
        {"6UgtwV+0zb4#libkernel",thread_create}, {"onNY9Byn-W8#libkernel",thread_join},
        {"4qGrR6eoP9Y#libkernel",thread_detach}, {"3kg7rT0NQIs#libkernel",thread_exit},
        {"T72hz6ffq08#libkernel",thread_yield}, {"1tKyG7RlMJo#libkernel",thread_get_prio},
        {"W0Hpm2X0uPE#libkernel",thread_set_prio}, {"bt3CTBKmGyI#libkernel",thread_set_affinity}, {"rcrVFJsQWRY#libkernel",thread_get_affinity},
        {"GBUY7ywdULE#libkernel",thread_rename}, {"3PtV6p3QNX4#libkernel",thread_equal},
        {"wtkt-teR1so#libkernel",posix_attr_init}, {"zHchY8ft5pk#libkernel",posix_attr_destroy},
        {"E+tyo3lp5Lw#libkernel",posix_attr_set_detach}, {"2Q0z6rnBrTE#libkernel",posix_attr_set_stack},
        {"euKRgm0Vn2M#libkernel",posix_attr_set_param}, {"OxhIB8LB-PQ#libkernel",posix_create},
        {"Jmi+9w9u0E4#libkernel",posix_create_name}, {"h9CcP3J0oVM#libkernel",posix_join},
        {"FJrT5LuUBAU#libkernel",thread_exit},
    };
    for (size_t i=0;i<sizeof(table)/sizeof(*table);++i)
        if (!strcmp(name,table[i].nid)) return (uintptr_t)table[i].fn;
    return 0;
}
/* ---- CPU time per host thread (#209: which threads keep 4-thread CPUs at 100%) ---- */
static uint64_t guest_yields, guest_zero_sleeps;
void runtime_thread_count_yield(int zero_sleep) {
    __atomic_fetch_add(zero_sleep ? &guest_zero_sleeps : &guest_yields,1,__ATOMIC_RELAXED);
}
static struct timespec session_start;
__attribute__((constructor)) static void mark_session_start(void) { clock_gettime(CLOCK_MONOTONIC,&session_start); }
static double seconds_since(const struct timespec *t) {
    struct timespec now; clock_gettime(CLOCK_MONOTONIC,&now);
    return (double)(now.tv_sec-t->tv_sec)+(double)(now.tv_nsec-t->tv_nsec)/1e9;
}
typedef struct { char name[32]; double ms; } ThreadCpu;
enum { CPU_REPORT_MAX = 1024, CPU_REPORT_SHOWN = 15 };
static int by_cpu_desc(const void *a,const void *b) {
    double x=((const ThreadCpu *)a)->ms, y=((const ThreadCpu *)b)->ms;
    return (x<y)-(x>y);
}
/* Live threads of this process with their CPU time; threads that already exited are not listed. */
static size_t live_thread_cpu(ThreadCpu *out,size_t max) {
    size_t n=0;
#ifdef _WIN32
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    if (snap==INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 entry={.dwSize=sizeof(entry)};
    DWORD pid=GetCurrentProcessId();
    for (BOOL ok=Thread32First(snap,&entry);ok && n<max;ok=Thread32Next(snap,&entry)) {
        if (entry.th32OwnerProcessID!=pid) continue;
        HANDLE h=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,entry.th32ThreadID);
        if (!h) continue;
        FILETIME c,e,k,u;
        if (GetThreadTimes(h,&c,&e,&k,&u)) {
            ThreadCpu *t=&out[n++];
            uint64_t ticks=(((uint64_t)k.dwHighDateTime<<32)|k.dwLowDateTime)+(((uint64_t)u.dwHighDateTime<<32)|u.dwLowDateTime);
            t->ms=(double)ticks/1e4;
            PWSTR wide=NULL;
            t->name[0]=0;
            if (SUCCEEDED(GetThreadDescription(h,&wide)) && wide) {
                WideCharToMultiByte(CP_UTF8,0,wide,-1,t->name,sizeof(t->name),NULL,NULL);
                LocalFree(wide);
            }
            if (!t->name[0]) snprintf(t->name,sizeof(t->name),"tid %lu",entry.th32ThreadID);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
#else
    DIR *dir=opendir("/proc/self/task");
    if (!dir) return 0;
    long hz=sysconf(_SC_CLK_TCK);
    for (struct dirent *d;(d=readdir(dir)) && n<max;) {
        if (d->d_name[0]=='.') continue;
        char path[sizeof(d->d_name)+sizeof("/proc/self/task//stat")], line[1024];
        snprintf(path,sizeof(path),"/proc/self/task/%s/stat",d->d_name);
        FILE *f=fopen(path,"r");
        if (!f) continue;
        size_t len=fread(line,1,sizeof(line)-1,f); fclose(f);
        line[len]=0;
        char *open=strchr(line,'('), *close=strrchr(line,')');
        unsigned long utime, stime;
        /* After "(comm)": state, then fields 4..13, then utime and stime (proc(5)). */
        if (!open || !close || sscanf(close+2,"%*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %lu %lu",&utime,&stime)!=2) continue;
        ThreadCpu *t=&out[n++];
        t->ms=(double)(utime+stime)*1000.0/(double)(hz>0 ? hz : 100);
        snprintf(t->name,sizeof(t->name),"%.*s",(int)(close-open-1),open+1);
    }
    closedir(dir);
#endif
    return n;
}
static void cpu_report(void) {
    static ThreadCpu list[CPU_REPORT_MAX];
    size_t n=live_thread_cpu(list,CPU_REPORT_MAX);
    double wall=seconds_since(&session_start), total=0;
    for (size_t i=0;i<n;++i) total+=list[i].ms;
    qsort(list,n,sizeof(*list),by_cpu_desc);
    /* The affinity mask, so `start /affinity F` or taskset emulating a 4-thread CPU shows 4. */
    long hw=0;
#ifdef _WIN32
    DWORD_PTR process_mask=0, system_mask=0;
    if (GetProcessAffinityMask(GetCurrentProcess(),&process_mask,&system_mask)) hw=__builtin_popcountll(process_mask);
#else
    cpu_set_t set; CPU_ZERO(&set);
    if (!sched_getaffinity(0,sizeof(set),&set)) hw=CPU_COUNT(&set);
#endif
    printf("Runtime: CPU time by thread: session %.0f s, %zu live threads, %.0f s CPU (%.0f%% of %ld hardware threads)\n",
           wall,n,total/1000.0,wall>0 && hw>0 ? total/10.0/wall/(double)hw : 0.0,hw);
    for (size_t i=0;i<n && i<CPU_REPORT_SHOWN;++i)
        printf("Runtime:   %-24s %9.0f ms (%5.1f%% of one thread)\n",list[i].name,list[i].ms,wall>0 ? list[i].ms/10.0/wall : 0.0);
    printf("Runtime: yields guest=%llu, zero sleeps=%llu\n",
           (unsigned long long)__atomic_load_n(&guest_yields,__ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&guest_zero_sleeps,__ATOMIC_RELAXED));
}
void runtime_thread_report(void) {
    pthread_mutex_lock(&lock);
    printf("Runtime: guest threads created=%zu, exited=%zu, joined=%zu\n",created,exited,joined_count);
    pthread_mutex_unlock(&lock);
    cpu_report();
}

