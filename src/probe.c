/* Minimal x86-64 native loader experiment. Not a PS4 emulator or game port. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <SDL3/SDL.h>
#include "runtime.h"
#include "cpu_check.h"
#include "isa_rewrite.h"
#include "orb_hook.h"
#include "draw_funnel_hook.h"
#include "native_mesh_hook.h"
#include "arena_hook.h"
#include "cheat_hook.h"
#include "qte_hook.h"
#include "switch_hook.h"
#include "actor_hook.h"
#include "health_hook.h"
#include "player_hook.h"
#include "ledge_hook.h"
#include "cloth_hook.h"
#include "draw_block_hook.h"
#include "damage_hook.h"
#include "fov_hook.h"
#include "hud_hook.h"
#include "menu_hook.h"
#include "camera_hook.h"
#include "scenery_hook.h"
#include "target_hook.h"
#include "new_game_hook.h"
#include "graphics_hook.h"
#include "gpu/spartanportgpu.h"
#if !defined(__x86_64__) || !defined(__GNUC__)
#error This prototype requires x86-64 GCC or Clang (including MinGW).
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <malloc.h>
#include <unistd.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#endif

typedef struct { uint64_t address, size, flags; } Segment;
typedef struct { uint64_t target, kind, value, addend; } Reloc;
static char (*names)[128];
static uint64_t import_count;
static unsigned char *image;
static size_t page_size;
typedef struct { uint64_t base, size, init, tls_address, tls_memsz, tls_filesz, tls_module; } LinkedModule;
static LinkedModule modules[16];
static uint64_t module_count;
static int entered_game;
static int gpu_enabled;
static unsigned cpu_missing_sets; /* CPU_SET_* the host lacks; the guest code needs them rewritten */
static IsaTable *isa_table; /* rewritten sites (--isa-rewrite); the fault handlers and the report read it */
static void loader_report_hook(void) {
    if (isa_table) isa_rewrite_report(isa_table, stdout);
    if (gpu_enabled) printf("GPU: copy waits yielded %llu times\n", spartanportgpu_copy_yields());
}
int vulkan_smoke(void);

static void fail(const char *message) { fprintf(stderr, "ERROR: %s\n", message); exit(1); }
static uint64_t read64(FILE *f) {
    unsigned char b[8];
    if (fread(b, 1, 8, f) != 8) fail("truncated boot file");
    uint64_t n = 0;
    for (int i = 7; i >= 0; --i) n = (n << 8) | b[i];
    return n;
}
static size_t round_page(size_t size) { return (size + page_size - 1) & ~(page_size - 1); }
static void *allocate(size_t size) {
    void *low=runtime_low_map(size,PROT_READ|PROT_WRITE);
    if (low) return low;
#ifdef _WIN32
    void *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) fail("VirtualAlloc failed");
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) fail("mmap failed");
#endif
    return p;
}
static void protect(void *p, size_t size, unsigned flags) {
#ifdef _WIN32
    DWORD old, mode = PAGE_NOACCESS;
    if (flags & 1) mode = (flags & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    else if (flags & 2) mode = PAGE_READWRITE;
    else if (flags & 4) mode = PAGE_READONLY;
    if (!VirtualProtect(p, size, mode, &old)) fail("VirtualProtect failed");
    FlushInstructionCache(GetCurrentProcess(), p, size);
#else
    int mode = ((flags & 4) ? PROT_READ : 0) | ((flags & 2) ? PROT_WRITE : 0) | ((flags & 1) ? PROT_EXEC : 0);
    if (mprotect(p, size, mode)) fail("mprotect failed");
#endif
}
static ABI __attribute__((noreturn)) void unresolved(uint32_t id, uintptr_t argument) {
    if (id >= import_count) fail("bad import trap index");
    printf("STOP: first unsupported PS4 import: %s (index %u)\n", names[id], id);
    printf("API: %s\n", runtime_import_name(names[id]));
    printf("Caller return offset: 0x%" PRIxPTR "; first argument: 0x%" PRIxPTR "\n",
           (uintptr_t)__builtin_return_address(0) - (uintptr_t)image, argument);
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-(uintptr_t)image;
    for (uint64_t m=0;m<module_count;++m)
        if (caller>=modules[m].base && caller-modules[m].base<modules[m].size)
            printf("Caller in linked module %" PRIu64 " (%s): +0x%" PRIxPTR "\n",m,m==0 ? "libc.prx" : "system module",caller-modules[m].base);
    runtime_report();
    puts(entered_game ? "Original guest entry instructions executed; game initialization is incomplete." :
                        "Native libc initialization is incomplete; game entry has not run.");
    fflush(NULL);
    _exit(20); /* no destructors: GPU, audio and guest threads are still running */
}
#ifndef _WIN32
/* enter_on_stack(entry, arg0, arg1, stack_top): call entry(arg0,arg1) on a new stack. */
void enter_on_stack(void *entry, void *arg0, void *arg1, void *top);
__asm__(".text\n.globl enter_on_stack\nenter_on_stack:\n"
        " push %rbp\n mov %rsp,%rbp\n and $-16,%rcx\n mov %rcx,%rsp\n"
        " mov %rdi,%rax\n mov %rsi,%rdi\n mov %rdx,%rsi\n call *%rax\n"
        " mov %rbp,%rsp\n pop %rbp\n ret\n");
#endif
static ABI void guest_exit(void) { puts("Runtime: process finalizer callback reached"); }
#ifdef _WIN32
static void describe_address(char *out, size_t size, uintptr_t address) {
    HMODULE module=NULL;
    char name[MAX_PATH]="?";
    int site=isa_table ? isa_rewrite_site_of_stub(isa_table,address) : -1;
    if (site>=0 || (image && address-(uintptr_t)image<0x20000000)) {
        int n=snprintf(out,size,"guest offset 0x%" PRIxPTR,address-(uintptr_t)image);
        if (site>=0 && n>=0 && (size_t)n<size)
            snprintf(out+n,size-n," While emulating site 0x%" PRIx64 " (%s)",isa_table->sites[site].offset,isa_kind_name(isa_table->sites[site].kind));
        return;
    }
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)address,&module) && module) {
        GetModuleFileNameA(module,name,sizeof(name));
        const char *base=strrchr(name,'\\');
        snprintf(out,size,"%s+0x%" PRIxPTR,base ? base+1 : name,address-(uintptr_t)module);
        return;
    }
    snprintf(out,size,"%p",(void *)address);
}
static int fatal_reported;
static LONG fatal_exception(EXCEPTION_POINTERS *info) {
    if (__atomic_exchange_n(&fatal_reported,1,__ATOMIC_ACQ_REL)) { Sleep(INFINITE); }
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    const CONTEXT *c=info->ContextRecord;
    char where[MAX_PATH+64];
    describe_address(where,sizeof(where),(uintptr_t)c->Rip);
    if (record->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2)
        fprintf(stderr,"Fault: %s access to %p at %s (thread %lu)\n",
                record->ExceptionInformation[0]==1 ? "write" : record->ExceptionInformation[0]==8 ? "execute" : "read",
                (void *)record->ExceptionInformation[1],where,GetCurrentThreadId());
    else
        fprintf(stderr,"Fault: exception 0x%08lx at %s (thread %lu)\n",record->ExceptionCode,where,GetCurrentThreadId());
    fprintf(stderr,"  rax=%016llx rbx=%016llx rcx=%016llx rdx=%016llx\n  rsi=%016llx rdi=%016llx rbp=%016llx rsp=%016llx\n",
            c->Rax,c->Rbx,c->Rcx,c->Rdx,c->Rsi,c->Rdi,c->Rbp,c->Rsp);
    if (gpu_enabled) spartanportgpu_dump_guest_writes(info);
    /* rbp chain (guest and host code keep frame pointers). */
    uintptr_t rbp=(uintptr_t)c->Rbp;
    for (int depth=0; depth<24 && rbp; ++depth) {
        uintptr_t frame[2];
        SIZE_T got=0;
        if (!ReadProcessMemory(GetCurrentProcess(),(void *)rbp,frame,sizeof(frame),&got) || got!=sizeof(frame) || frame[0]<=rbp) break;
        describe_address(where,sizeof(where),frame[1]);
        fprintf(stderr,"  #%d %s\n",depth,where);
        rbp=frame[0];
    }
    if (isa_table) isa_rewrite_report(isa_table,stderr);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(),3);
    return EXCEPTION_CONTINUE_SEARCH;
}
/* CONTEXT <-> IsaRegs (gpr in x86 numbering). */
static void isa_context_regs(CONTEXT *c, IsaRegs *regs, int to_context) {
    DWORD64 *g[16]={&c->Rax,&c->Rcx,&c->Rdx,&c->Rbx,&c->Rsp,&c->Rbp,&c->Rsi,&c->Rdi,
                    &c->R8,&c->R9,&c->R10,&c->R11,&c->R12,&c->R13,&c->R14,&c->R15};
    for (int i=0;i<16;++i) { if (to_context) *g[i]=regs->gpr[i]; else regs->gpr[i]=*g[i]; }
    if (to_context) c->EFlags=(DWORD)regs->rflags; else regs->rflags=c->EFlags;
}
static LONG CALLBACK vectored_fault(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *record=info->ExceptionRecord;
    DWORD code=record->ExceptionCode;
    if (code==EXCEPTION_BREAKPOINT && isa_table) {
        /* An int3 ISA site: emulated here; any other breakpoint goes on to the report below. */
        IsaRegs regs;
        uintptr_t rip;
        isa_context_regs(info->ContextRecord,&regs,0);
        if (isa_rewrite_trap(isa_table,(uintptr_t)record->ExceptionAddress,&regs,&rip)) {
            isa_context_regs(info->ContextRecord,&regs,1);
            info->ContextRecord->Rip=(DWORD64)rip;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION && record->NumberParameters>=2) {
        /* GPU page tracking (write-protected guest pages) is resolved first. */
        if (gpu_enabled && spartanportgpu_handle_fault(info,(void *)record->ExceptionInformation[1])) return EXCEPTION_CONTINUE_EXECUTION;
        if (runtime_fault_recover) {
            /* A speculative guest memory read (GPU draw preparation) faulted: the thread resumes
             * in spartanport_longjmp, outside the exception dispatcher, back at its recovery point. */
            unsigned long long *buffer=*runtime_fault_recover;
            runtime_fault_recover=NULL;
            CONTEXT *c=info->ContextRecord;
            c->Rsp=((c->Rsp-128)&~(DWORD64)15)-40;
            c->Rcx=(DWORD64)(uintptr_t)buffer;
            c->Rdx=1;
            c->Rip=(DWORD64)(uintptr_t)spartanport_longjmp;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code==EXCEPTION_ACCESS_VIOLATION || code==EXCEPTION_ILLEGAL_INSTRUCTION || code==EXCEPTION_PRIV_INSTRUCTION ||
        code==EXCEPTION_STACK_OVERFLOW || code==EXCEPTION_INT_DIVIDE_BY_ZERO || code==EXCEPTION_DATATYPE_MISALIGNMENT) {
        /* Faults in guest code, the loader or the runtime end the process with a report; drivers
         * and system libraries may handle their own exceptions. */
        uintptr_t rip=(uintptr_t)info->ContextRecord->Rip;
        HMODULE self=GetModuleHandleA(NULL), module=NULL;
        int ours=(image && rip-(uintptr_t)image<0x20000000) ||
                 (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)rip,&module) && module==self) ||
                 !module;
        if (ours) return fatal_exception(info);
    }
    /* SPARTAN_STRICT_HANDLES=1: a closed or invalid handle used anywhere is reported (diagnostics). */
    if (code==0xC0000008 /* STATUS_INVALID_HANDLE */) return fatal_exception(info);
    return EXCEPTION_CONTINUE_SEARCH;
}
static LONG WINAPI unhandled_fault(EXCEPTION_POINTERS *info) { return fatal_exception(info); }
/* Guest code reads its TCB with `mov rax, gs:[0]` (link_*.py rewrote fs:[0]); on Windows
 * the displacement becomes the TEB TLS slot that holds the guest TCB (runtime_thread.c). */
uint32_t runtime_thread_tcb_offset(void);
static uint64_t patch_tcb_loads(const Segment *segments, uint64_t count) {
    static const unsigned char load[]={0x65,0x48,0x8b,0x04,0x25,0,0,0,0};
    uint32_t displacement=runtime_thread_tcb_offset();
    uint64_t patched=0;
    for (uint64_t s=0;s<count;++s) {
        if (!(segments[s].flags&1) || segments[s].size<sizeof(load)) continue;
        unsigned char *at=image+segments[s].address, *end=at+segments[s].size-sizeof(load);
        for (; at<=end; ++at)
            if (at[0]==0x65 && !memcmp(at,load,sizeof(load))) { memcpy(at+5,&displacement,4); ++patched; at+=sizeof(load)-1; }
    }
    return patched;
}
#endif
#ifndef _WIN32
/* ucontext gregs of IsaRegs.gpr (x86 numbering). */
static const int isa_gregs[16]={REG_RAX,REG_RCX,REG_RDX,REG_RBX,REG_RSP,REG_RBP,REG_RSI,REG_RDI,
                                REG_R8,REG_R9,REG_R10,REG_R11,REG_R12,REG_R13,REG_R14,REG_R15};
