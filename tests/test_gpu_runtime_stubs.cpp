// SPDX-License-Identifier: GPL-2.0-or-later
#include <cstdlib>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <setjmp.h>
#ifdef _WIN32
#include "spartanport_toggles.h"
#endif
#include "spartanport_native_queue.h"
// Renderer tests have no guest process. Clock/host-thread services work; guest accesses abort.
extern "C" {
#ifdef _WIN32
__thread sigjmp_buf* runtime_fault_recover = nullptr;
#else
thread_local sigjmp_buf* runtime_fault_recover = nullptr;
#endif
uint64_t runtime_disabled_optimizations = 0; // spartanport_toggles.h: 64 bits
SpartanNativeQueue spartanport_native_queue; // liverpool.cpp reads it (the probe defines it)
uint64_t runtime_tsc_frequency() { return 1000000000; }
int runtime_file_translate(const char*, char*, size_t) { std::abort(); }
uint64_t runtime_memory_clamp(uintptr_t, uint64_t) { std::abort(); }
uint64_t runtime_process_time_us() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
int runtime_memory_region(uintptr_t, uintptr_t*, uintptr_t*, int*) { std::abort(); }
void runtime_memory_set_gpu_hooks(void (*)(uintptr_t, uint64_t),
    void (*)(uintptr_t, uint64_t), void (*)(uintptr_t, uint64_t)) { std::abort(); }
void runtime_thread_attach_host(const char*) {}
void runtime_memory_gpu_protect(uintptr_t, uint64_t, int, int) { std::abort(); }
void runtime_restart() { std::abort(); }
uint64_t runtime_process_time_counter() { return runtime_process_time_us() * 1000; }
uint64_t runtime_read_tsc() { return runtime_process_time_counter(); }
int32_t* runtime_errno() { std::abort(); }
int runtime_memory_write_backing(uintptr_t, const void*, uint64_t) { std::abort(); }
void runtime_memory_read_backing(uintptr_t, void*, uint64_t) { std::abort(); }
uint64_t runtime_wait_begin() { return 0; }
void runtime_wait_end(const char*, uint64_t, const char*, long long) {}
void runtime_report() {}
}

