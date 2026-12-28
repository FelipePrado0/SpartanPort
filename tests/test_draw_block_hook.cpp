// The draw block fix: the loop inside the table's bounds, both stubs and the sites' signatures.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <windows.h>
#include "../src/draw_block_hook.h"

// Enters a stub the way the engine reaches the loop: rbx is the frame, r12 and r13 the table, r14 the draw.
extern "C" __attribute__((sysv_abi)) void draw_block_invoke(void* code, uintptr_t frame, uint64_t* table, uintptr_t draw);
asm(".globl draw_block_invoke\ndraw_block_invoke:\n"
    "push %rbx\npush %r12\npush %r13\npush %r14\nmov %rsi, %rbx\nmov %rdx, %r12\nmov %rdx, %r13\nmov %rcx, %r14\n"
    "sub $8, %rsp\nlea 1f(%rip), %rax\nmov %rax, resume_at(%rip)\njmp *%rdi\n"
    "1: add $8, %rsp\npop %r14\npop %r13\npop %r12\npop %rbx\nret\n"
    ".data\nresume_at: .quad 0\n.text\n"
    ".globl draw_block_back\ndraw_block_back: jmp *resume_at(%rip)\n");
extern "C" void draw_block_back();

int main() {
    alignas(8) unsigned char pair[0x200]{};
    pair[0x1ab] = 4;
    alignas(8) uint16_t block[32]{0, 2, 8, 16, /* entries: slot, value */ 1, 4, 3, 8};
    const uintptr_t at = (uintptr_t)block;
    uint64_t table[8]{};
    // A good block fills its slots, the last one included.
    spartanport_draw_block(table, at, (uintptr_t)pair);
    assert(table[0] == 0 && table[1] == at + 16 + 4 && table[2] == 0 && table[3] == at + 16 + 8);
    assert(spartanport_draw_blocks_ignored == 0);
    // No block, and a block without entries, change nothing.
    std::memset(table, 0, sizeof(table));
    spartanport_draw_block(table, 0, (uintptr_t)pair);
    block[1] = 0;
    spartanport_draw_block(table, at, (uintptr_t)pair);
    assert(table[1] == 0 && spartanport_draw_blocks_ignored == 0);
    // One bad index (the first past the table, or the 0xeb8 of the crash logs) drops the whole block.
    block[1] = 2;
    for (const uint16_t bad : {uint16_t(4), uint16_t(0xeb8), uint16_t(0xffff)}) {
        block[6] = bad;
        const uint32_t before = spartanport_draw_blocks_ignored;
        spartanport_draw_block(table, at, (uintptr_t)pair);
        for (const uint64_t slot : table) assert(slot == 0);
        assert(spartanport_draw_blocks_ignored == before + 1);
    }
    block[6] = 3;
    // The stubs: each loads its arguments from the engine's frame and resumes past the loop.
    auto* code = (unsigned char*)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    assert(code);
    uint64_t draw[16]{}, frame[16]{};
    draw[0x58 / 8] = at;
    for (unsigned i = 0; i < SPARTAN_DRAW_BLOCK_SITES; ++i) {
        const SpartanDrawBlockHook& hook = spartanport_draw_block_hooks[i];
        const unsigned size = spartanport_draw_block_stub(code, &hook, (uintptr_t)spartanport_draw_block,
                                                          (uintptr_t)draw_block_back);
        assert(size <= SPARTAN_DRAW_BLOCK_STUB_SIZE && hook.length >= 5 && hook.length < hook.resume);
        std::memset(frame, 0, sizeof(frame));
        if (i == 0) { frame[0x40 / 8] = (uintptr_t)draw; frame[0x48 / 8] = (uintptr_t)pair; }
        else frame[0x58 / 8] = (uintptr_t)pair;
        std::memset(table, 0, sizeof(table));
        draw_block_invoke(code, (uintptr_t)frame, table, (uintptr_t)draw);
        assert(table[1] == at + 20 && table[3] == at + 24 && table[0] == 0 && table[2] == 0);
        // The signature: found once in an image, not when it is there twice.
        int pattern[SPARTAN_SIGNATURE_MAX];
        const unsigned n = spartanport_signature_parse(hook.site.pattern, pattern);
        assert(n >= hook.resume);
        std::vector<unsigned char> image(1024, 0xcc);
        for (unsigned b = 0; b < n; ++b) image[300 + b] = (unsigned char)pattern[b];
        assert(spartanport_signature_find(image.data(), image.size(), &hook.site) == 300);
        for (unsigned b = 0; b < n; ++b) image[600 + b] = (unsigned char)pattern[b];
        assert(spartanport_signature_find(image.data(), image.size(), &hook.site) == UINT64_MAX);
    }
    std::puts("draw block hook: ok");
}