static void fault(int sig, siginfo_t *info, void *context) {
    if (sig == SIGTRAP && isa_table) {
        /* An int3 ISA site (RIP is past the CC byte); any other trap ends in the report below. */
        greg_t *g = ((ucontext_t *)context)->uc_mcontext.gregs;
        IsaRegs regs;
        uintptr_t rip;
        for (int i = 0; i < 16; ++i) regs.gpr[i] = (uint64_t)g[isa_gregs[i]];
        regs.rflags = (uint64_t)g[REG_EFL];
        if (isa_rewrite_trap(isa_table, (uintptr_t)g[REG_RIP] - 1, &regs, &rip)) {
            for (int i = 0; i < 16; ++i) g[isa_gregs[i]] = (greg_t)regs.gpr[i];
            g[REG_EFL] = (greg_t)regs.rflags;
            g[REG_RIP] = (greg_t)rip;
            return;
        }
    }
    /* GPU page tracking (write-protected guest pages) is resolved first. */
    if (gpu_enabled && sig == SIGSEGV && spartanportgpu_handle_fault(context, info->si_addr)) return;
    /* A speculative guest memory read (runtime_memory.c) failed: resume its recovery point. */
    if ((sig == SIGSEGV || sig == SIGBUS) && runtime_fault_recover) {
        sigjmp_buf *recover = runtime_fault_recover;
        runtime_fault_recover = NULL;
        sigset_t unblock;
        sigemptyset(&unblock);
        sigaddset(&unblock, sig);
        pthread_sigmask(SIG_UNBLOCK, &unblock, NULL);
        siglongjmp(*recover, 1);
    }
    /* The process is terminating: dladdr/snprintf are acceptable here. */
    ucontext_t *uc = context;
    uintptr_t rip = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    char line[512];
    Dl_info where;
    int site = isa_table ? isa_rewrite_site_of_stub(isa_table, rip) : -1;
    char emulating[64] = "";
    if (site >= 0)
        snprintf(emulating, sizeof(emulating), " While emulating site 0x%" PRIx64 " (%s)",
                 isa_table->sites[site].offset, isa_kind_name(isa_table->sites[site].kind));
    if (site >= 0 || rip - (uintptr_t)image < 0x10000000)
        snprintf(line, sizeof(line), "Guest fault (signal %d) at guest offset 0x%lx, address %p%s\n",
                 sig, (unsigned long)(rip - (uintptr_t)image), info->si_addr, emulating);
    else if (dladdr((void *)rip, &where) && where.dli_fname)
        snprintf(line, sizeof(line), "Host fault (signal %d) in %s+0x%lx (%s), address %p\n", sig, where.dli_fname,
                 (unsigned long)(rip - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?", info->si_addr);
    else
        snprintf(line, sizeof(line), "Fault (signal %d) at RIP %p, address %p\n", sig, (void *)rip, info->si_addr);
    { ssize_t written_=write(2, line, strlen(line)); (void)written_; }
    if (gpu_enabled) spartanportgpu_dump_guest_writes(context);
    /* Host call chain (frames with unwind info; guest frames end it). */
    void *frames[32];
    int depth = backtrace(frames, 32);
    for (int i = 2; i < depth; ++i) {
        if (dladdr(frames[i], &where) && where.dli_fname)
            snprintf(line, sizeof(line), "  #%d %s+0x%lx (%s)\n", i, where.dli_fname,
                     (unsigned long)((uintptr_t)frames[i] - (uintptr_t)where.dli_fbase), where.dli_sname ? where.dli_sname : "?");
        else
            snprintf(line, sizeof(line), "  #%d %p\n", i, frames[i]);
        ssize_t written_=write(2, line, strlen(line)); (void)written_;
    }
    if (isa_table) { isa_rewrite_report(isa_table, stderr); fflush(stderr); }
    _exit(128 + sig);
}
#endif
#ifndef _WIN32
/* Watchdog: dump RIP and the rbp frame chain of every thread (guest offsets
 * when inside the image). Reads use process_vm_readv so bad frames cannot fault. */
static uintptr_t exe_base;
static void write_hex(char *out, uint64_t v) {
    const char digits[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = digits[(v >> (60 - i * 4)) & 15];
}
static void dump_frames(ucontext_t *uc) {
    char line[] = "  tid=0000000000000000 rip=0000000000000000 image-relative=0000000000000000 host-relative=0000000000000000\n";
    uintptr_t rip=(uintptr_t)uc->uc_mcontext.gregs[REG_RIP], rbp=(uintptr_t)uc->uc_mcontext.gregs[REG_RBP];
    uint64_t tid=(uint64_t)gettid();
    /* First argument register: the lock address when a thread waits on a futex. */
    char arg[]="  tid=0000000000000000 rdi=0000000000000000\n";
    write_hex(arg+6,tid); write_hex(arg+27,(uint64_t)uc->uc_mcontext.gregs[REG_RDI]);
    { ssize_t written_=write(2,arg,sizeof(arg)-1); (void)written_; }
    for (int depth=0; depth<24; ++depth) {
        write_hex(line+6,tid); write_hex(line+27,rip); write_hex(line+59,rip-(uintptr_t)image); write_hex(line+90,rip-exe_base);
        { ssize_t written_=write(2,line,sizeof(line)-1); (void)written_; }
        uintptr_t frame[2];
        struct iovec local={frame,sizeof(frame)}, remote={(void *)rbp,sizeof(frame)};
        if (!rbp || process_vm_readv(getpid(),&local,1,&remote,1,0)!=(ssize_t)sizeof(frame)) break;
        if (frame[0]<=rbp) break;
        rbp=frame[0]; rip=frame[1];
    }
}
static void thread_dump(int sig, siginfo_t *info, void *context) { (void)sig; (void)info; dump_frames(context); }
static void watchdog(int sig, siginfo_t *info, void *context) {
    (void)info;
    const char head[]="STOP: watchdog timeout; thread stacks:\n";
    { ssize_t written_=write(2,head,sizeof(head)-1); (void)written_; }
    dump_frames(context);
    int dir=open("/proc/self/task",O_RDONLY|O_DIRECTORY);
    char buffer[4096];
    long n;
    pid_t self=gettid();
    while (dir>=0 && (n=syscall(SYS_getdents64,dir,buffer,sizeof(buffer)))>0)
        for (long at=0; at<n;) {
            struct { uint64_t ino; int64_t off; unsigned short reclen; unsigned char type; char name[]; } *d=(void *)(buffer+at);
            pid_t tid=(pid_t)strtol(d->name,NULL,10);
            if (tid>0 && tid!=self) { syscall(SYS_tgkill,getpid(),tid,SIGUSR2); usleep(20000); }
            at+=d->reclen;
        }
    usleep(100000);
    _exit(128 + sig);
}
#endif
/* param.sfo lookup: string or integer value of key, 0 when absent. */
static int sfo_value(const char *path, const char *key, char *text, size_t text_size, uint32_t *number) {
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    unsigned char data[65536];
    size_t n=fread(data,1,sizeof(data),f); fclose(f);
    if (n<20 || memcmp(data,"\0PSF",4)) return 0;
    uint32_t keys, values, count;
    memcpy(&keys,data+8,4); memcpy(&values,data+12,4); memcpy(&count,data+16,4);
    for (uint32_t i=0;i<count && 20+i*16+16<=n;++i) {
        const unsigned char *e=data+20+i*16;
        uint16_t key_offset, format; uint32_t length, offset;
        memcpy(&key_offset,e,2); memcpy(&format,e+2,2); memcpy(&length,e+4,4); memcpy(&offset,e+12,4);
        if (keys+key_offset>=n || values+offset+length>n || strcmp((const char *)data+keys+key_offset,key)) continue;
        if (format==0x0404 && number && length>=4) { memcpy(number,data+values+offset,4); return 1; }
        if (text && text_size) {
            size_t copy=length<text_size-1 ? length : text_size-1;
            memcpy(text,data+values+offset,copy); text[copy]=0;
        }
        return 1;
    }
    return 0;
}
static int mapped(Segment *segments, uint64_t count, uint64_t address, uint64_t bytes) {
    for (uint64_t i = 0; i < count; ++i)
        if (address >= segments[i].address && bytes <= segments[i].size &&
            address - segments[i].address <= segments[i].size - bytes) return 1;
    return 0;
}
extern ABI float spartanport_orbs_gain(void *player, float requested);
extern void spartanport_orbs_status(int supported);
extern uintptr_t spartanport_cheat_flag(unsigned id);
extern uintptr_t spartanport_actor_slots_address(void);
extern void spartanport_actor_status(int supported);
extern void spartanport_cheat_status(unsigned id);
extern uintptr_t spartanport_damage_multiplier(int taken);
extern uintptr_t spartanport_orb_pickup_multiplier(unsigned kind);
extern void spartanport_stat_multipliers_status(int damage, int orb_pickup);
extern uintptr_t spartanport_fov_world(void);
extern void spartanport_fov_status(int ready, float shape);
extern uintptr_t spartanport_hud_camera(void);
extern uintptr_t spartanport_qte_state_address(void);
extern void spartanport_qte_status(int supported);
extern uintptr_t spartanport_auto_qte_flag(void);
extern uintptr_t spartanport_camera_state_address(void);
extern int spartanport_camera_configure(void);
void spartanport_camera_set_scenery(uintptr_t step, uintptr_t files, uintptr_t find);
__attribute__((sysv_abi)) void spartanport_camera_scenery(void);
int spartanport_new_game_install(uintptr_t set, uintptr_t player, uintptr_t playing);
int spartanport_new_game_choose(int kind);
int spartanport_new_game_language(void);
uintptr_t spartanport_new_game_damage(int taken, uintptr_t user);
extern ABI void spartanport_camera_apply(unsigned char *render_view, uint64_t caller);
extern void spartanport_camera_set_view_global(uintptr_t address);
extern void spartanport_camera_set_image(uintptr_t image, uint64_t size);
extern void spartanport_camera_set_player_global(uintptr_t address);
void spartanport_camera_set_kratos(uintptr_t global);
extern void spartanport_camera_set_control(uintptr_t locked, uintptr_t state);
void spartanport_camera_set_menus(const uintptr_t menus[3]);
extern void spartanport_camera_set_targets(uintptr_t global);
extern void spartanport_camera_set_ray(uintptr_t function, uintptr_t filter, uintptr_t hit);
extern void spartanport_camera_status(int supported);
extern void spartanport_health_configure(uintptr_t image, uintptr_t strike, int combo, int names, int limits);
extern ABI void spartanport_health_hit(uint64_t body, uint64_t frame);
extern ABI void spartanport_camera_node_written(unsigned char *node, const unsigned char *manager);
extern uintptr_t spartanport_switch_state_address(void);
extern void spartanport_switch_status(int supported);
extern ABI int spartanport_switch_input(const unsigned char *branch, uintptr_t caller);
extern ABI const unsigned char *spartanport_switch_queue(const unsigned char *branch);

/* The hooks below find their sites by signature (src/signature.h), so they work in any region
 * and version of the game whose code matches; a site that is not found leaves its feature off. */
static void find_save_preview(Segment *segments, uint64_t count, uint64_t size) {
    const SpartanSignature site={
        "4c 8d 3d ?? ?? ?? ?? 48 8d 35 ?? ?? ?? ?? 48 8d 15 ?? ?? ?? ?? 31 c0 44 89 e9 4c 89 ff e8 ?? ?? ?? ??",0};
    runtime_savedata_preview_path(NULL);
    uint64_t at=spartanport_signature_find(image,size,&site);
    if (at==UINT64_MAX || !mapped(segments,count,at,33)) return;
    const char *expected[]={NULL,"%sSAVEDATA/SAVEPT%02u.PNG","/app0/EXEC/ICONS/"};
    uint64_t target[3];
    for (unsigned i=0;i<3;++i) {
        int32_t relative; memcpy(&relative,image+at+i*7+3,4);
        int64_t offset=(int64_t)at+(i+1)*7+relative;
        size_t length=i ? strlen(expected[i])+1 : 128;
        if (offset<0 || !mapped(segments,count,(uint64_t)offset,length)) return;
        target[i]=(uint64_t)offset;
        if (i && memcmp(image+target[i],expected[i],length)) return;
    }
    int writable=0;
    for (uint64_t i=0;i<count;++i)
        if ((segments[i].flags&2) && target[0]>=segments[i].address &&
            target[0]-segments[i].address<segments[i].size &&
            128<=segments[i].size-(target[0]-segments[i].address)) writable=1;
    if (!writable) return;
    runtime_savedata_preview_path((const char *)image+target[0]);
    puts("Save preview: pending manual-save image located");
}
static void install_cheats(Segment *segments, uint64_t count, uint64_t size) {
    const char *names[] = {"health", "magic", "item meter", "Rage of Sparta", "red orbs",
                           "Very Hard unlock", "infinite double jumps"};
    uint64_t at[SPARTAN_CHEAT_HOOK_COUNT];
    for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i)
        at[i] = spartanport_signature_find(image, size, &spartanport_cheat_hooks[i].site);
    for (unsigned id = 0; id < SPARTAN_CHEAT_COUNT; ++id) {
        int valid = 1;
        for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
            const SpartanCheatHook *hook = &spartanport_cheat_hooks[i];
            if (hook->id != id) continue;
            if (at[i] == UINT64_MAX || !mapped(segments, count, at[i], hook->length) ||
                !spartanport_cheat_signature_match(hook, image + at[i], size - at[i])) valid = 0;
        }
        if (!valid) {
            printf("Cheats: %s unavailable (code not found in this eboot.bin)\n", names[id]);
            continue;
        }
        unsigned char *stubs = allocate(page_size);
        int32_t relative[SPARTAN_CHEAT_HOOK_COUNT] = {0};
        for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
            const SpartanCheatHook *hook = &spartanport_cheat_hooks[i];
            if (hook->id != id) continue;
            unsigned char *stub = stubs + i * 256;
            int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at[i] + 5);
            if (delta < INT32_MIN || delta > INT32_MAX) { valid = 0; break; }
            relative[i] = (int32_t)delta;
            spartanport_cheat_build_stub(stub, hook, spartanport_cheat_flag(id),
                                 (uintptr_t)(image + at[i] + hook->length));
        }
        if (!valid) {
            printf("Cheats: %s unavailable (hook outside relative-jump range)\n", names[id]);
            continue;
        }
        protect(stubs, page_size, 5);
        for (unsigned i = 0; i < SPARTAN_CHEAT_HOOK_COUNT; ++i) {
            const SpartanCheatHook *hook = &spartanport_cheat_hooks[i];
            if (hook->id != id) continue;
            image[at[i]] = 0xe9;
            memcpy(image + at[i] + 1, &relative[i], 4);
            memset(image + at[i] + 5, 0x90, hook->length - 5);
        }
        spartanport_cheat_status(id);
        printf("Cheats: %s ready (live toggle, initially disabled unless saved)\n", names[id]);
    }
}

/* The engine's frame rate setter, called once at start-up with 59.94 (the frame rate patches
 * change that constant): it stores the maximum frame rate as a float and rounded, and the frame
 * timing reads both every frame. Writing them changes the engine rate live (SyncEngineFps). */
extern void spartanport_engine_fps_globals(uintptr_t fps, uintptr_t rounded);
static const SpartanSignature engine_fps_setter={
    "48 8d 05 ?? ?? ?? ?? c5 fa 11 00 c5 fa 58 0d ?? ?? ?? ?? c5 fa 2c c1 48 8d 0d ?? ?? ?? ?? 89 01",0};
static uint64_t engine_fps_at, engine_rounded_at; /* image offsets; 0: not found */
/* Before the image is protected: the search reads the gaps between segments too. */
static void find_engine_fps(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at=spartanport_signature_find(image,size,&engine_fps_setter);
    if (at==UINT64_MAX) {
        puts("Engine FPS: live frame rate unavailable (code not found in this eboot.bin)");
        return;
    }
    int32_t fps_displacement, rounded_displacement;
    memcpy(&fps_displacement,image+at+3,4);      /* lea rax, [rip+fps] */
    memcpy(&rounded_displacement,image+at+26,4); /* lea rcx, [rip+rounded] */
    const uint64_t fps=(uint64_t)((int64_t)at+7+fps_displacement);
    const uint64_t rounded=(uint64_t)((int64_t)at+30+rounded_displacement);
    if (!mapped(segments,count,fps,4) || !mapped(segments,count,rounded,4)) {
        puts("Engine FPS: live frame rate unavailable (globals outside the image)");
        return;
    }
    engine_fps_at=fps;
    engine_rounded_at=rounded;
}
/* After it: the present thread reads the globals every vblank, and the image is not
 * accessible between the two protect passes. */
static void publish_engine_fps(void) {
    if (!engine_fps_at) return;
    spartanport_engine_fps_globals((uintptr_t)(image+engine_fps_at),(uintptr_t)(image+engine_rounded_at));
    puts("Engine FPS: live frame rate ready (menu, R3 + R1 / L1 or F9 + Right / Left)");
}

/* The upgrade menu's open flag (src/graphics_hook.h): Texture Quality skips its LOD bias while it
 * is set (texture_cache.cpp), so the red orb medallion stays sharp. */
extern void spartanport_power_up_menu_global(uintptr_t flag);
static uint64_t power_up_menu_at; /* image offset; 0: not found */
/* inShell, inPauseMenu, inPowerUpMenu (image offsets; 0: not found): bloom stays on while a menu
 * is open (install_graphics). */
static uint64_t menu_flags_at[3];
/* Before the image is protected, like find_engine_fps. */
static void find_power_up_menu(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at=spartanport_signature_find(image,size,&spartanport_power_up_menu_site);
    if (at==UINT64_MAX) {
        puts("Texture Quality: upgrade menu exception unavailable (code not found in this eboot.bin)");
        return;
    }
    for (unsigned m=0;m<3;++m) {
        const uint64_t flag=spartanport_rip_target(image,at+m*(SPARTAN_POWER_UP_MENU_LEA/2));
        if (mapped(segments,count,flag,4)) menu_flags_at[m]=flag;
    }
    if (!menu_flags_at[2]) {
        puts("Texture Quality: upgrade menu exception unavailable (global outside the image)");
        return;
    }
    power_up_menu_at=menu_flags_at[2];
}
static void publish_power_up_menu(void) {
    if (!power_up_menu_at) return;
    spartanport_power_up_menu_global((uintptr_t)(image+power_up_menu_at));
    puts("Texture Quality: upgrade menu keeps full detail");
}

/* Damage hook for the enemy health bar (src/actor_hook.h). Always
 * installed when the code matches: it only records values; the overlay decides what to show. */
static void install_actor_watch(Segment *segments, uint64_t count, uint64_t size, uint64_t frame_at) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_actor_site);
    if (at == UINT64_MAX || !mapped(segments, count, at, SPARTAN_ACTOR_HOOK_LENGTH) ||
        !spartanport_actor_signature_match(image + at, size - at)) {
        printf("Health display: unavailable (code not found in this eboot.bin)\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) {
        printf("Health display: unavailable (hook outside relative-jump range)\n");
        return;
    }
    /* The damage numbers (src/health_hook.h) also need the routine's frame and to know a weapon's blow. */
    const int frame = frame_at == at;
    const uint64_t strike = spartanport_signature_find(image, size, &spartanport_strike_return_site);
    const uint64_t entry = spartanport_signature_find(image, size, &spartanport_strike_entry_site);
    const int blows = strike != UINT64_MAX && entry < strike && strike - entry < SPARTAN_STRIKE_REACH;
    const int combo = spartanport_signature_find(image, size, &spartanport_combo_site) != UINT64_MAX;
    if (!frame || !blows) printf("Damage numbers: unavailable (code not found in this eboot.bin)\n");
    else if (!combo) printf("Damage numbers: no combo total (code not found in this eboot.bin)\n");
    const int names = spartanport_signature_find(image, size, &spartanport_creature_name_site) != UINT64_MAX;
    if (!names) printf("Health display: no enemy names, no boss bar (code not found in this eboot.bin)\n");
    const uint64_t limits = spartanport_signature_find(image, size, &spartanport_limits_site);
    const int marks = limits != UINT64_MAX &&
                      spartanport_signature_find(image, size, &spartanport_limits_loop_site) == limits + SPARTAN_LIMITS_LOOP;
    if (!marks) printf("Health display: no event marks on the bars (code not found in this eboot.bin)\n");
    spartanport_health_configure((uintptr_t)image, blows ? (uintptr_t)(image + strike) : 0, combo, names, marks);
    spartanportgpu_health_status(frame && blows);
    spartanport_actor_build_stub(stub, spartanport_actor_slots_address(), frame ? (uintptr_t)spartanport_health_hit : 0,
                                 (uintptr_t)(image + at + SPARTAN_ACTOR_HOOK_LENGTH));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, SPARTAN_ACTOR_HOOK_LENGTH - 5);
    spartanport_actor_status(1);
    printf("Health display: damage hook ready (enemy health bar in the menu)\n");
}

/* Kratos' object (src/player_hook.h), for the Cronos blade pull cap in runtime_pad.c. */
static void install_player_hook(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_player_site);
    if (at == UINT64_MAX || !mapped(segments, count, at, SPARTAN_PLAYER_HOOK_LENGTH) ||
        !spartanport_player_match(image + at, size - at)) {
        printf("Player hook: unavailable (code not found in this eboot.bin)\n");
        return;
    }
    int32_t displacement;
    memcpy(&displacement, image + at + 3, 4);
    const int64_t rate = (int64_t)at + SPARTAN_PLAYER_HOOK_LENGTH + displacement;
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (rate < 0 || !mapped(segments, count, (uint64_t)rate, 4) || delta < INT32_MIN || delta > INT32_MAX) {
        printf("Player hook: unavailable (operand or hook outside range)\n");
        return;
    }
    spartanport_player_stub(stub, (uintptr_t)&runtime_player_object, (uintptr_t)(image + rate),
                            (uintptr_t)(image + at + SPARTAN_PLAYER_HOOK_LENGTH));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, SPARTAN_PLAYER_HOOK_LENGTH - 5);
    printf("Player hook: ready at image+0x%" PRIx64 "\n", at);
}

