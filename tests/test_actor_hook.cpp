// Runs the damage-hook stub (src/actor_hook.h) on fake actors and checks what it records, then
// the overlay's validity rules (gpu/shim/spartanport_actors.h).
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <windows.h>
#include "../src/actor_hook.h"
#include "spartanport_actors.h"

// The stub ends with a jump to its resume address; here that is a `ret` back to the test.
extern "C" void actor_hook_return();
asm(".globl actor_hook_return\nactor_hook_return:\n    ret\n");

alignas(64) static SpartanActorSlot slots[2];

// rsp is a multiple of 16 inside the stub, as at the game's site.
static void hit(unsigned char* stub, unsigned char* actor) {
    asm volatile("mov %0, %%r13\n\tsub $8, %%rsp\n\tcall *%1\n\tadd $8, %%rsp\n\t"
                 :
                 : "r"(actor), "r"(stub)
                 : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r13", "xmm0", "xmm1", "xmm2", "xmm3",
                   "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14",
                   "xmm15", "memory", "cc");
}

static uint64_t told_body, told_frame;
static float told_health;
static bool told_aligned;
extern "C" __attribute__((sysv_abi)) void told(uint64_t body, uint64_t frame) {
    alignas(16) volatile char here[16];
    told_aligned = reinterpret_cast<uintptr_t>(here) % 16 == 0 && reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) % 16 == 0;
    told_body = body;
    told_frame = frame;
    std::memcpy(&told_health, reinterpret_cast<const void*>(body + 0x1cc), 4);
}

static void set_health(unsigned char* actor, float health, float max_health, bool player) {
    std::memcpy(actor + 0x1cc, &health, 4);
    std::memcpy(actor + 0x1d0, &max_health, 4);
    actor[0x298] = player ? 0 : 1;  // the infinite-health cheat writes the maximum only when 0
}

int main() {
    assert(spartanport_actor_signature_match(spartanport_actor_original, SPARTAN_ACTOR_HOOK_LENGTH));
    const unsigned char other[] = {0x49, 0x8b, 0x45, 0x00, 0x4c, 0x89, 0xee};
    assert(!spartanport_actor_signature_match(other, sizeof(other)));
    assert(!spartanport_actor_signature_match(spartanport_actor_original, SPARTAN_ACTOR_HOOK_LENGTH - 1));

    auto* stub = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(stub);
    const unsigned n = spartanport_actor_build_stub(stub, reinterpret_cast<uintptr_t>(slots), 0,
                                             reinterpret_cast<uintptr_t>(&actor_hook_return));
    assert(n < 256);

    alignas(16) static unsigned char player[0x300], enemy[0x300];
    set_health(player, 80.0f, 400.0f, true);
    set_health(enemy, 250.0f, 1000.0f, false);
    hit(stub, enemy);
    assert(slots[1].actor == reinterpret_cast<uint64_t>(enemy));
    assert(slots[1].health == 250.0f && slots[1].max_health == 1000.0f && slots[1].seq == 1);
    assert(slots[0].seq == 0);
    hit(stub, player);
    assert(slots[0].actor == reinterpret_cast<uint64_t>(player) && slots[0].health == 80.0f);
    set_health(enemy, 0.0f, 1000.0f, false);
    hit(stub, enemy);
    assert(slots[1].health == 0.0f && slots[1].seq == 2 && slots[0].seq == 1);

    // With somebody to tell: the same record, then the body and the routine's frame.
    assert(spartanport_actor_build_stub(stub, reinterpret_cast<uintptr_t>(slots), reinterpret_cast<uintptr_t>(&told),
                                        reinterpret_cast<uintptr_t>(&actor_hook_return)) < 256);
    set_health(enemy, 90.0f, 1000.0f, false);
    uint64_t rbp;
    asm volatile("mov %%rbp, %0" : "=r"(rbp));
    hit(stub, enemy);
    assert(slots[1].health == 90.0f && slots[1].seq == 3);
    assert(told_body == reinterpret_cast<uint64_t>(enemy) && told_health == 90.0f && told_frame == rbp && told_aligned);

    assert(SpartanActors::Valid(250.0f, 1000.0f) && SpartanActors::Fraction(250.0f, 1000.0f) == 0.25f);
    assert(!SpartanActors::Valid(NAN, 100.0f) && !SpartanActors::Valid(10.0f, 0.0f));
    assert(!SpartanActors::Valid(-1.0f, 100.0f) && !SpartanActors::Valid(200.0f, 100.0f));
    assert(!SpartanActors::Valid(1.0f, 1e9f) && SpartanActors::Fraction(NAN, 1.0f) == 0.0f);
    VirtualFree(stub, 0, MEM_RELEASE);
}