/* Wall seam fix (src/ledge_hook.h): present only when the launcher's "Wall Seam Fix" patch swapped
 * 31 c9 for 33 c9 after the ledge ray call. */
static _Alignas(64) SpartanLedgeCache ledge_cache;
static void install_wall_seam_fix(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t seam = spartanport_signature_find(image, size, &spartanport_ledge_site);
    if (seam == UINT64_MAX) return;
    int32_t call, lea;
    memcpy(&call, image + seam + 1, 4);
    memcpy(&lea, image + seam + 18, 4);
    const int64_t callee = (int64_t)seam + 5 + call, result = (int64_t)seam + 22 + lea;
    unsigned char *stub = allocate(page_size);
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + seam + 5);
    if (callee < 0 || result < 0 || !mapped(segments, count, (uint64_t)callee, 1) ||
        !mapped(segments, count, (uint64_t)result, SPARTAN_LEDGE_RESULT_WORDS * 4) ||
        delta < INT32_MIN || delta > INT32_MAX) {
        puts("Wall seam fix: skipped (call, result or hook outside range)");
        return;
    }
    ledge_cache.result = (uintptr_t)(image + result);
    spartanport_ledge_stub(stub, (uintptr_t)&ledge_cache, (uintptr_t)spartanport_ledge_ray,
                           (uintptr_t)(image + callee), (uintptr_t)(image + seam + 5));
    protect(stub, page_size, 5);
    const int32_t relative = (int32_t)delta;
    image[seam] = 0xe9;
    memcpy(image + seam + 1, &relative, 4);
    printf("Wall seam fix: ready at image+0x%" PRIx64 "\n", seam);
}

/* QTE prompts (src/qte_hook.h): a frame count in the prompt's update and an answer in its
 * rotation check, for the stick prompts in runtime_pad.c and Automatic QTE. Both or neither;
 * they do nothing until one of those answers a prompt. Returns 1 when installed. */
static int install_qte_hooks(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t sites[2] = {spartanport_signature_find(image, size, &spartanport_qte_update_site),
                               spartanport_signature_find(image, size, &spartanport_qte_rotation_site)};
    const unsigned char *originals[2] = {spartanport_qte_update_original, spartanport_qte_rotation_original};
    for (unsigned i = 0; i < 2; ++i) {
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], SPARTAN_QTE_BLOCK_NEXT) ||
            memcmp(image + sites[i], originals[i], SPARTAN_QTE_HOOK_LENGTH)) {
            printf("Stick prompts: unavailable (code not found in this eboot.bin)\n");
            return 0;
        }
    }
    const uint64_t block = spartanport_qte_block(image + sites[1], sites[1]);
    if (!mapped(segments, count, block, SPARTAN_QTE_TYPE_OFFSET + 2)) {
        printf("Stick prompts: unavailable (prompt state outside the image)\n");
        return 0;
    }
    unsigned char *stubs = allocate(page_size);
    int32_t relative[2];
    for (unsigned i = 0; i < 2; ++i) {
        const int64_t delta = (int64_t)(uintptr_t)(stubs + i * 128) - (int64_t)(uintptr_t)(image + sites[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Stick prompts: unavailable (hook outside relative-jump range)\n");
            return 0;
        }
        relative[i] = (int32_t)delta;
    }
    SpartanQteState *state = (SpartanQteState *)spartanport_qte_state_address();
    spartanport_qte_build_update_stub(stubs, (uintptr_t)&state->heartbeat,
                               (uintptr_t)(image + sites[0] + SPARTAN_QTE_HOOK_LENGTH));
    spartanport_qte_build_rotation_stub(stubs + 128, (uintptr_t)&state->pass, spartanport_auto_qte_flag(),
                                 (uintptr_t)(image + sites[1] + SPARTAN_QTE_HOOK_LENGTH));
    protect(stubs, page_size, 5);
    for (unsigned i = 0; i < 2; ++i) {
        image[sites[i]] = 0xe9;
        memcpy(image + sites[i] + 1, &relative[i], 4);
        memset(image + sites[i] + 5, 0x90, SPARTAN_QTE_HOOK_LENGTH - 5);
    }
    state->block = (uint64_t)(uintptr_t)(image + block);
    printf("Stick prompts: rotation prompt hooks ready\n");
    return 1;
}

/* Automatic QTE (src/qte_hook.h): the button check of timed prompts, the press query of repeated
 * presses, the held buttons of charged presses and the Circle struggle; rotations go through the
 * rotation stub above. Each site on its own: one that is not found leaves that kind to the player. */
enum { AUTO_QTE_SITES = 4 };
static void install_auto_qte_hooks(Segment *segments, uint64_t count, uint64_t size, int rotation) {
    const SpartanSignature *signatures[AUTO_QTE_SITES] = {&spartanport_qte_timed_site, &spartanport_qte_repeat_site,
                                                       &spartanport_qte_charged_site, &spartanport_qte_circle_site};
    const unsigned lengths[AUTO_QTE_SITES] = {SPARTAN_QTE_TIMED_LENGTH, 5, SPARTAN_QTE_CHARGED_LENGTH,
                                              SPARTAN_QTE_CIRCLE_LENGTH};
    const char *names[AUTO_QTE_SITES] = {"button", "repeated press", "held press", "Circle struggle"};
    const uintptr_t automatic = spartanport_auto_qte_flag();
    SpartanQteState *state = (SpartanQteState *)spartanport_qte_state_address();
    _Static_assert((int)AUTO_QTE_SITES == (int)SPARTAN_QTE_COUNTS, "one frame count per site");
    unsigned char *stubs = allocate(page_size);
    uint64_t sites[AUTO_QTE_SITES];
    int32_t relative[AUTO_QTE_SITES] = {0};
    int ready = 0;
    for (unsigned i = 0; i < AUTO_QTE_SITES; ++i) {
        sites[i] = spartanport_signature_find(image, size, signatures[i]);
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], lengths[i])) {
            printf("Automatic QTE: %s prompts unavailable (code not found in this eboot.bin)\n", names[i]);
            sites[i] = UINT64_MAX;
            continue;
        }
        unsigned char *stub = stubs + i * 128;
        const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + sites[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Automatic QTE: %s prompts unavailable (hook outside relative-jump range)\n", names[i]);
            sites[i] = UINT64_MAX;
            continue;
        }
        relative[i] = (int32_t)delta;
        const uintptr_t resume = (uintptr_t)(image + sites[i] + lengths[i]);
        /* The sites are in SPARTAN_QTE_COUNT_* order: each stub counts its kind's frames. */
        const uintptr_t frames = (uintptr_t)&state->kinds[i];
        if (i == 0) spartanport_qte_build_timed_stub(stub, frames, automatic, resume);
        else if (i == 1) spartanport_qte_build_repeat_stub(stub, frames, automatic,
                                                    (uintptr_t)(image + spartanport_qte_call_target(image + sites[i], sites[i])));
        else if (i == 2) spartanport_qte_build_charged_stub(stub, frames, automatic, resume);
        else spartanport_qte_build_circle_stub(stub, frames, automatic, resume,
                                        (uintptr_t)(image + sites[i] + SPARTAN_QTE_CIRCLE_SKIP));
    }
    protect(stubs, page_size, 5);
    for (unsigned i = 0; i < AUTO_QTE_SITES; ++i) {
        if (sites[i] == UINT64_MAX) continue;
        image[sites[i]] = i == 1 ? 0xe8 : 0xe9;  /* the repeat site stays a call */
        memcpy(image + sites[i] + 1, &relative[i], 4);
        memset(image + sites[i] + 5, 0x90, lengths[i] - 5);
        ++ready;
    }
    if (!ready && !rotation) return;
    spartanport_qte_status(1);
    printf("Automatic QTE: ready for %d of %d prompt kinds (menu, Game)\n", ready + rotation, AUTO_QTE_SITES + 1);
}

/* Switch attacks (src/switch_hook.h): L1 + a d-pad direction and L1 + Cross take the branches to
 * the switch attacks. Installed only with SPARTAN_SWITCH_ATTACKS=1; all three or none. */
static void install_switch_hooks(Segment *segments, uint64_t count, uint64_t size) {
    const char *setting = getenv("SPARTAN_SWITCH_ATTACKS");
    if (!setting || strcmp(setting, "1")) return;
    uint64_t sites[SPARTAN_SWITCH_SITES];
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i) {
        const SpartanSwitchSite *site = &spartanport_switch_sites[i];
        sites[i] = spartanport_signature_find(image, size, &site->site);
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], site->length) ||
            memcmp(image + sites[i], site->original, site->length)) {
            printf("Switch attacks: unavailable (%s not found in this eboot.bin)\n", site->name);
            return;
        }
    }
    const uint64_t pass_at = spartanport_signature_find(image, size, &spartanport_switch_pass_site);
    const uint64_t caller = spartanport_signature_find(image, size, &spartanport_switch_caller_site);
    if (pass_at == UINT64_MAX || caller == UINT64_MAX || !mapped(segments, count, pass_at - 1, 5)) {
        printf("Switch attacks: unavailable (input check not found in this eboot.bin)\n");
        return;
    }
    int32_t pass_rel;
    memcpy(&pass_rel, image + pass_at, 4);
    const uint64_t pass = pass_at + 4 + (int64_t)pass_rel;
    const size_t stub_size = round_page(SPARTAN_SWITCH_SITES * SPARTAN_SWITCH_SLOT);
    unsigned char *stubs = allocate(stub_size);
    int32_t relative[SPARTAN_SWITCH_SITES];
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i) {
        const int64_t delta = (int64_t)(uintptr_t)(stubs + i * SPARTAN_SWITCH_SLOT) -
                              (int64_t)(uintptr_t)(image + sites[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Switch attacks: unavailable (hook outside relative-jump range)\n");
            return;
        }
        relative[i] = (int32_t)delta;
    }
    ((SpartanSwitchState *)spartanport_switch_state_address())->caller = (uint64_t)(uintptr_t)(image + caller);
    const uintptr_t calls[SPARTAN_SWITCH_SITES] = {(uintptr_t)&spartanport_switch_input, (uintptr_t)&spartanport_switch_queue, 0};
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i)
        spartanport_switch_build_stub(stubs + i * SPARTAN_SWITCH_SLOT, &spartanport_switch_sites[i], spartanport_switch_state_address(),
                               calls[i], (uintptr_t)(image + pass),
                               (uintptr_t)(image + sites[i] + spartanport_switch_sites[i].length));
    protect(stubs, stub_size, 5);
    for (unsigned i = 0; i < SPARTAN_SWITCH_SITES; ++i) {
        image[sites[i]] = 0xe9;
        memcpy(image + sites[i] + 1, &relative[i], 4);
        memset(image + sites[i] + 5, 0x90, spartanport_switch_sites[i].length - 5);
    }
    spartanport_switch_status(1);
    printf("Switch attacks: hooks ready (input check 0x%llx, input queue 0x%llx, d-pad select 0x%llx)\n",
           (unsigned long long)sites[0], (unsigned long long)sites[1], (unsigned long long)sites[2]);
}

static void install_orb_multiplier(Segment *segments, uint64_t count, uint64_t size) {
    uint64_t calls[3];
    const uint64_t setter_at = spartanport_orb_find(image, size, calls);
    if (setter_at == UINT64_MAX) {
        printf("Red orbs: multiplier unavailable (code not found in this eboot.bin)\n");
        return;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (!mapped(segments, count, calls[i], 5)) return;
    }
    /* SysV call sites: preserve the receiver across the helper, then tail-call the original
     * setter. Its cap and upgrade notifications remain in the game's own code. */
    unsigned char *stub = allocate(page_size);
    uintptr_t helper = (uintptr_t)spartanport_orbs_gain, setter = (uintptr_t)(image + setter_at);
    unsigned char code[26];
    spartanport_orb_build_stub(code, helper, setter);
    int32_t displacements[3];
    for (unsigned i = 0; i < 3; ++i) {
        int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + calls[i] + 5);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            printf("Red orbs: multiplier unavailable (hook outside relative-call range)\n");
            return;
        }
        displacements[i] = (int32_t)delta;
    }
    memcpy(stub, code, sizeof(code));
    protect(stub, page_size, 5);
    for (unsigned i = 0; i < 3; ++i)
        memcpy(image + calls[i] + 1, &displacements[i], 4);
    spartanport_orbs_status(1);
    printf("Red orbs: live multiplier ready (3 validated gain paths, 0.1x to 100x)\n");
}
/* Writes a jump from image+at to `stub`; the rest of the replaced bytes become nops (the stub
 * replays them). 0 when the stub is out of relative-jump range. */
static int install_jump(uint64_t at, unsigned length, unsigned char *stub) {
    const int64_t delta = (int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5);
    if (delta < INT32_MIN || delta > INT32_MAX) return 0;
    const int32_t relative = (int32_t)delta;
    image[at] = 0xe9;
    memcpy(image + at + 1, &relative, 4);
    memset(image + at + 5, 0x90, length - 5);
    return 1;
}

/* Load crash fix (src/draw_block_hook.h): the engine's two parameter loops run inside the table's bounds. */
static void install_draw_block_fix(Segment *segments, uint64_t count, uint64_t size) {
    unsigned char *stubs = allocate(page_size);
    uint64_t sites[SPARTAN_DRAW_BLOCK_SITES];
    for (unsigned i = 0; i < SPARTAN_DRAW_BLOCK_SITES; ++i) {
        const SpartanDrawBlockHook *hook = &spartanport_draw_block_hooks[i];
        sites[i] = spartanport_signature_find(image, size, &hook->site);
        if (sites[i] == UINT64_MAX) continue;
        if (!mapped(segments, count, sites[i], hook->resume)) { sites[i] = UINT64_MAX; continue; }
        spartanport_draw_block_stub(stubs + i * SPARTAN_DRAW_BLOCK_STUB_SIZE, hook, (uintptr_t)spartanport_draw_block,
                                    (uintptr_t)(image + sites[i] + hook->resume));
    }
    protect(stubs, page_size, 5);
    unsigned ready = 0;
    for (unsigned i = 0; i < SPARTAN_DRAW_BLOCK_SITES; ++i)
        ready += sites[i] != UINT64_MAX && install_jump(sites[i], spartanport_draw_block_hooks[i].length,
                                                        stubs + i * SPARTAN_DRAW_BLOCK_STUB_SIZE);
    printf("Load crash fix: %u of %u sites ready\n", ready, (unsigned)SPARTAN_DRAW_BLOCK_SITES);
}

/* Cloth above 120 FPS (src/cloth_hook.h). */
static SpartanClothSolver cloth_solver;
static const float *cloth_frame; /* the engine's time step, in seconds */
static __attribute__((sysv_abi)) void cloth_job(unsigned char *const *job) {
    static _Thread_local float saved[SPARTAN_CLOTH_MOST * 8]; /* 32 KB: not on the game's worker stacks */
    float seconds;
    memcpy(&seconds, job + 1, 4);
    spartanport_cloth_run(*job, seconds, *cloth_frame, saved, cloth_solver);
}
static void install_cloth_steps(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_cloth_job_site);
    const uint64_t frame_at = spartanport_signature_find(image, size, &spartanport_cloth_frame_site);
    if (at == UINT64_MAX || frame_at == UINT64_MAX) {
        puts("Cloth steps: unavailable (code not found in this eboot.bin)");
        return;
    }
    int32_t call;
    memcpy(&call, image + at + SPARTAN_CLOTH_JOB_CALL + 1, 4);
    const int64_t solver = (int64_t)at + SPARTAN_CLOTH_JOB_CALL + 5 + call;
    const uint64_t frame = spartanport_rip_target(image, frame_at + SPARTAN_CLOTH_FRAME_LEA);
    unsigned char *stub = allocate(page_size);
    spartanport_cloth_stub(stub, (uintptr_t)cloth_job);
    protect(stub, page_size, 5);
    if (solver < 0 || !mapped(segments, count, (uint64_t)solver, 1) || !mapped(segments, count, frame, 4) ||
        !install_jump(at, SPARTAN_CLOTH_JOB_LENGTH, stub)) {
        puts("Cloth steps: unavailable (call, time step or hook outside range)");
        return;
    }
    cloth_solver = (SpartanClothSolver)(uintptr_t)(image + solver);
    cloth_frame = (const float *)(image + frame);
    printf("Cloth steps: ready at image+0x%" PRIx64 " (steps of 1/100 s above 120 FPS)\n", at);
}

/* New Game+ (src/new_game_hook.h). It runs from the scenery hook, so only with that one in place, and
 * before the multipliers, which it scales. */
static void install_new_game(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t set = spartanport_signature_find(image, size, &spartanport_new_game_set_site);
    const uint64_t player = set == UINT64_MAX ? 0 : spartanport_new_game_player_at(image, size, set);
    if (player && mapped(segments, count, player, 8)) spartanport_camera_set_kratos((uintptr_t)(image + player));
    const uint64_t saved = spartanport_signature_find(image, size, &spartanport_new_game_difficulty_site);
    int32_t relative = 0;
    if (saved != UINT64_MAX) memcpy(&relative, image + saved + 3, sizeof(relative));
    const uint64_t playing = saved == UINT64_MAX ? 0 : saved + 7 + (int64_t)relative;
    if (!player || !playing || !mapped(segments, count, player, 8) || !mapped(segments, count, playing, 1)) {
        printf("New Game+: unavailable (code not found in this eboot.bin)\n");
        return;
    }
    spartanport_new_game_install((uintptr_t)(image + set), (uintptr_t)(image + player),
                                 (uintptr_t)(image + playing));
}

/* Turned camera (src/scenery_hook.h): the scenery the game switches off behind its own camera stays on. */
static int install_scenery_hook(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_scenery_site);
    const uint64_t files = at == UINT64_MAX ? 0 : spartanport_scenery_list_at(image + at, at);
    const uint64_t search = spartanport_signature_find(image, size, &spartanport_scenery_find_site);
    const uint64_t find = search == UINT64_MAX ? 0 : spartanport_scenery_find_at(image + search, search);
    if (at == UINT64_MAX || search == UINT64_MAX || !mapped(segments, count, at, SPARTAN_SCENERY_HOOK_LENGTH) ||
        !mapped(segments, count, files, 8) || !mapped(segments, count, find, 16)) {
        printf("Free camera: scenery parts unavailable (code not found in this eboot.bin)\n");
        return 0;
    }
    unsigned char *stub = allocate(page_size);
    spartanport_scenery_build_stub(stub, image + at, (uintptr_t)spartanport_camera_scenery);
    protect(stub, page_size, 5);
    spartanport_camera_set_scenery((uintptr_t)(stub + 32), (uintptr_t)(image + files), (uintptr_t)(image + find));
    if (install_jump(at, SPARTAN_SCENERY_HOOK_LENGTH, stub)) return 1;
    printf("Free camera: scenery parts unavailable (hook outside relative-jump range)\n");
    return 0;
}

/* Free camera (src/camera_hook.h): the gameplay camera goes through the port when the controller
 * writes its node and when the view is built from it. Both or neither. Installed whenever the code
 * and Kratos match; it changes nothing until the state is enabled (SPARTAN_FREE_CAMERA, ..._DEBUG). */
static void install_camera_hook(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_camera_site);
    const uint64_t lea = spartanport_signature_find(image, size, &spartanport_camera_view_site);
    const uint64_t controller = spartanport_signature_find(image, size, &spartanport_camera_controller_site);
    if (at == UINT64_MAX || lea == UINT64_MAX || controller == UINT64_MAX ||
        !mapped(segments, count, at, SPARTAN_CAMERA_HOOK_LENGTH) ||
        !mapped(segments, count, lea, SPARTAN_CAMERA_GLOBAL_NEXT) ||
        !mapped(segments, count, controller, SPARTAN_CAMERA_CONTROLLER_LENGTH) ||
        !spartanport_camera_signature_match(image + at, size - at) ||
        !spartanport_camera_controller_match(image + controller, size - controller)) {
        printf("Free camera: unavailable (code not found in this eboot.bin)\n");
        return;
    }
    const uint64_t global = spartanport_camera_view_global(image + lea, lea);
    if (!mapped(segments, count, global, 8)) {
        printf("Free camera: unavailable (view global outside the image)\n");
        return;
    }
    /* Kratos (the camera's target node): the orbit's pivot, the floor and the walls' cast start from
     * him; without him the camera would turn around a point ahead of it. */
    const uint64_t player = spartanport_signature_find(image, size, &spartanport_camera_player_site);
    const uint64_t player_global = player != UINT64_MAX && mapped(segments, count, player, SPARTAN_CAMERA_GLOBAL_NEXT)
                                       ? spartanport_camera_view_global(image + player, player)
                                       : UINT64_MAX;
    if (player_global == UINT64_MAX || !mapped(segments, count, player_global, 8)) {
        printf("Free camera: unavailable (Kratos not found)\n");
        return;
    }
    const uint64_t counter = spartanport_camera_controller_counter(image + controller, controller);
    unsigned char *stub = allocate(page_size);
    spartanport_camera_build_stub(stub, (uintptr_t)spartanport_camera_apply,
                                  (uintptr_t)(image + at + SPARTAN_CAMERA_HOOK_LENGTH));
    spartanport_camera_build_controller_stub(stub + 128, (uintptr_t)spartanport_camera_node_written,
                                             (uintptr_t)(image + counter),
                                             (uintptr_t)(image + controller + SPARTAN_CAMERA_CONTROLLER_LENGTH));
    spartanport_camera_set_view_global((uintptr_t)(image + global));
    spartanport_camera_set_image((uintptr_t)image, size);
    spartanport_camera_set_player_global((uintptr_t)(image + player_global));
    const uint64_t lock = spartanport_signature_find(image, size, &spartanport_camera_lock_site);
    if (lock != UINT64_MAX && mapped(segments, count, lock, SPARTAN_CAMERA_LOCK_LENGTH)) {
        const uint64_t locked = spartanport_camera_view_global(image + lock, lock);
        const uint64_t state = spartanport_camera_view_global(image + lock + SPARTAN_CAMERA_LOCK_STATE_LEA,
                                                              lock + SPARTAN_CAMERA_LOCK_STATE_LEA);
        if (mapped(segments, count, locked, 4) && mapped(segments, count, state, 4))
            spartanport_camera_set_control((uintptr_t)(image + locked), (uintptr_t)(image + state));
    }
    uintptr_t menus[3] = {0};
    for (unsigned m = 0; m < 3; ++m)
        if (menu_flags_at[m]) menus[m] = (uintptr_t)(image + menu_flags_at[m]);
    spartanport_camera_set_menus(menus);
    const uint64_t target = spartanport_signature_find(image, size, &spartanport_target_site);
    if (target != UINT64_MAX) {
        const uint64_t table = spartanport_camera_view_global(image + target + SPARTAN_TARGET_LEA, target + SPARTAN_TARGET_LEA);
        if (mapped(segments, count, table, 8)) {
            spartanport_camera_set_targets((uintptr_t)(image + table));
            spartanportgpu_health_bars_status(1);
        }
    } else printf("Target lock: unavailable (code not found in this eboot.bin)\n");
    /* The level's raycast: the free camera stops short of walls with it (none: it goes through them,
     * still usable, as before the walls). */
    const uint64_t ray = spartanport_signature_find(image, size, &spartanport_camera_ray_site);
    int walls = 0;
    if (ray != UINT64_MAX && mapped(segments, count, ray, SPARTAN_CAMERA_RAY_FILTER_LEA + SPARTAN_CAMERA_RAY_LEA_LENGTH) &&
        spartanport_camera_ray_match(image + ray, size - ray)) {
        const uint64_t filter = spartanport_camera_ray_global(image + ray, ray, SPARTAN_CAMERA_RAY_FILTER_LEA);
        const uint64_t hit = spartanport_camera_ray_global(image + ray, ray, SPARTAN_CAMERA_RAY_RESULT_LEA);
        if (mapped(segments, count, filter, SPARTAN_CAMERA_RAY_FILTER_SIZE) &&
            mapped(segments, count, hit, SPARTAN_CAMERA_RAY_RESULT_SIZE)) {
            spartanport_camera_set_ray((uintptr_t)(image + ray), (uintptr_t)(image + filter), (uintptr_t)(image + hit));
            walls = 1;
        }
    }
    printf("Free camera: %s\n", walls ? "walls stop it (the level's raycast)" : "walls do not stop it (raycast not found)");
    protect(stub, page_size, 5);
    const int64_t reach[2] = {(int64_t)(uintptr_t)stub - (int64_t)(uintptr_t)(image + at + 5),
                              (int64_t)(uintptr_t)(stub + 128) - (int64_t)(uintptr_t)(image + controller + 5)};
    for (unsigned i = 0; i < 2; ++i) {
        if (reach[i] < INT32_MIN || reach[i] > INT32_MAX) {
            printf("Free camera: unavailable (hook outside relative-jump range)\n");
            return;
        }
    }
    install_jump(at, SPARTAN_CAMERA_HOOK_LENGTH, stub);
    install_jump(controller, SPARTAN_CAMERA_CONTROLLER_LENGTH, stub + 128);
    const int debug = spartanport_camera_configure();
    spartanport_camera_status(1);
    printf("Free camera: hook ready%s\n", debug ? " (debug offset from SPARTAN_FREE_CAMERA_DEBUG)" : "");
}

/* Damage dealt/taken and green/blue/gold orb multipliers (src/damage_hook.h, src/orb_hook.h):
 * the stubs read the menu's floats directly, so changes apply on the next hit or pickup. */
static void install_stat_multipliers(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t damage_at = spartanport_signature_find(image, size, &spartanport_damage_site);
    const uint64_t pickup_at = spartanport_signature_find(image, size, &spartanport_orb_pickup_site);
    int damage = damage_at != UINT64_MAX && mapped(segments, count, damage_at, SPARTAN_DAMAGE_HOOK_LENGTH) &&
                 spartanport_damage_signature_match(image + damage_at, size - damage_at);
    int pickup = pickup_at != UINT64_MAX && mapped(segments, count, pickup_at, SPARTAN_ORB_PICKUP_LENGTH) &&
                 spartanport_orb_pickup_signature_match(image + pickup_at, size - pickup_at);
    unsigned char *stubs = damage || pickup ? allocate(page_size) : NULL;
    if (damage) {
        spartanport_damage_build_stub(stubs, spartanport_new_game_damage(1, spartanport_damage_multiplier(1)),
                               spartanport_new_game_damage(0, spartanport_damage_multiplier(0)),
                               (uintptr_t)(image + damage_at + SPARTAN_DAMAGE_HOOK_LENGTH));
    }
    if (pickup) {
        spartanport_orb_pickup_build_stub(stubs + 256, spartanport_orb_pickup_multiplier(0), spartanport_orb_pickup_multiplier(1),
                                   spartanport_orb_pickup_multiplier(2),
                                   (uintptr_t)(image + pickup_at + SPARTAN_ORB_PICKUP_LENGTH));
    }
    if (stubs) protect(stubs, page_size, 5);
    damage = damage && install_jump(damage_at, SPARTAN_DAMAGE_HOOK_LENGTH, stubs);
    pickup = pickup && install_jump(pickup_at, SPARTAN_ORB_PICKUP_LENGTH, stubs + 256);
    spartanport_stat_multipliers_status(damage, pickup);
    printf("Multipliers: damage %s, green/blue/gold orbs %s\n", damage ? "ready" : "unavailable",
           pickup ? "ready" : "unavailable");
}
/* Live field of view (src/fov_hook.h): after the patches, so the aspect read back is the one the
 * resolution patch wrote, and a patch that still diverts the camera site keeps its own behaviour. */
static void install_fov_hook(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_fov_site);
    const uint64_t aspect_at = spartanport_signature_find(image, size, &spartanport_fov_aspect_site);
    float shape = 1.0f;
    if (aspect_at != UINT64_MAX && mapped(segments, count, aspect_at, 4)) {
        float aspect;
        memcpy(&aspect, image + aspect_at, 4);
        shape = spartanport_fov_shape(aspect);
    }
    int ready = at != UINT64_MAX && mapped(segments, count, at, SPARTAN_FOV_HOOK_LENGTH) &&
                spartanport_fov_signature_match(image + at, size - at);
    unsigned char *stub = ready ? allocate(page_size) : NULL;
    if (stub) {
        spartanport_fov_build_stub(stub, spartanport_fov_world(), (uintptr_t)(image + at + SPARTAN_FOV_HOOK_LENGTH));
        protect(stub, page_size, 5);
        ready = install_jump(at, SPARTAN_FOV_HOOK_LENGTH, stub);
    }
    spartanport_fov_status(ready, shape);
    if (ready) printf("FOV: live hook ready (picture k %.4f)\n", shape);
    else if (spartanport_signature_find(image, size, &spartanport_fov_patched_site) != UINT64_MAX)
        puts("FOV: live unavailable (camera site already patched)");
    else puts("FOV: live unavailable (code not found in this eboot.bin)");
}
/* F7 (src/hud_hook.h): hides the combat HUD's camera; the wide patches' cave 0 ends before the site. */
static void install_hud_hook(Segment *segments, uint64_t count, uint64_t size, uint32_t mark) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_hud_site);
    int ready = at != UINT64_MAX && mapped(segments, count, at, SPARTAN_HUD_HOOK_LENGTH) &&
                spartanport_hud_signature_match(image + at, size - at);
    unsigned char *stub = ready ? allocate(page_size) : NULL;
    if (stub) {
        spartanport_hud_build_stub(stub, spartanport_hud_camera(), spartanport_hud_table(image + at),
                                   (uintptr_t)(image + at + SPARTAN_HUD_HOOK_LENGTH), mark);
        protect(stub, page_size, 5);
        ready = install_jump(at, SPARTAN_HUD_HOOK_LENGTH, stub);
    }
    if (ready && mark != SPARTAN_HUD_MARK) printf("HUD: F7 hook ready (combat HUD camera, scaled, mark %#x)\n", mark);
    else puts(ready ? "HUD: F7 hook ready (combat HUD camera)" : "HUD: F7 unavailable (code not found in this eboot.bin)");
}
/* Options > Graphics (src/graphics_hook.h): bloom and motion blur, toggled live through bytes the
 * settings own. A site whose code does not match leaves its row "Unavailable". */
extern uintptr_t spartanport_graphics_flag(unsigned id);
extern void spartanport_graphics_status(unsigned id);
/* Draw funnels (src/draw_funnel_hook.h): with SPARTAN_DRAW_FUNNELS=1 each engine draw function
 * counts its calls, printed per frame with the frame stats. Diagnostic for the native renderer.
 * SPARTAN_DRAW_FUNNELS=skipmesh also returns from the mesh funnel at once: no mesh is drawn, so
 * the frame rate shows what removing their emulation could give at most (the picture is wrong). */
extern unsigned long long spartanport_draw_funnel_counts[SPARTAN_FUNNEL_COUNT];
static void install_draw_funnels(Segment *segments, uint64_t count, uint64_t size) {
    const char *on = getenv("SPARTAN_DRAW_FUNNELS");
    const int skip_mesh = on && !strcmp(on, "skipmesh");
    if (!on || (strcmp(on, "1") && !skip_mesh)) return;
    unsigned char *stubs = allocate(page_size);
    uint64_t sites[SPARTAN_FUNNEL_COUNT];
    for (unsigned i = 0; i < SPARTAN_FUNNEL_COUNT; ++i) {
        sites[i] = spartanport_signature_find(image, size, &spartanport_draw_funnel_sites[i]);
        const unsigned length = spartanport_draw_funnel_lengths[i];
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], length)) {
            printf("Draw funnels: %u not found\n", i);
            sites[i] = UINT64_MAX;
            continue;
        }
        spartanport_draw_funnel_build_stub(stubs + i * 64, (uintptr_t)&spartanport_draw_funnel_counts[i],
                                           image + sites[i], length, (uintptr_t)(image + sites[i] + length));
        if (skip_mesh && i == SPARTAN_FUNNEL_MESH) {
            static const unsigned char leave[] = {0xb8, 0xff, 0xff, 0xff, 0xff, 0xc3}; /* mov eax, -1; ret */
            memcpy(stubs + i * 64 + SPARTAN_FUNNEL_COUNT_PREFIX, leave, sizeof(leave)); /* after the counting increment */
        }
    }
    protect(stubs, page_size, 5);
    unsigned found = 0;
    for (unsigned i = 0; i < SPARTAN_FUNNEL_COUNT; ++i) {
        if (sites[i] == UINT64_MAX || !install_jump(sites[i], spartanport_draw_funnel_lengths[i], stubs + i * 64)) continue;
        ++found;
        if (sites[i] != spartanport_draw_funnel_reference[i]) {
            printf("Draw funnels: %u at 0x%llx (reference 0x%llx)\n", i, (unsigned long long)sites[i],
                   (unsigned long long)spartanport_draw_funnel_reference[i]);
        }
    }
    printf("Draw funnels: counting %u of %u\n", found, (unsigned)SPARTAN_FUNNEL_COUNT);
}

/* Marked ranges (src/native_mesh_hook.h): SPARTAN_NATIVE_MESH=1 wraps the mesh funnel and the
 * rectangle funnel; the markers go into the command buffer only while toggle bit 31 is set (live
 * A/B). The rectangle funnel marks only the draws of native passes, with their queue entry;
 * SPARTAN_NATIVE_MESH=rect wraps only that one (no mesh range analysis on stage A);
 * SPARTAN_NATIVE_MESH=engine wraps only the mesh funnel, whose native kinds take their kind and
 * bone palette from the engine (the launcher's native renderer switch uses it). Not with
 * SPARTAN_DRAW_FUNNELS, which hooks the same entries. */
SpartanNativeQueue spartanport_native_queue;
static void install_native_mesh(Segment *segments, uint64_t count, uint64_t size) {
    const char *on = spartanport_native_switch("SPARTAN_NATIVE_MESH", "engine");
    if (!on || (strcmp(on, "1") && strcmp(on, "rect") && strcmp(on, "engine"))) return;
    const unsigned first = strcmp(on, "rect") ? 0 : 1;
    const int engine = !strcmp(on, "engine");
    const char *funnels = getenv("SPARTAN_DRAW_FUNNELS");
    if (funnels && (!strcmp(funnels, "1") || !strcmp(funnels, "skipmesh"))) {
        printf("Native mesh: off (SPARTAN_DRAW_FUNNELS hooks the same functions)\n");
        return;
    }
    static const struct {
        int funnel;
        unsigned stack_args;
        const char *name;
        uintptr_t begin, end;
    } wraps[] = {
        {SPARTAN_FUNNEL_MESH, SPARTAN_MESH_STACK_ARGS, "mesh", (uintptr_t)spartanport_mesh_begin,
         (uintptr_t)spartanport_mesh_end},
        {SPARTAN_FUNNEL_AUTO_RECT, 0, "rectangle", (uintptr_t)spartanport_rect_begin,
         (uintptr_t)spartanport_rect_end},
    };
    unsigned char *stubs = allocate(page_size);
    uint64_t sites[2];
    const unsigned last = engine ? 1 : 2;
    for (unsigned i = first; i < last; ++i) {
        const unsigned length = spartanport_draw_funnel_lengths[wraps[i].funnel];
        sites[i] = spartanport_signature_find(image, size, &spartanport_draw_funnel_sites[wraps[i].funnel]);
        if (sites[i] == UINT64_MAX || !mapped(segments, count, sites[i], length)) {
            printf("Native mesh: unavailable (%s function not found)\n", wraps[i].name);
            return;
        }
        spartanport_funnel_wrapper(stubs + i * 512, stubs + i * 512 + 256, image + sites[i], length,
                                   (uintptr_t)(image + sites[i] + length),
                                   engine ? (uintptr_t)spartanport_nmesh_begin : wraps[i].begin,
                                   engine ? (uintptr_t)spartanport_nmesh_end : wraps[i].end,
                                   wraps[i].stack_args);
    }
    /* SPARTAN_ENGINE_DRAW_CHECK=1 (stage 2 of the phase 4 and 5b spec, check mode): the Gnm
     * drawIndex also writes a NOP with the engine's state, which stage A compares with its registers. */
    const char *check = getenv("SPARTAN_ENGINE_DRAW_CHECK");
    /* Diagnostic: SPARTAN_ENGINE_STATE_SKIP leaves state hooks out (bits 0-30 the writers below, 32 user
     * data, 33 textures, 34 clip, 35 the full-screen writers' NOPs). */
    const char *skip_text = getenv("SPARTAN_ENGINE_STATE_SKIP");
    const unsigned long long state_skip = skip_text ? strtoull(skip_text, NULL, 0) : 0;
    const unsigned check_length = SPARTAN_GNM_DRAW_INDEX_LENGTH;
    uint64_t check_at = UINT64_MAX, offset_at = UINT64_MAX, ring_at = UINT64_MAX, ud_at = UINT64_MAX, tex_at = UINT64_MAX, texdef_at = UINT64_MAX;
    uint64_t occ_at = UINT64_MAX, mat_at = UINT64_MAX, inst_at = UINT64_MAX, clip_at = UINT64_MAX, inputs_at = UINT64_MAX, slot_at = UINT64_MAX, query_at = UINT64_MAX, pred_at = UINT64_MAX, rect_at = UINT64_MAX, auto_at = UINT64_MAX, fs_at[2] = {UINT64_MAX, UINT64_MAX}, wr_at[7] = {UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
    unsigned char *stubs2 = NULL, *stubs3 = NULL, *stubs4 = NULL;
    if (engine && check && (!strcmp(check, "1") || !strcmp(check, "apply") || !strcmp(check, "audit"))) {
        check_at = spartanport_signature_find(image, size, &spartanport_gnm_draw_index_site);
        if (check_at == UINT64_MAX || !mapped(segments, count, check_at, check_length)) {
            printf("Engine draw check: unavailable (Gnm drawIndex not found)\n");
            check_at = UINT64_MAX;
        } else {
            spartanport_funnel_wrapper(stubs + 2 * 512, stubs + 2 * 512 + 256, image + check_at, check_length,
                                       (uintptr_t)(image + check_at + check_length),
                                       (uintptr_t)spartanport_edraw_begin, (uintptr_t)spartanport_nmesh_end, 0);
            offset_at = spartanport_signature_find(image, size, &spartanport_gnm_index_offset_site);
            if (offset_at == UINT64_MAX || !mapped(segments, count, offset_at, SPARTAN_GNM_INDEX_OFFSET_LENGTH)) {
                printf("Engine draw check: index offset writer not found, field 40 stays 0\n");
                offset_at = UINT64_MAX;
            } else {
                spartanport_funnel_wrapper(stubs + 3 * 512, stubs + 3 * 512 + 256, image + offset_at,
                                           SPARTAN_GNM_INDEX_OFFSET_LENGTH,
                                           (uintptr_t)(image + offset_at + SPARTAN_GNM_INDEX_OFFSET_LENGTH),
                                           (uintptr_t)spartanport_eoffset_begin, (uintptr_t)spartanport_nmesh_end, 0);
            }
            ring_at = spartanport_signature_find(image, size, &spartanport_gnm_ring_site);
            if (ring_at == UINT64_MAX || !mapped(segments, count, ring_at, SPARTAN_GNM_RING_LENGTH)) {
                printf("Engine draw check: constant ring site not found, its user data slot is not compared\n");
                ring_at = UINT64_MAX;
            } else {
                spartanport_ering_build_stub(stubs + 4 * 512, image + ring_at, (uintptr_t)spartanport_ering_store,
                                             (uintptr_t)(image + ring_at + SPARTAN_GNM_RING_LENGTH));
            }
            ud_at = spartanport_signature_find(image, size, &spartanport_gnm_user_data_site);
            if (ud_at == UINT64_MAX || !mapped(segments, count, ud_at, SPARTAN_GNM_USER_DATA_LENGTH)) {
                printf("Engine draw check: inline user data writer not found, its slots are not compared\n");
                ud_at = UINT64_MAX;
            } else {
                const char *ud_state = getenv("SPARTAN_ENGINE_DRAW_STATE");
                if (ud_state && !strcmp(ud_state, "1") && !(state_skip >> 32 & 1))
                    spartanport_skip_wrapper(stubs + 5 * 512, stubs + 5 * 512 + 256, image + ud_at,
                                             SPARTAN_GNM_USER_DATA_LENGTH,
                                             (uintptr_t)(image + ud_at + SPARTAN_GNM_USER_DATA_LENGTH),
                                             (uintptr_t)spartanport_estate_user_data);
                else
                    spartanport_funnel_wrapper(stubs + 5 * 512, stubs + 5 * 512 + 256, image + ud_at,
                                               SPARTAN_GNM_USER_DATA_LENGTH,
                                               (uintptr_t)(image + ud_at + SPARTAN_GNM_USER_DATA_LENGTH),
                                               (uintptr_t)spartanport_eud_begin, (uintptr_t)spartanport_eud_end, 0);
            }
            spartanport_edraw_image = (uintptr_t)image;
            tex_at = spartanport_signature_find(image, size, &spartanport_gnm_texture_site);
            texdef_at = spartanport_signature_find(image, size, &spartanport_gnm_texture_defaults_site);
            if (tex_at == UINT64_MAX || texdef_at == UINT64_MAX ||
                !mapped(segments, count, tex_at, SPARTAN_GNM_TEXTURE_LENGTH) ||
                !mapped(segments, count, texdef_at, SPARTAN_GNM_TEXTURE_LENGTH)) {
                printf("Engine draw check: texture binders not found, their slots are not compared\n");
                tex_at = texdef_at = UINT64_MAX;
            } else {
                const char *tex_state = getenv("SPARTAN_ENGINE_DRAW_STATE");
                if (tex_state && (!strcmp(tex_state, "1") || !strcmp(tex_state, "check")) && !(state_skip >> 33 & 1)) {
                    /* the binder's validity check: its first call (e8 at +26) */
                    spartanport_estate_texture_valid = (SpartanTargetCheck)spartanport_call_target(image + tex_at + 26);
                    spartanport_skip_wrapper(stubs + 6 * 512, stubs + 6 * 512 + 256, image + tex_at,
                                             SPARTAN_GNM_TEXTURE_LENGTH,
                                             (uintptr_t)(image + tex_at + SPARTAN_GNM_TEXTURE_LENGTH),
                                             (uintptr_t)spartanport_estate_texture);
                } else
                    spartanport_funnel_wrapper(stubs + 6 * 512, stubs + 6 * 512 + 256, image + tex_at,
                                               SPARTAN_GNM_TEXTURE_LENGTH,
                                               (uintptr_t)(image + tex_at + SPARTAN_GNM_TEXTURE_LENGTH),
                                               (uintptr_t)spartanport_etex_begin, (uintptr_t)spartanport_nmesh_end, 0);
                spartanport_funnel_wrapper(stubs + 7 * 512, stubs + 7 * 512 + 256, image + texdef_at,
                                           SPARTAN_GNM_TEXTURE_LENGTH,
                                           (uintptr_t)(image + texdef_at + SPARTAN_GNM_TEXTURE_LENGTH),
                                           (uintptr_t)spartanport_etexdef_begin, (uintptr_t)spartanport_nmesh_end, 0);
            }
            occ_at = spartanport_signature_find(image, size, &spartanport_gnm_occlusion_site);
            mat_at = spartanport_signature_find(image, size, &spartanport_gnm_material_state_site);
            if (occ_at == UINT64_MAX || mat_at == UINT64_MAX ||
                !mapped(segments, count, occ_at, SPARTAN_GNM_OCCLUSION_LENGTH) ||
                !mapped(segments, count, mat_at, SPARTAN_GNM_MATERIAL_STATE_LENGTH)) {
                printf("Engine draw check: occlusion or material state writer not found, fields 41-45 are not compared\n");
                occ_at = mat_at = UINT64_MAX;
            } else {
                stubs2 = allocate(page_size);
                spartanport_funnel_wrapper(stubs2, stubs2 + 256, image + occ_at, SPARTAN_GNM_OCCLUSION_LENGTH,
                                           (uintptr_t)(image + occ_at + SPARTAN_GNM_OCCLUSION_LENGTH),
                                           (uintptr_t)spartanport_eocc_begin, (uintptr_t)spartanport_nmesh_end, 0);
                spartanport_funnel_wrapper(stubs2 + 512, stubs2 + 512 + 256, image + mat_at,
                                           SPARTAN_GNM_MATERIAL_STATE_LENGTH,
                                           (uintptr_t)(image + mat_at + SPARTAN_GNM_MATERIAL_STATE_LENGTH),
                                           (uintptr_t)spartanport_emat_begin, (uintptr_t)spartanport_nmesh_end, 0);
                inst_at = spartanport_signature_find(image, size, &spartanport_gnm_instances_site);
                if (inst_at == UINT64_MAX || !mapped(segments, count, inst_at, SPARTAN_GNM_INSTANCES_LENGTH)) {
                    printf("Engine draw check: instance count writer not found, field 49 is not compared\n");
                    inst_at = UINT64_MAX;
                } else {
                    spartanport_funnel_wrapper(stubs2 + 2 * 512, stubs2 + 2 * 512 + 256, image + inst_at,
                                               SPARTAN_GNM_INSTANCES_LENGTH,
                                               (uintptr_t)(image + inst_at + SPARTAN_GNM_INSTANCES_LENGTH),
                                               (uintptr_t)spartanport_einst_begin, (uintptr_t)spartanport_nmesh_end, 0);
                }
                clip_at = spartanport_signature_find(image, size, &spartanport_gnm_clip_site);
                inputs_at = spartanport_signature_find(image, size, &spartanport_gnm_ps_inputs_site);
                if (clip_at == UINT64_MAX || inputs_at == UINT64_MAX ||
                    !mapped(segments, count, clip_at, SPARTAN_GNM_CLIP_LENGTH) ||
                    !mapped(segments, count, inputs_at, SPARTAN_GNM_PS_INPUTS_LENGTH)) {
                    printf("Engine draw check: clip or pixel input writer not found, fields 50-83 are not compared\n");
                    clip_at = inputs_at = UINT64_MAX;
                } else {
                    const char *clip_state = getenv("SPARTAN_ENGINE_DRAW_STATE");
                    if (clip_state && (!strcmp(clip_state, "1") || !strcmp(clip_state, "check")) && !(state_skip >> 34 & 1))
                        spartanport_skip_wrapper(stubs2 + 3 * 512, stubs2 + 3 * 512 + 256, image + clip_at,
                                                 SPARTAN_GNM_CLIP_LENGTH,
                                                 (uintptr_t)(image + clip_at + SPARTAN_GNM_CLIP_LENGTH),
                                                 (uintptr_t)spartanport_estate_clip);
                    else
                        spartanport_funnel_wrapper(stubs2 + 3 * 512, stubs2 + 3 * 512 + 256, image + clip_at,
                                                   SPARTAN_GNM_CLIP_LENGTH,
                                                   (uintptr_t)(image + clip_at + SPARTAN_GNM_CLIP_LENGTH),
                                                   (uintptr_t)spartanport_eclip_begin, (uintptr_t)spartanport_nmesh_end, 0);
                    spartanport_funnel_wrapper(stubs2 + 4 * 512, stubs2 + 4 * 512 + 256, image + inputs_at,
                                               SPARTAN_GNM_PS_INPUTS_LENGTH,
                                               (uintptr_t)(image + inputs_at + SPARTAN_GNM_PS_INPUTS_LENGTH),
                                               (uintptr_t)spartanport_einputs_begin, (uintptr_t)spartanport_nmesh_end, 0);
                }
                /* Apply and audit modes: the record NOP reserved before the flush (range skip). */
                if (strcmp(check, "1")) {
                    slot_at = spartanport_signature_find(image, size, &spartanport_gnm_indexed_draw_site);
                    if (slot_at == UINT64_MAX || !mapped(segments, count, slot_at, SPARTAN_GNM_INDEXED_DRAW_LENGTH)) {
                        printf("Engine draw apply: indexed draw not found, records stay right before their draw\n");
                        slot_at = UINT64_MAX;
                    } else {
                        spartanport_funnel_wrapper(stubs2 + 5 * 512, stubs2 + 5 * 512 + 256, image + slot_at,
                                                   SPARTAN_GNM_INDEXED_DRAW_LENGTH,
                                                   (uintptr_t)(image + slot_at + SPARTAN_GNM_INDEXED_DRAW_LENGTH),
                                                   (uintptr_t)spartanport_eslot_begin, (uintptr_t)spartanport_eslot_end, 0);
                        /* Stage 3: the rectangle funnel reserves too, its drawIndexAuto fills. */
                        rect_at = spartanport_signature_find(image, size,
                                                             &spartanport_draw_funnel_sites[SPARTAN_FUNNEL_AUTO_RECT]);
                        auto_at = spartanport_signature_find(image, size, &spartanport_gnm_draw_auto_site);
                        if (rect_at == UINT64_MAX || auto_at == UINT64_MAX ||
                            !mapped(segments, count, rect_at, spartanport_draw_funnel_lengths[SPARTAN_FUNNEL_AUTO_RECT]) ||
                            !mapped(segments, count, auto_at, SPARTAN_GNM_DRAW_AUTO_LENGTH)) {
                            printf("Engine draw apply: rectangle funnel or drawIndexAuto not found, rectangles decoded\n");
                            rect_at = auto_at = UINT64_MAX;
                        } else {
                            spartanport_funnel_wrapper(stubs + 1 * 512, stubs + 1 * 512 + 256, image + rect_at,
                                                       spartanport_draw_funnel_lengths[SPARTAN_FUNNEL_AUTO_RECT],
                                                       (uintptr_t)(image + rect_at +
                                                                   spartanport_draw_funnel_lengths[SPARTAN_FUNNEL_AUTO_RECT]),
                                                       (uintptr_t)spartanport_eslot_auto_begin,
                                                       (uintptr_t)spartanport_eslot_end, 0);
                            stubs3 = allocate(page_size);
                            spartanport_funnel_wrapper(stubs3, stubs3 + 256, image + auto_at, SPARTAN_GNM_DRAW_AUTO_LENGTH,
                                                       (uintptr_t)(image + auto_at + SPARTAN_GNM_DRAW_AUTO_LENGTH),
                                                       (uintptr_t)spartanport_eauto_begin, (uintptr_t)spartanport_nmesh_end, 0);
                            /* Full-screen and depth rectangles: same reservation; the full-screen record takes
                             * its writers' arguments, the depth record the pairs its entry computes. */
                            static const int more[2] = {SPARTAN_FUNNEL_FULLSCREEN, SPARTAN_FUNNEL_DEPTH_RECT};
                            const char *funnels3 = getenv("SPARTAN_ENGINE_DRAW_FUNNELS3");
                            for (unsigned f = 0; funnels3 && !strcmp(funnels3, "1") && f < 2; ++f) {
                                const unsigned len = spartanport_draw_funnel_lengths[more[f]];
                                fs_at[f] = spartanport_signature_find(image, size, &spartanport_draw_funnel_sites[more[f]]);
                                if (fs_at[f] == UINT64_MAX || !mapped(segments, count, fs_at[f], len)) {
                                    printf("Engine draw apply: stage 3 funnel %d not found, decoded\n", more[f]);
                                    fs_at[f] = UINT64_MAX;
                                    continue;
                                }
                                spartanport_funnel_wrapper(stubs3 + (1 + f) * 512, stubs3 + (1 + f) * 512 + 256,
                                                           image + fs_at[f], len, (uintptr_t)(image + fs_at[f] + len),
                                                           f ? (uintptr_t)spartanport_edepth_begin
                                                             : (uintptr_t)spartanport_efs_begin,
                                                           f ? (uintptr_t)spartanport_edepth_end
                                                             : (uintptr_t)spartanport_efs_end, 0);
                            }
                            /* The full-screen funnel's Gnm writers note their arguments for its record. */
                            if (fs_at[0] != UINT64_MAX) {
                                const SpartanSignature *wsig[7] = {
                                    &spartanport_gnm_set_ps_site, &spartanport_gnm_set_vs_site,
                                    &spartanport_gnm_target_mask_site, &spartanport_gnm_blend_site,
                                    &spartanport_gnm_render_control_site, &spartanport_gnm_depth_control_site,
                                    &spartanport_gnm_buffer_vsharp_site};
                                const uintptr_t wbegin[7] = {
                                    (uintptr_t)spartanport_efs_ps_begin, (uintptr_t)spartanport_efs_vs_begin,
                                    (uintptr_t)spartanport_efs_mask_begin, (uintptr_t)spartanport_efs_blend_begin,
                                    (uintptr_t)spartanport_efs_render_begin, (uintptr_t)spartanport_efs_depth_begin,
                                    (uintptr_t)spartanport_efs_vsharp_begin};
                                const unsigned wlen[7] = {6, 6, 6, 6, 6, 6, SPARTAN_GNM_BUFFER_VSHARP_LENGTH};
                                int all = 1;
                                for (unsigned w = 0; w < 7; ++w) {
                                    wr_at[w] = spartanport_signature_find(image, size, wsig[w]);
                                    all &= wr_at[w] != UINT64_MAX &&
                                           mapped(segments, count, wr_at[w], wlen[w]);
                                }
                                if (!all) {
                                    printf("Engine draw apply: full-screen writers not found, full-screen draws decoded\n");
                                    for (unsigned w = 0; w < 7; ++w) wr_at[w] = UINT64_MAX;
                                    fs_at[0] = UINT64_MAX;
                                } else {
                                    stubs4 = allocate(page_size);
                                    /* With the state NOPs the mask, blend, render and depth control
                                     * writers write their register as a NOP outside the funnel too. */
                                    const char *wstate = getenv("SPARTAN_ENGINE_DRAW_STATE");
                                    const int wnop = wstate && (!strcmp(wstate, "1") || !strcmp(wstate, "check")) && !(state_skip >> 35 & 1);
                                    const uintptr_t wskip[7] = {0, 0, (uintptr_t)spartanport_estate_target_mask,
                                                                (uintptr_t)spartanport_estate_blend_control,
                                                                (uintptr_t)spartanport_estate_render_control,
                                                                (uintptr_t)spartanport_estate_depth_control, 0};
                                    for (unsigned w = 0; w < 7; ++w) {
                                        if (wnop && wskip[w]) {
                                            spartanport_skip_wrapper(stubs4 + w * 512, stubs4 + w * 512 + 256,
                                                                     image + wr_at[w], wlen[w],
                                                                     (uintptr_t)(image + wr_at[w] + wlen[w]), wskip[w]);
                                            continue;
                                        }
                                        spartanport_funnel_wrapper(stubs4 + w * 512, stubs4 + w * 512 + 256,
                                                                   image + wr_at[w], wlen[w],
                                                                   (uintptr_t)(image + wr_at[w] + wlen[w]),
                                                                   wbegin[w], (uintptr_t)spartanport_nmesh_end, 0);
                                    }
                                    protect(stubs4, page_size, 5);
                                }
                            }
                            protect(stubs3, page_size, 5);
                        }
                        query_at = spartanport_signature_find(image, size, &spartanport_gnm_query_begin_site);
                        pred_at = spartanport_signature_find(image, size, &spartanport_gnm_predication_begin_site);
                        if (query_at == UINT64_MAX || pred_at == UINT64_MAX ||
                            !mapped(segments, count, query_at, SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH) ||
                            !mapped(segments, count, pred_at, SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH)) {
                            printf("Engine draw apply: occlusion begins not found, jumps start at the flush\n");
                            query_at = pred_at = UINT64_MAX;
                        } else {
                            spartanport_funnel_wrapper(stubs2 + 6 * 512, stubs2 + 6 * 512 + 256, image + query_at,
                                                       SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH,
                                                       (uintptr_t)(image + query_at + SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH),
                                                       (uintptr_t)spartanport_eslot_begin, (uintptr_t)spartanport_nmesh_end, 0);
                            spartanport_funnel_wrapper(stubs2 + 7 * 512, stubs2 + 7 * 512 + 256, image + pred_at,
                                                       SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH,
                                                       (uintptr_t)(image + pred_at + SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH),
                                                       (uintptr_t)spartanport_eslot_begin, (uintptr_t)spartanport_nmesh_end, 0);
                        }
                    }
                }
                protect(stubs2, page_size, 5);
            }
        }
    }
    protect(stubs, page_size, 5);
    for (unsigned i = first; i < last; ++i) {
        if (!install_jump(sites[i], spartanport_draw_funnel_lengths[wraps[i].funnel], stubs + i * 512)) {
            printf("Native mesh: %s hook outside relative-jump range\n", wraps[i].name);
            continue;
        }
        printf("Native mesh: %s draws marked at 0x%llx while toggle bit 31 is set\n", wraps[i].name,
               (unsigned long long)sites[i]);
    }
    if (tex_at != UINT64_MAX && (!install_jump(tex_at, SPARTAN_GNM_TEXTURE_LENGTH, stubs + 6 * 512) ||
                                 !install_jump(texdef_at, SPARTAN_GNM_TEXTURE_LENGTH, stubs + 7 * 512))) {
        printf("Engine draw check: texture hooks outside relative-jump range\n");
    }
    if (occ_at != UINT64_MAX && (!install_jump(occ_at, SPARTAN_GNM_OCCLUSION_LENGTH, stubs2) ||
                                 !install_jump(mat_at, SPARTAN_GNM_MATERIAL_STATE_LENGTH, stubs2 + 512))) {
        printf("Engine draw check: occlusion or material state hook outside relative-jump range\n");
    }
    if (inst_at != UINT64_MAX && !install_jump(inst_at, SPARTAN_GNM_INSTANCES_LENGTH, stubs2 + 2 * 512)) {
        printf("Engine draw check: instance count hook outside relative-jump range\n");
    }
    if (clip_at != UINT64_MAX && (!install_jump(clip_at, SPARTAN_GNM_CLIP_LENGTH, stubs2 + 3 * 512) ||
                                  !install_jump(inputs_at, SPARTAN_GNM_PS_INPUTS_LENGTH, stubs2 + 4 * 512))) {
        printf("Engine draw check: clip or pixel input hook outside relative-jump range\n");
    }
    if (slot_at != UINT64_MAX && !install_jump(slot_at, SPARTAN_GNM_INDEXED_DRAW_LENGTH, stubs2 + 5 * 512)) {
        printf("Engine draw apply: indexed draw hook outside relative-jump range\n");
    }
    if (rect_at != UINT64_MAX && (!install_jump(auto_at, SPARTAN_GNM_DRAW_AUTO_LENGTH, stubs3) ||
                                  !install_jump(rect_at, spartanport_draw_funnel_lengths[SPARTAN_FUNNEL_AUTO_RECT],
                                                stubs + 1 * 512))) {
        printf("Engine draw apply: rectangle hooks outside relative-jump range\n");
    }
    for (unsigned f = 0; f < 2; ++f) {
        static const int more[2] = {SPARTAN_FUNNEL_FULLSCREEN, SPARTAN_FUNNEL_DEPTH_RECT};
        if (fs_at[f] != UINT64_MAX &&
            !install_jump(fs_at[f], spartanport_draw_funnel_lengths[more[f]], stubs3 + (1 + f) * 512)) {
            printf("Engine draw apply: stage 3 funnel %d outside relative-jump range\n", more[f]);
        }
    }
    /* Stage 4: the register writers outside the funnels write state NOPs (SPARTAN_ENGINE_DRAW_STATE=1,
     * or "check" to keep their packets after the NOP for stage A to compare). */
    const char *state = getenv("SPARTAN_ENGINE_DRAW_STATE");
    if (slot_at != UINT64_MAX && state && (!strcmp(state, "1") || !strcmp(state, "check"))) {
        uint64_t st_at[SPARTAN_ESTATE_WRITERS];
        int all = 1;
        for (unsigned w = 0; w < SPARTAN_ESTATE_WRITERS; ++w) {
            st_at[w] = spartanport_signature_find(image, size, &spartanport_estate_sites[w]);
            all &= st_at[w] != UINT64_MAX && mapped(segments, count, st_at[w], w == SPARTAN_ESTATE_BLEND ? 5 : SPARTAN_ESTATE_LENGTH);
        }
        unsigned char *stubs5 = all ? allocate(2 * page_size) : NULL;
        if (!stubs5) {
            printf("Engine draw state: writers not found, their packets stay\n");
        } else {
            spartanport_estate_mode = strcmp(state, "check") ? 1 : 2;
            const char *sync = getenv("SPARTAN_ENGINE_SYNC");
            spartanport_esync_mode = !sync ? 0 : !strcmp(sync, "1") ? 1 : !strcmp(sync, "check") ? 2 : 0;
            spartanport_estate_color_valid =
                (SpartanTargetCheck)spartanport_call_target(image + st_at[SPARTAN_ESTATE_COLOR] + 32);
            spartanport_estate_depth_valid[0] =
                (SpartanTargetCheck)spartanport_call_target(image + st_at[SPARTAN_ESTATE_DEPTH] + 26);
            spartanport_estate_depth_valid[1] =
                (SpartanTargetCheck)spartanport_call_target(image + st_at[SPARTAN_ESTATE_DEPTH] + 43);
            for (unsigned w = 0; w < SPARTAN_ESTATE_WRITERS; ++w) {
                const unsigned len = w == SPARTAN_ESTATE_BLEND ? 5 : SPARTAN_ESTATE_LENGTH;
                spartanport_skip_wrapper(stubs5 + w * 256, stubs5 + w * 256 + 192, image + st_at[w], len,
                                         (uintptr_t)(image + st_at[w] + len), spartanport_estate_hooks[w]);
            }
            protect(stubs5, 2 * page_size, 5);
            unsigned installed = 0;
            for (unsigned w = 0; w < SPARTAN_ESTATE_WRITERS; ++w) {
                if (state_skip >> w & 1) continue;
                installed += install_jump(st_at[w], w == SPARTAN_ESTATE_BLEND ? 5 : SPARTAN_ESTATE_LENGTH,
                                          stubs5 + w * 256) != 0;
            }
            printf("Engine draw state: %u of %u writers write state NOPs (%s)\n", installed, SPARTAN_ESTATE_WRITERS,
                   spartanport_estate_mode == 1 ? "replace" : "check");
            if (spartanport_esync_mode)
                printf("Engine sync: end of pipe and end of shader as sync NOPs, acquire dropped (%s)\n", spartanport_esync_mode == 1 ? "replace" : "check");
        }
    }
    for (unsigned w = 0; w < 7; ++w) {
        if (wr_at[w] != UINT64_MAX &&
            !install_jump(wr_at[w], w < 6 ? SPARTAN_GNM_WRITER_LENGTH : SPARTAN_GNM_BUFFER_VSHARP_LENGTH,
                          stubs4 + w * 512)) {
            printf("Engine draw apply: full-screen writer %u outside relative-jump range\n", w);
        }
    }
    if (query_at != UINT64_MAX && (!install_jump(query_at, SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH, stubs2 + 6 * 512) ||
                                   !install_jump(pred_at, SPARTAN_GNM_OCCLUSION_BEGIN_LENGTH, stubs2 + 7 * 512))) {
        printf("Engine draw apply: occlusion begin hooks outside relative-jump range\n");
    }
    if (ud_at != UINT64_MAX && !install_jump(ud_at, SPARTAN_GNM_USER_DATA_LENGTH, stubs + 5 * 512)) {
        printf("Engine draw check: inline user data hook outside relative-jump range\n");
    }
    if (ring_at != UINT64_MAX && !install_jump(ring_at, SPARTAN_GNM_RING_LENGTH, stubs + 4 * 512)) {
        printf("Engine draw check: constant ring hook outside relative-jump range\n");
    }
    if (offset_at != UINT64_MAX && !install_jump(offset_at, SPARTAN_GNM_INDEX_OFFSET_LENGTH, stubs + 3 * 512)) {
        printf("Engine draw check: index offset hook outside relative-jump range\n");
    }
    if (check_at != UINT64_MAX) {
        if (install_jump(check_at, check_length, stubs + 2 * 512)) {
            printf("Engine draw check: indexed draws at 0x%llx carry the engine state\n", (unsigned long long)check_at);
        } else {
            printf("Engine draw check: hook outside relative-jump range\n");
        }
    }
}

/* Frame arena mirror (src/arena_hook.h, SPARTAN_ARENA_MIRROR=1, experimental): the pass submit
 * hands the arenas the pass wrote to the GPU side (spartanportgpu_arena_capture) before it sends the
 * pass's command buffers. */
extern void spartanport_arena_globals(uintptr_t table);
extern void spartanportgpu_arena_capture(void);
extern void spartanportgpu_arena_pass_end(void);
static __attribute__((noinline, sysv_abi, unused)) uint64_t spartanport_pass_begin(void) {
    spartanportgpu_arena_capture();
    return 0;
}
static __attribute__((noinline, sysv_abi, unused)) void spartanport_pass_end(uintptr_t unused, uint64_t key) {
    (void)unused;
    (void)key;
    spartanportgpu_arena_pass_end(); /* later submissions are not this pass's */
}
static void install_arena_mirror(Segment *segments, uint64_t count, uint64_t size) {
    const char *on = getenv("SPARTAN_ARENA_MIRROR");
    if (!on || strcmp(on, "1")) return;
    const uint64_t submit = spartanport_signature_find(image, size, &spartanport_pass_submit_site);
    const uint64_t flip = spartanport_signature_find(image, size, &spartanport_arena_flip_site);
    if (submit == UINT64_MAX || flip == UINT64_MAX || !mapped(segments, count, submit, SPARTAN_PASS_SUBMIT_LENGTH) ||
        !mapped(segments, count, flip, 0x26)) {
        printf("Arena mirror: unavailable (pass submit or arena flip not found)\n");
        return;
    }
    const uint64_t table = spartanport_arena_table(image, flip);
    if (!mapped(segments, count, table, 24)) {
        printf("Arena mirror: unavailable (arena table outside the image)\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    spartanport_funnel_wrapper(stub, stub + 256, image + submit, SPARTAN_PASS_SUBMIT_LENGTH,
                               (uintptr_t)(image + submit + SPARTAN_PASS_SUBMIT_LENGTH),
                               (uintptr_t)spartanport_pass_begin, (uintptr_t)spartanport_pass_end, 0);
    protect(stub, page_size, 5);
    if (!install_jump(submit, SPARTAN_PASS_SUBMIT_LENGTH, stub)) {
        printf("Arena mirror: pass submit hook outside relative-jump range\n");
        return;
    }
    spartanport_arena_globals((uintptr_t)(image + table));
    printf("Arena mirror: pass submit at 0x%llx, arena table at 0x%llx\n", (unsigned long long)submit,
           (unsigned long long)table);
}

static void install_graphics(Segment *segments, uint64_t count, uint64_t size) {
    const uint64_t blur_at = spartanport_signature_find(image, size, &spartanport_motion_blur_site);
    const uint64_t bloom_at = spartanport_signature_find(image, size, &spartanport_bloom_site);
    const uint64_t shadows_at = spartanport_signature_find(image, size, &spartanport_shadows_site);
    int shadows = shadows_at != UINT64_MAX && mapped(segments, count, shadows_at, SPARTAN_SHADOWS_HOOK_LENGTH) &&
                  spartanport_motion_blur_signature_match(image + shadows_at, size - shadows_at);
    int blur = blur_at != UINT64_MAX && mapped(segments, count, blur_at, SPARTAN_MOTION_BLUR_HOOK_LENGTH) &&
               spartanport_motion_blur_branch_match(image + blur_at, size - blur_at);
    int bloom = bloom_at != UINT64_MAX && mapped(segments, count, bloom_at, SPARTAN_BLOOM_HOOK_LENGTH) &&
                spartanport_bloom_signature_match(image + bloom_at, size - bloom_at);
    uint64_t epilogue = 0;
    if (blur) {
        epilogue = spartanport_motion_blur_epilogue(image, blur_at);
        blur = mapped(segments, count, blur_at + SPARTAN_MOTION_BLUR_HOOK_LENGTH, 1) &&
               mapped(segments, count, epilogue, 1);
    }
    if (!blur && !bloom && !shadows) {
        puts("Graphics: bloom, motion blur and shadows toggles unavailable (code not found in this eboot.bin)");
        return;
    }
    unsigned char *stubs = allocate(page_size);
    if (blur)
        spartanport_motion_blur_build_stub(stubs, spartanport_graphics_flag(SPARTAN_GRAPHICS_MOTION_BLUR),
                                           (uintptr_t)(image + blur_at + SPARTAN_MOTION_BLUR_HOOK_LENGTH),
                                           (uintptr_t)(image + epilogue));
    if (bloom) {
        uintptr_t menus[3] = {0};
        for (unsigned m = 0; m < 3; ++m)
            if (menu_flags_at[m]) menus[m] = (uintptr_t)(image + menu_flags_at[m]);
        if (!menus[0] && !menus[1] && !menus[2])
            puts("Graphics: bloom stays off in menus too (menu flags not found in this eboot.bin)");
        spartanport_bloom_build_stub(stubs + 256, spartanport_graphics_flag(SPARTAN_GRAPHICS_BLOOM), menus,
                                     (uintptr_t)(image + bloom_at + SPARTAN_BLOOM_HOOK_LENGTH));
    }
    if (shadows)
        spartanport_shadows_build_stub(stubs + 768, spartanport_graphics_flag(SPARTAN_GRAPHICS_SHADOWS),
                                       (uintptr_t)(image + shadows_at + SPARTAN_SHADOWS_HOOK_LENGTH));
    protect(stubs, page_size, 5);
    blur = blur && install_jump(blur_at, SPARTAN_MOTION_BLUR_HOOK_LENGTH, stubs);
    bloom = bloom && install_jump(bloom_at, SPARTAN_BLOOM_HOOK_LENGTH, stubs + 256);
    shadows = shadows && install_jump(shadows_at, SPARTAN_SHADOWS_HOOK_LENGTH, stubs + 768);
    if (blur) spartanport_graphics_status(SPARTAN_GRAPHICS_MOTION_BLUR);
    if (bloom) spartanport_graphics_status(SPARTAN_GRAPHICS_BLOOM);
    if (shadows) spartanport_graphics_status(SPARTAN_GRAPHICS_SHADOWS);
    printf("Graphics: bloom toggle %s, motion blur toggle %s, shadows toggle %s\n", bloom ? "ready" : "unavailable",
           blur ? "ready" : "unavailable", shadows ? "ready" : "unavailable");
}
/* The pause menu's "Exit to Desktop" row (src/menu_hook.h). Ends the process as the restart
 * does: GPU, audio and guest threads are still running, so no destructors. */
static void menu_quit(void) {
    puts("Pause menu: Exit to Desktop");
    spartanportgpu_flush_cache();
    fflush(NULL);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(),0);
#endif
    _exit(0);
}
/* Same provider ABI as the interpreter's original vtable call. No VM arguments are consumed. */
static void ABI menu_setting(void *self, uint16_t function, uint64_t *result, void *args) {
    (void)self;
    (void)args;
    /* New Game+'s question (launcher-rust runner/new_game_menu.rs): 0xf56 asks whether it can be
     * done, 0xf57 + kind starts one, 0xf5a answers the language of the game's texts. */
    if (function == 0xf5a) {
        *result = (uint64_t)spartanport_new_game_language();
        return;
    }
    if (function >= 0xf56 && function < 0xf57 + SPARTAN_NEW_GAME_KINDS) {
        *result = (uint64_t)spartanport_new_game_choose(function - 0xf57);
        return;
    }
    *result = function >= 0xffd ? (uint64_t)spartanportgpu_enemy_health_bar(function == 0xffd)
                              : spartanportgpu_native_setting(function);
    if (function == 0xfcb && *result) runtime_restart();
}
static const uintptr_t menu_vtable[4] = {0, 0, 0, (uintptr_t)menu_setting};
static const uintptr_t *menu_provider = menu_vtable;
/* The row comes with the hook: its copy of R_UI.WAD (scripts/pause_menu.py) is mounted over the
 * game's, and over the glyphs' copy it was made from, only once the hook is in. */
static void install_menu_exit(Segment *segments, uint64_t count, uint64_t size, const char *wad) {
    const uint64_t at = spartanport_signature_find(image, size, &spartanport_menu_site);
    if (at == UINT64_MAX || !mapped(segments, count, at, SPARTAN_MENU_HOOK_LENGTH) ||
        !spartanport_menu_signature_match(image + at, size - at)) {
        printf("Pause menu: Exit to Desktop unavailable (code not found in this eboot.bin)\n");
        return;
    }
    unsigned char *stub = allocate(page_size);
    spartanport_menu_build_stub(stub, (uintptr_t)menu_quit, (uintptr_t)(image + at + SPARTAN_MENU_HOOK_LENGTH),
                               (uintptr_t)&menu_provider);
    protect(stub, page_size, 5);
    if (!install_jump(at, SPARTAN_MENU_HOOK_LENGTH, stub)) {
        puts("Pause menu: Exit to Desktop unavailable (hook outside relative-jump range)");
        return;
    }
    runtime_file_mount("/app0/EXEC/WAD/PS4_LE/R_UI.WAD", wad);
    puts("Pause menu: Exit to Desktop ready");
}
/* G3PATCH2 (patches.py): the patches' image base, then byte writes at image offsets, applied
 * after relocation. A write may replace a whole base-relative pointer slot (60/90 FPS++ swap
 * function pointers): the patch holds the address at the patches' base, rebased here. */
static void apply_patches(const char *path, Segment *segments, uint64_t ns, const Reloc *relocs, uint64_t nr) {
    FILE *f=fopen(path,"rb");
    char magic[8];
    if (!f || fread(magic,1,8,f)!=8 || memcmp(magic,"G3PATCH2",8)) fail("invalid patch file");
    uint64_t base=read64(f), count=read64(f), bytes=0, rebased=0;
    unsigned char data[4096];
    for (uint64_t i=0;i<count;++i) {
        uint64_t offset=read64(f), length=read64(f);
        if (!length || length>sizeof(data) || !mapped(segments,ns,offset,length) || fread(data,1,length,f)!=length)
            fail("bad patch entry");
        uint64_t slots[sizeof(data)/8]; size_t nslots=0;
        for (uint64_t r=0;r<nr;++r) {
            if (!(relocs[r].target<offset+length && offset<relocs[r].target+8)) continue;
            uint64_t target=relocs[r].target, value;
            if (relocs[r].kind || target<offset || target+8>offset+length) fail("patch overlaps a relocation");
            memcpy(&value,data+(target-offset),8);
            if (value<base || !mapped(segments,ns,value-base,1)) fail("patch writes a pointer outside the image");
            slots[nslots++]=target;
        }
        memcpy(image+offset,data,length);
        for (size_t s=0;s<nslots;++s) {
            uint64_t value;
            memcpy(&value,image+slots[s],8);
            value=(uint64_t)(uintptr_t)image+(value-base);
            memcpy(image+slots[s],&value,8);
        }
        rebased+=nslots;
        bytes+=length;
    }
    if (fgetc(f)!=EOF) fail("trailing data in patch file");
    fclose(f);
    printf("Patches: %" PRIu64 " writes, %" PRIu64 " bytes applied, %" PRIu64 " pointers rebased\n",count,bytes,rebased);
}
/* Restarts the game through run.sh (the settings menu: a new render resolution is a patch
 * applied at start). Descriptors are closed first so the old GPU device and its memory are
 * released before the new process opens its own. */
void runtime_restart(void) {
    spartanportgpu_flush_cache();
    fflush(NULL);
#ifdef _WIN32
    /* run.py sets SPARTAN_RESTART_COMMAND: the launch command line, started again (new patches). */
    const char *command=getenv("SPARTAN_RESTART_COMMAND");
    puts("Runtime: restarting through run.py");
    if (!command || !*command) { fputs("runtime_restart: SPARTAN_RESTART_COMMAND is not set\n",stderr); _exit(1); }
    char *line=_strdup(command);
    /* Same output handles: a launcher reading the game's log keeps reading the new launch. */
    STARTUPINFOA startup={.cb=sizeof(startup),.dwFlags=STARTF_USESTDHANDLES,
                          .hStdInput=GetStdHandle(STD_INPUT_HANDLE),.hStdOutput=GetStdHandle(STD_OUTPUT_HANDLE),
                          .hStdError=GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION process;
    if (!line || !CreateProcessA(NULL,line,NULL,NULL,TRUE,0,NULL,NULL,&startup,&process)) {
        fprintf(stderr,"runtime_restart: CreateProcess failed (%lu)\n",GetLastError()); _exit(1);
    }
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    /* The new launch waits for this process's GPU device to go away (run.py --after). */
    TerminateProcess(GetCurrentProcess(),0);
#else
    const char *command = getenv("SPARTAN_RESTART_COMMAND");
    syscall(SYS_close_range, 3u, ~0u, 0u);
    if (command && *command) {
        puts("Runtime: restarting through SPARTAN_RESTART_COMMAND");
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
    } else {
        puts("Runtime: restarting through run.sh");
        execlp("bash", "bash", "run.sh", (char *)NULL);
    }
    perror("runtime_restart: exec");
    _exit(1);
#endif
}

/* The guest code needs the PS4's instruction sets (#33, #66); SPARTAN_CPU_CHECK=0 skips this. A
 * missing fatal set prints STOP and returns 0; the rewritable ones go to cpu_missing_sets, named
 * in missing. */
static int cpu_supported(char *missing, size_t size) {
    missing[0] = 0;
    const char *check = getenv("SPARTAN_CPU_CHECK");
    if (check && !strcmp(check, "0")) return 1;
    const CpuFeatureWords words = cpu_feature_words();
    if (cpu_missing_fatal(words, missing, size)) {
        printf("STOP: this CPU lacks instruction sets the game's code uses: %s "
               "(Intel Sandy Bridge 2011 or newer, or AMD FX or newer, is needed)\n", missing);
        return 0;
    }
    cpu_missing_sets = cpu_missing_rewritable(words, missing, size);
    return 1;
}

/* --displays: the monitors a launcher can offer, one TSV line each on stdout so a machine can parse
 * them: index, name, primary, x, y, width, height. The index is the position in SDL_GetDisplays(),
 * the same value SPARTAN_MONITOR carries; SDL_DisplayID is per process and never printed. TAB, CR and
 * LF in a name would break the columns or the lines, so they are printed as spaces. Diagnostics go
 * to stderr and stdout stays empty when the enumeration fails. */
static int describe_displays(void) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        fprintf(stderr, "Displays: cannot initialize SDL video: %s\n", SDL_GetError());
        return 1;
    }
    int count = 0;
    SDL_DisplayID *displays = SDL_GetDisplays(&count);
    if (!displays) {
        fprintf(stderr, "Displays: cannot enumerate displays: %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return 1;
    }
    if (count == 0) {
        /* A valid enumeration with no monitors is not a failure: no line, no error code. */
        fprintf(stderr, "Displays: none\n");
        SDL_free(displays);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return 0;
    }
    /* 0 when SDL cannot tell: no display matches, so no line claims to be the primary. */
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    if (!primary) fprintf(stderr, "Displays: no primary display reported: %s\n", SDL_GetError());
    for (int i = 0; i < count; ++i) {
        SDL_Rect bounds;
        if (!SDL_GetDisplayBounds(displays[i], &bounds)) {
            /* Reported and left out: a line with invented geometry would lie to the launcher. */
            fprintf(stderr, "Displays: display %d has no bounds: %s\n", i, SDL_GetError());
            continue;
        }
        const char *name = SDL_GetDisplayName(displays[i]);
        char fallback[32];
        if (!name || !name[0]) {
            snprintf(fallback, sizeof(fallback), "Display %d", i);
            name = fallback;
        }
        printf("%d\t", i);
        for (const char *at = name; *at; ++at)
            putchar(*at == '\t' || *at == '\r' || *at == '\n' ? ' ' : *at);
        printf("\t%d\t%d\t%d\t%d\t%d\n", displays[i] == primary, bounds.x, bounds.y, bounds.w, bounds.h);
    }
    SDL_free(displays);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return 0;
}

/* The native renderer box also takes the engine paths of stages 4 to 7 (draws, state, sync and
 * present outside the PM4 decoder); a switch set by hand, "0" included, wins. */
static void native_renderer_defaults(void) {
    const char *native = getenv("SPARTAN_NATIVE_RENDERER");
    if (!native || strcmp(native, "1")) return;
    static const char *const defaults[][2] = {
        {"SPARTAN_ENGINE_DRAW_CHECK", "apply"}, {"SPARTAN_ENGINE_DRAW_FUNNELS3", "1"},
        {"SPARTAN_ENGINE_DRAW_STATE", "1"},     {"SPARTAN_ENGINE_SYNC", "1"},
        {"SPARTAN_NATIVE_PRESENT", "1"},
    };
    for (unsigned i = 0; i < sizeof defaults / sizeof defaults[0]; ++i) {
        if (getenv(defaults[i][0])) continue;
#ifdef _WIN32
        _putenv_s(defaults[i][0], defaults[i][1]);
#else
        setenv(defaults[i][0], defaults[i][1], 0);
#endif
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    native_renderer_defaults();
#ifndef _WIN32
    /* Keep host heap objects handed to the guest (thread handles, TLS) in the
       non-PIE brk heap, i.e. below 1 TiB: the guest packs pointers into 40 bits. */
    mallopt(M_ARENA_MAX,1);
    mallopt(M_MMAP_THRESHOLD,32*1024*1024);
#endif
    if (argc == 2 && !strcmp(argv[1], "--vulkan-only")) return vulkan_smoke();
    char missing[128];
    if (argc == 2 && !strcmp(argv[1], "--cpu-features")) {
        if (!cpu_supported(missing, sizeof missing)) return 20;
        if (cpu_missing_sets) printf("CPU: missing %s\n", missing);
        else puts("CPU: complete");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--gamepad")) {
        /* Before the memory reservation: this only asks SDL, nothing of the game is set up yet. */
        runtime_pad_describe();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--displays")) {
        /* Before the memory reservation: this only asks SDL, nothing of the game is set up yet. */
        return describe_displays();
    }
#ifdef _WIN32
    /* The PS4 user range must stay free of host allocations (GPU driver, heaps), and the guest
     * TCB needs one of the 64 TEB TLS slots before DLLs (Vulkan drivers) take them. */
    runtime_memory_reserve();
    runtime_thread_tcb_offset();
#endif
    int cpu_only = 0, strict_imports = 0, check_imports = 0;
    unsigned timeout_seconds = 10;
    const char *content_profile=NULL, *app0=NULL, *user_dir=NULL, *patch_file=NULL, *isa_file=NULL, *pause_menu=NULL, *hud_mark=NULL;
    const char *mounts[24]; int mount_count=0;  /* glyphs (3) and the switch attack tutorials (16) */
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "--cpu-only")) cpu_only = 1;
        else if (!strcmp(argv[i], "--strict-imports")) strict_imports = 1;
        else if (!strcmp(argv[i], "--check-imports")) check_imports = 1;
        else if (!strcmp(argv[i], "--content-profile") && i+1<argc) content_profile=argv[++i];
        else if (!strcmp(argv[i], "--app0") && i+1<argc) app0=argv[++i];
        else if (!strcmp(argv[i], "--user") && i+1<argc) user_dir=argv[++i];
        else if (!strcmp(argv[i], "--patches") && i+1<argc) patch_file=argv[++i];
        else if (!strcmp(argv[i], "--isa-rewrite") && i+1<argc) isa_file=argv[++i];
        else if (!strcmp(argv[i], "--pause-menu") && i+1<argc) pause_menu=argv[++i];
        else if (!strcmp(argv[i], "--hud-mark") && i+1<argc) hud_mark=argv[++i];
        else if (!strcmp(argv[i], "--mount") && i+1<argc) {
            /* guest=host; the guest part never has '=', so the first one splits */
            const char *spec=argv[++i], *eq=strchr(spec,'=');
            if (mount_count==24 || !eq || eq==spec || !eq[1]) { fprintf(stderr, "Bad --mount (guest=host, at most 24): %s\n", spec); return 1; }
            mounts[mount_count++]=spec;
        }
        else if (!strcmp(argv[i], "--timeout") && i+1<argc) timeout_seconds=(unsigned)strtoul(argv[++i],NULL,10);
        else { fprintf(stderr, "Unknown option: %s\n", argv[i]); return 1; }
    }
    if (argc < 2) {
        fprintf(stderr, "Usage: %s boot.bin [--cpu-only] [--strict-imports] [--check-imports] [--content-profile file] [--app0 dir] [--user dir] [--patches file] [--isa-rewrite file] [--pause-menu R_UI.WAD] [--mount guest=host]... [--timeout seconds] | --vulkan-only | --cpu-features | --gamepad | --displays\n", argv[0]);
        return 1;
    }
    if (!cpu_supported(missing, sizeof missing)) return 20;
    if (cpu_missing_sets) printf("CPU: missing %s\n", missing);
    /* SPARTAN_ISA_REWRITE=0 never rewrites, =1 rewrites every site; by default the sets the CPU lacks. */
    const char *policy = getenv("SPARTAN_ISA_REWRITE");
    unsigned isa_sets = policy && !strcmp(policy, "1") ? 0xffffffffu : policy && !strcmp(policy, "0") ? 0 : cpu_missing_sets;
    if (cpu_missing_sets && !isa_sets) {
        printf("STOP: this CPU lacks %s and the rewrite is disabled (SPARTAN_ISA_REWRITE=0)\n", missing);
        return 20;
    }
    if (cpu_missing_sets && !isa_file) {
        printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing);
        return 20;
    }
    if (content_profile) {
        FILE *profile=fopen(content_profile,"rb");
        unsigned char data[28];
        if (!profile) fail("cannot open content profile");
        if (fread(data,1,sizeof(data),profile)!=sizeof(data) || fgetc(profile)!=EOF || memcmp(data,"G3CONT01",8)) fail("invalid content profile");
        fclose(profile);
        uint32_t values[5];
        for (unsigned i=0;i<5;++i) {
            unsigned char *p=data+8+i*4;
            values[i]=(uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
        }
        runtime_content_configure(values);
    }
    if (app0) {
        runtime_file_configure(app0, user_dir ? user_dir : "user");
        if (user_dir && user_dir[0]) {
#ifdef _WIN32
            _putenv_s("SPARTAN_USER_DIR", user_dir);
#else
            setenv("SPARTAN_USER_DIR", user_dir, 1);
#endif
        }
        for (int i = 0; i < mount_count; ++i) {
            const char *eq = strchr(mounts[i], '=');
            char guest[64];
            size_t glen = (size_t)(eq - mounts[i]);
            if (glen >= sizeof(guest)) { fprintf(stderr, "Cannot mount %s: guest path longer than 63 characters\n", mounts[i]); return 1; }
            memcpy(guest, mounts[i], glen); guest[glen] = 0;
            if (runtime_file_mount(guest, eq + 1)) { fprintf(stderr, "Cannot mount %s: too many mounts or host path longer than 511 characters\n", mounts[i]); return 1; }
            printf("Runtime: mount %s -> %s\n", guest, eq + 1);
        }
        char sfo[4096], id[16]="";
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0);
        if (sfo_value(sfo,"INSTALL_DIR_SAVEDATA",id,sizeof(id),NULL) || sfo_value(sfo,"TITLE_ID",id,sizeof(id),NULL))
            runtime_savedata_configure(id);
    }
    spartanportgpu_register_kernel();
#ifdef _WIN32
    SYSTEM_INFO system_info; GetSystemInfo(&system_info); page_size = system_info.dwPageSize;
    AddVectoredExceptionHandler(1, vectored_fault);
    SetUnhandledExceptionFilter(unhandled_fault);
    if (getenv("SPARTAN_STRICT_HANDLES")) {
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY strict={0};
        strict.RaiseExceptionOnInvalidHandleReference=1;
        strict.HandleExceptionsPermanentlyEnabled=1;
        if (!SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy,&strict,sizeof(strict)))
            fprintf(stderr,"SPARTAN_STRICT_HANDLES: policy not set (%lu)\n",GetLastError());
    }
    (void)timeout_seconds; /* no watchdog on Windows */
#else
    page_size = (size_t)sysconf(_SC_PAGESIZE);
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGILL, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL); /* int3 ISA sites */
    Dl_info self_info;
    if (dladdr((void *)main,&self_info)) exe_base=(uintptr_t)self_info.dli_fbase;
    struct sigaction dump = {0}; dump.sa_sigaction = thread_dump; dump.sa_flags = SA_SIGINFO|SA_RESTART;
    sigemptyset(&dump.sa_mask); sigaction(SIGUSR2, &dump, NULL);
    struct sigaction alarm_action = {0}; alarm_action.sa_sigaction = watchdog; alarm_action.sa_flags = SA_SIGINFO;
    sigemptyset(&alarm_action.sa_mask); sigaction(SIGALRM, &alarm_action, NULL);
    alarm(timeout_seconds); /* 0 disables the watchdog */
#endif
    FILE *f = fopen(argv[1], "rb");
    if (!f) fail("cannot open boot file; run prepare.py first");
    char magic[8];
    if (fread(magic, 1, 8, f) != 8 || (memcmp(magic, "G3PROBE1", 8) && memcmp(magic, "G3PROBE2", 8) && memcmp(magic,"G3PROBE3",8) && memcmp(magic,"G3PROBE4",8) && memcmp(magic,"G3PROBE5",8))) fail("bad boot file signature");
    uint64_t size = read64(f), entry = read64(f), ns = read64(f), nr = read64(f);
    import_count = read64(f);
    uint64_t capabilities = memcmp(magic, "G3PROBE1", 8) ? read64(f) : 0;
    if (capabilities & ~UINT64_C(1)) fail("unknown runtime capabilities");
    runtime_start(strict_imports ? 0 : capabilities);
    if (!size || size > 512*1024*1024 || entry >= size || !ns || ns > 64 || nr > 1000000 || import_count > 100000)
        fail("boot file limits exceeded");
    int multi=!memcmp(magic,"G3PROBE5",8);
    int linked=!memcmp(magic,"G3PROBE3",8) || !memcmp(magic,"G3PROBE4",8) || multi;
    int native_libc=linked && !strict_imports && (capabilities&1);
    uint64_t main_tls[4]={0};
    uint64_t nb=0,procparam=0;
    uint64_t *bindings=calloc(import_count ? import_count : 1,sizeof(*bindings));
    uint64_t *binding_kinds=calloc(import_count ? import_count : 1,sizeof(*binding_kinds));
    if (!bindings || !binding_kinds) fail("allocation failed");
    if (multi) {
        /* G3PROBE5: procparam, eboot TLS, module table, bindings (link_modules.py). */
        procparam=read64(f);
        for (int i=0;i<4;++i) main_tls[i]=read64(f);
        module_count=read64(f);
        if (!module_count || module_count>sizeof(modules)/sizeof(*modules)) fail("invalid module count");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            x->base=read64(f); x->size=read64(f); x->init=read64(f); x->tls_address=read64(f);
            x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=read64(f);
        }
        nb=read64(f);
    } else if (linked) {
        LinkedModule *x=&modules[0];
        module_count=1;
        x->base=read64(f); x->size=read64(f); x->init=read64(f);
        x->tls_address=read64(f); x->tls_memsz=read64(f); x->tls_filesz=read64(f); x->tls_module=2; nb=read64(f);
        procparam=read64(f);
        if (!memcmp(magic,"G3PROBE4",8)) for (int i=0;i<4;++i) main_tls[i]=read64(f);
    }
    if (linked) {
        if (main_tls[1]>main_tls[2] || main_tls[2]>1024*1024 || main_tls[0]>size ||
            main_tls[1]>size-main_tls[0] || (main_tls[3] & (main_tls[3]-1)) || main_tls[3]>4096)
            fail("invalid eboot TLS metadata");
        for (uint64_t m=0;m<module_count;++m) {
            LinkedModule *x=&modules[m];
            if (x->base>=size || !x->size || x->size>size-x->base || x->init<x->base || x->init-x->base>=x->size ||
                (x->tls_module && (x->tls_address>=size || x->tls_memsz>size-x->tls_address || x->tls_memsz>1024*1024 ||
                                   x->tls_filesz>x->tls_memsz || x->tls_module<2 || x->tls_module>7)))
                fail("invalid linked module metadata");
        }
        if (nb>import_count) fail("invalid binding count");
        for (uint64_t i=0;i<nb;++i) {
            uint64_t index=read64(f),address=read64(f),kind=read64(f);
            int inside=0;
            for (uint64_t m=0;m<module_count;++m)
                if (address>=modules[m].base && address-modules[m].base<modules[m].size) inside=1;
            if (index>=import_count || !inside || (kind!=1 && kind!=2) || bindings[index]) fail("invalid native binding");
            bindings[index]=address; binding_kinds[index]=kind;
        }
    }
    Segment *segments = calloc(ns, sizeof(*segments));
    Reloc *relocs = calloc(nr ? nr : 1, sizeof(*relocs));
    names = calloc(import_count ? import_count : 1, sizeof(*names));
    if (!segments || !relocs || !names) fail("allocation failed");
    for (uint64_t i = 0; i < ns; ++i) {
        segments[i].address = read64(f);
        segments[i].size = read64(f);
        segments[i].flags = read64(f);
        if (segments[i].address > size || segments[i].size > size - segments[i].address ||
            segments[i].address % page_size || segments[i].flags > 7) fail("bad segment");
    }
    if (fread(names, 128, import_count, f) != import_count) fail("truncated import names");
    for (uint64_t i = 0; i < import_count; ++i)
        if (!memchr(names[i], 0, 128)) fail("unterminated import name");
    for (uint64_t i = 0; i < nr; ++i) {
        relocs[i].target = read64(f);
        relocs[i].kind = read64(f);
        relocs[i].value = read64(f);
        relocs[i].addend = read64(f);
        if (!mapped(segments, ns, relocs[i].target, 8) || relocs[i].kind > 2 ||
            (relocs[i].kind && relocs[i].value >= import_count) ||
            (relocs[i].kind != 2 && relocs[i].addend) || relocs[i].addend >= page_size) fail("bad relocation");
    }
    for (uint64_t m=0;m<module_count;++m)
        if (!mapped(segments,ns,modules[m].init,1) || (modules[m].tls_module && !mapped(segments,ns,modules[m].tls_address,modules[m].tls_memsz)))
            fail("unmapped module metadata");
    if (module_count && !mapped(segments,ns,procparam,64)) fail("unmapped procparam");
    for (uint64_t i=0;i<import_count;++i) {
        if (!bindings[i]) continue;
        if (!mapped(segments,ns,bindings[i],1)) fail("unmapped native export");
        if (binding_kinds[i]==1) {
            int executable=0;
            for (uint64_t s=0;s<ns;++s)
                if ((segments[s].flags&1) && bindings[i]>=segments[s].address &&
                    bindings[i]-segments[s].address<segments[s].size) executable=1;
            if (!executable) fail("native function is not executable");
        }
    }
    isa_table = isa_sets && isa_file ? isa_table_load(isa_file) : NULL;
    if (!isa_table && cpu_missing_sets) { printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing); return 20; }
    /* The stubs follow the image in the same low mapping (rel32 jmps reach them). */
    size_t stub_area = isa_table ? round_page(isa_stub_area_size(isa_table)) : 0;
    image = allocate(round_page(size) + stub_area);
    unsigned char *stubs = image + round_page(size);
    if (fread(image, 1, size, f) != size || fgetc(f) != EOF) fail("incorrect memory image size");
    fclose(f);
    find_save_preview(segments,ns,size);
    if (isa_table && isa_table_matches(isa_table, image, size)) {
        printf("STOP: this CPU lacks %s and no rewrite table matches the image\n", missing);
        return 20;
    }
    if (!cpu_only) {
        char title[128]="SpartanPort", serial[16]="UNKNOWN", sfo[4096];
        uint32_t attributes=0;
        snprintf(sfo,sizeof(sfo),"%s/sce_sys/param.sfo",app0 ? app0 : ".");
        sfo_value(sfo,"TITLE",title,sizeof(title),NULL);
        sfo_value(sfo,"TITLE_ID",serial,sizeof(serial),NULL);
        sfo_value(sfo,"ATTRIBUTE",NULL,0,&attributes);
        uint64_t sdk=0;
        if (procparam) memcpy(&sdk,image+procparam+16,8); /* procparam: size, magic, count, sdk_version */
        SpartanGpuConfig gpu={title,serial,user_dir ? user_dir : "user",(uint32_t)sdk,attributes,1920,1080,app0};
        gpu_enabled=1; /* page tracking starts while the rasterizer registers guest memory */
        if (spartanportgpu_init(&gpu)) fail("GPU initialization failed");
        printf("GPU: window and Vulkan presenter ready; SDK 0x%08x, %u HLE symbols\n",(unsigned)sdk,spartanportgpu_symbol_count());
    }
    unsigned char *traps = allocate(round_page((import_count + 1) * 32));
    unsigned char *data_traps = allocate((import_count + 1) * page_size);
    protect(data_traps, (import_count + 1) * page_size, 0);
    for (uint64_t i = 0; i < import_count; ++i) {
        unsigned char *t = traps + i * 32;
        /* SysV: mov edi, index; movabs rax, handler; jmp rax. No fake return values. */
        uint32_t index = (uint32_t)i;
        uintptr_t handler = (uintptr_t)unresolved;
        t[0] = 0x48; t[1] = 0x89; t[2] = 0xfe; /* mov rsi,rdi: preserve arg0 */
        t[3] = 0xbf; memcpy(t + 4, &index, 4);
        t[8] = 0x48; t[9] = 0xb8; memcpy(t + 10, &handler, 8);
        t[18] = 0xff; t[19] = 0xe0;
    }
    for (uint64_t i = 0; i < nr; ++i) {
        uintptr_t value = relocs[i].kind == 2 ? (uintptr_t)(data_traps + page_size * relocs[i].value + relocs[i].addend)
                        : relocs[i].kind == 1 ? (uintptr_t)(traps + 32 * relocs[i].value)
                        : (uintptr_t)image + relocs[i].value;
        if (relocs[i].kind) {
            uintptr_t resolved = runtime_resolve(names[relocs[i].value], relocs[i].kind == 2);
            if (resolved) value = resolved + relocs[i].addend;
            else if (native_libc && bindings[relocs[i].value]) {
                uint64_t address=bindings[relocs[i].value];
                if (binding_kinds[relocs[i].value]!=relocs[i].kind || !mapped(segments,ns,address,relocs[i].addend+1)) fail("native export kind/range mismatch");
                value=(uintptr_t)image+address+relocs[i].addend;
            }
        }
        memcpy(image + relocs[i].target, &value, 8);
    }
    if (check_imports) {
        /* Lists every import the game would stop at, without running it (needs the GPU
         * library: without --cpu-only its symbols are registered above). */
        unsigned char *checked=calloc(import_count ? import_count : 1,1);
        if (!checked) fail("allocation failed");
        uint64_t missing=0;
        for (uint64_t i=0;i<nr;++i) {
            uint64_t index=relocs[i].value;
            if (!relocs[i].kind || checked[index]) continue;
            checked[index]=1;
            if (runtime_resolve(names[index],relocs[i].kind==2) || (native_libc && bindings[index])) continue;
            printf("MISSING: %s (%s)\n",names[index],runtime_import_name(names[index]));
            ++missing;
        }
        printf("Imports: %" PRIu64 " missing\n",missing);
        fflush(NULL);
        _exit(missing ? 1 : 0); /* no destructors: GPU threads are running */
    }
    if (patch_file) apply_patches(patch_file, segments, ns, relocs, nr);
    /* Before the infinite health cheat writes its jump into this code. */
    const uint64_t hit_frame = gpu_enabled ? spartanport_signature_find(image, size, &spartanport_hit_frame_site) : UINT64_MAX;
    if (gpu_enabled) install_orb_multiplier(segments, ns, size);
    if (gpu_enabled) install_cheats(segments, ns, size);
    if (gpu_enabled) find_engine_fps(segments, ns, size);
    if (gpu_enabled) find_power_up_menu(segments, ns, size);
    if (gpu_enabled) install_actor_watch(segments, ns, size, hit_frame);
    if (gpu_enabled) install_player_hook(segments, ns, size);
    if (gpu_enabled) install_wall_seam_fix(segments, ns, size);
    if (gpu_enabled) install_draw_block_fix(segments, ns, size);
    if (gpu_enabled) install_cloth_steps(segments, ns, size);
    if (gpu_enabled && install_scenery_hook(segments, ns, size)) install_new_game(segments, ns, size);
    if (gpu_enabled) install_stat_multipliers(segments, ns, size);
    if (gpu_enabled) install_fov_hook(segments, ns, size);
    if (gpu_enabled) install_hud_hook(segments, ns, size, spartanport_hud_mark_parse(hud_mark));
    if (gpu_enabled) install_camera_hook(segments, ns, size);
    if (gpu_enabled) install_graphics(segments, ns, size);
    if (gpu_enabled) install_draw_funnels(segments, ns, size);
    if (gpu_enabled) install_native_mesh(segments, ns, size);
    if (gpu_enabled) install_arena_mirror(segments, ns, size);
    if (gpu_enabled) install_auto_qte_hooks(segments, ns, size, install_qte_hooks(segments, ns, size));
    if (gpu_enabled) install_switch_hooks(segments, ns, size);
    if (gpu_enabled && pause_menu && app0) install_menu_exit(segments, ns, size, pause_menu);
#ifdef _WIN32
    printf("Guest TCB loads redirected to the TEB TLS slot: %" PRIu64 "\n", patch_tcb_loads(segments, ns));
#endif
    if (isa_table) {
        IsaReport r = isa_rewrite_apply(isa_table, image, stubs, isa_sets);
        if (r.unsupported_needed) {
            printf("STOP: this CPU lacks %s and %u sites use encodings the rewrite cannot emulate\n", missing, r.unsupported_needed);
            fflush(NULL);
            _exit(20); /* no destructors: GPU threads are running */
        }
        if (isa_sets == 0xffffffffu) printf("ISA: forced rewrite of all %u sites (SPARTAN_ISA_REWRITE=1), %u skipped\n", r.rewritten, r.skipped);
        else printf("ISA: CPU lacks %s: %u sites rewritten (%u jmp, %u relocated, %u int3), %u skipped\n",
                    missing, r.rewritten, r.jmp, r.relocated, r.int3, r.skipped);
        protect(stubs, stub_area, 5);
    }
    runtime_set_report_hook(loader_report_hook);
    protect(traps, round_page((import_count + 1) * 32), 5);
    protect(image, round_page(size), 0);
    int executable_entry = 0;
    for (uint64_t i = 0; i < ns; ++i) {
        protect(image + segments[i].address, round_page(segments[i].size), (unsigned)segments[i].flags);
        if ((segments[i].flags & 1) && entry >= segments[i].address && entry - segments[i].address < segments[i].size)
            executable_entry = 1;
    }
    if (!executable_entry) fail("entry is not executable");
    printf("Mapped %" PRIu64 " bytes, %" PRIu64 " segments; applied %" PRIu64 " relocations\n", size, ns, nr);
    publish_engine_fps();
    publish_power_up_menu();
    if (native_libc) {
        for (uint64_t m=0;m<module_count;++m) {
            int init_executable=0;
            for (uint64_t i=0;i<ns;++i)
                if ((segments[i].flags&1) && modules[m].init>=segments[i].address && modules[m].init-segments[i].address<segments[i].size) init_executable=1;
            if (!init_executable) fail("module init is not executable");
            if (modules[m].tls_module)
                runtime_set_module_tls(modules[m].tls_module,image+modules[m].tls_address,modules[m].tls_filesz,modules[m].tls_memsz);
        }
        runtime_set_main_tls(image+main_tls[0],main_tls[1],main_tls[2],main_tls[3]);
        runtime_thread_attach_main();
        runtime_orbis_fpu(); /* the PS4's floating-point state from the first guest code on */
        runtime_set_procparam(image+procparam);
        /* Dependencies start in link order (libc first), as the PS4 dynamic linker does. */
        for (uint64_t m=0;m<module_count;++m) {
            printf("Starting linked module %" PRIu64 " at image offset 0x%" PRIx64 "; native bindings=%" PRIu64 "\n",m,modules[m].init,nb);
            typedef int (ABI *ModuleInit)(uint64_t,void *,void *);
            int result=((ModuleInit)(image+modules[m].init))(0,NULL,NULL);
            printf("Module %" PRIu64 " initializer returned %d\n",m,result);
            if (result) fail("module initializer failed");
        }
    }
    printf("Entering original x86-64 code at guest offset 0x%" PRIx64 "\n", entry);
    entered_game=1;
    struct { uint64_t argc; const char *argv[2]; } params = {1, {"/app0/eboot.bin", NULL}};
#ifdef _WIN32
    typedef void (ABI *Entry)(void *, void (ABI *)(void));
    ((Entry)(image + entry))(&params, guest_exit);
#else
    /* The guest main thread runs on a stack below 1 TiB like PS4 stacks. */
    enum { MAIN_STACK=8*1024*1024 };
    unsigned char *stack=runtime_low_map(MAIN_STACK,PROT_READ|PROT_WRITE);
    if (!stack) fail("cannot allocate guest main stack");
    enter_on_stack(image+entry,&params,(void *)guest_exit,stack+MAIN_STACK-64);
#endif
    fail("entry unexpectedly returned");
}
