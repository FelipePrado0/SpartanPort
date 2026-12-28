// Marked mesh ranges: the wrapper of the engine's mesh funnel (src/native_mesh_hook.h) calls the
// original with every argument and the stack aligned, returns its value and writes the begin and
// end markers only while toggle bit 31 is set; the stage A analysis
// (gpu/shim/spartanport_mesh_ranges.h) pairs them and finds the registers that change.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
extern "C" {
uint64_t runtime_disabled_optimizations;
}
#include "spartanport_native_queue.h"
SpartanNativeQueue spartanport_native_queue;
#include "../src/native_mesh_hook.h"
#include "spartanport_mesh_ranges.h"

namespace {
struct FakeCb {
    uint64_t unused;
    uint32_t* end;
    uint32_t* cursor;
    SpartanCbSpace space;
    uintptr_t arg;
};
uint32_t block_a[64], block_b[64];
int space_calls;

__attribute__((sysv_abi)) char NewBlock(uintptr_t cb, uint32_t dwords, uintptr_t arg) {
    auto* c = reinterpret_cast<FakeCb*>(cb);
    assert(dwords == 4 && arg == 0x1234);
    ++space_calls;
    c->cursor = block_b;
    c->end = block_b + 64;
    return 1;
}

uintptr_t seen[11];
uintptr_t seen_frame;
// The funnel: records its arguments and writes one draw-like dword into the command buffer.
__attribute__((sysv_abi, noinline)) uint32_t Original(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4,
                                                      uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8,
                                                      uintptr_t a9, uintptr_t a10, uint32_t a11) {
    const uintptr_t args[11] = {a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11};
    std::memcpy(seen, args, sizeof(args));
    seen_frame = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    auto* c = reinterpret_cast<FakeCb*>(a1);
    *c->cursor++ = 0xc0042700u;
    return ~a11;
}
using Funnel = uint32_t(__attribute__((sysv_abi)) *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                                      uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                                      uint32_t);

void TestWrapper() {
#ifdef _WIN32
    auto* code = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(code);
#else
    auto* code = static_cast<unsigned char*>(
        mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(code != MAP_FAILED);
#endif
    static const unsigned char prologue[] = {0x48, 0x89, 0xc0, 0x48, 0x89, 0xc0}; // mov rax, rax twice
    const unsigned n = spartanport_funnel_wrapper(code, code + 256, prologue, sizeof(prologue),
                                                  reinterpret_cast<uintptr_t>(&Original),
                                                  reinterpret_cast<uintptr_t>(&spartanport_mesh_begin),
                                                  reinterpret_cast<uintptr_t>(&spartanport_mesh_end),
                                                  SPARTAN_MESH_STACK_ARGS);
    assert(n < 256);
    const auto funnel = reinterpret_cast<Funnel>(code);
    FakeCb cb{0, block_a + 64, block_a, &NewBlock, 0x1234};

    // Bit clear: the original runs, nothing else is written.
    runtime_disabled_optimizations = 0;
    assert(funnel(reinterpret_cast<uintptr_t>(&cb), 2, 3, 4, 5, 6, 7, 8, 9, 10, 0x0f) == ~0x0fu);
    for (int i = 1; i < 11; ++i) assert(seen[i] == uintptr_t(i + 1) || (i == 10 && seen[i] == 0x0f));
    assert(seen[0] == reinterpret_cast<uintptr_t>(&cb));
    assert((seen_frame & 15) == 0);
    assert(cb.cursor == block_a + 1 && block_a[0] == 0xc0042700u);

    // Bit set: begin marker, the draw, end marker with the same key.
    runtime_disabled_optimizations = SPARTAN_NATIVE_MESH_BIT;
    assert(funnel(reinterpret_cast<uintptr_t>(&cb), 2, 3, 4, 5, 6, 7, 8, 9, 10, 0xf0) == ~0xf0u);
    assert((seen_frame & 15) == 0 && seen[9] == 10 && seen[10] == 0xf0);
    const uint32_t* m = block_a + 1;
    const uint64_t key = spartanport_mesh_key(2, 4, 5) | 1;
    assert(m[0] == 0xc0021000u && m[1] == SPARTAN_MESH_BEGIN_MAGIC && m[2] == uint32_t(key) &&
           m[3] == uint32_t(key >> 32));
    assert(m[4] == 0xc0042700u);
    assert(m[5] == 0xc0021000u && m[6] == SPARTAN_MESH_END_MAGIC && m[7] == uint32_t(key));
    assert(cb.cursor == block_a + 10);

    // No room: the space callback gives a new block.
    cb.end = cb.cursor + 2;
    funnel(reinterpret_cast<uintptr_t>(&cb), 2, 3, 4, 5, 6, 7, 8, 9, 10, 0);
    assert(space_calls >= 1 && block_b[1] == SPARTAN_MESH_BEGIN_MAGIC);
#ifdef _WIN32
    VirtualFree(code, 0, MEM_RELEASE);
#else
    munmap(code, 4096);
#endif
    std::puts("native-mesh-test: wrapper OK");
}

// The rectangle funnel: four register arguments, no stack arguments. The context is the command
// buffer and holds the engine's stage states and current pixel shader object.
alignas(16) unsigned char rect_ctx[0x500];
alignas(256) uint32_t ps_code[64];
struct FakePs {
    uint64_t unused;
    uint32_t lo, hi;
} fake_ps;
uintptr_t rect_seen[4];
uintptr_t rect_frame;
__attribute__((sysv_abi, noinline)) void RectOriginal(uintptr_t ctx, uintptr_t prim, uintptr_t data,
                                                      uintptr_t bytes) {
    const uintptr_t args[4] = {ctx, prim, data, bytes};
    std::memcpy(rect_seen, args, sizeof(args));
    rect_frame = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    auto* c = reinterpret_cast<FakeCb*>(ctx);
    *c->cursor++ = 0xc0042d00u;
}
using Rect = void(__attribute__((sysv_abi)) *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);

template <typename T>
void Put(unsigned char* base, size_t at, T value) {
    std::memcpy(base + at, &value, sizeof(value));
}

void TestRectWrapper() {
#ifdef _WIN32
    auto* code = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(code);
#else
    auto* code = static_cast<unsigned char*>(
        mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(code != MAP_FAILED);
#endif
    static const unsigned char prologue[] = {0x48, 0x89, 0xc0, 0x48, 0x89, 0xc0};
    const unsigned n = spartanport_funnel_wrapper(code, code + 256, prologue, sizeof(prologue),
                                                  reinterpret_cast<uintptr_t>(&RectOriginal),
                                                  reinterpret_cast<uintptr_t>(&spartanport_rect_begin),
                                                  reinterpret_cast<uintptr_t>(&spartanport_rect_end), 0);
    assert(n < 256);
    const auto rect = reinterpret_cast<Rect>(code);
    // Pixel shader code: s_mov_b32 vcc_hi, 3, then the footer 32 bytes in with the bloom
    // upsample's hash.
    ps_code[0] = 0xbeeb03ffu;
    ps_code[1] = 3;
    std::memcpy(&ps_code[8], "OrbShdr", 7);
    const uint64_t hash = 0xd19858a2525ec988ull;
    std::memcpy(&ps_code[12], &hash, 8);
    const auto code_address = reinterpret_cast<uintptr_t>(ps_code);
    fake_ps = {0, uint32_t(code_address >> 8), uint32_t(code_address >> 40)};
    FakeCb cb{0, block_a + 64, block_a, &NewBlock, 0x1234};
    std::memcpy(rect_ctx, &cb, sizeof(cb));
    Put(rect_ctx, SPARTAN_RECT_PS, reinterpret_cast<uintptr_t>(&fake_ps));
    const auto ctx = reinterpret_cast<uintptr_t>(rect_ctx);
    auto* c = reinterpret_cast<FakeCb*>(rect_ctx);
    float vertices[15];
    for (int i = 0; i < 15; ++i) vertices[i] = float(i);

    // Bit clear: the original runs, nothing else is written.
    runtime_disabled_optimizations = 0;
    rect(ctx, 4, reinterpret_cast<uintptr_t>(vertices), sizeof(vertices));
    assert(rect_seen[0] == ctx && rect_seen[1] == 4 && rect_seen[3] == sizeof(vertices));
    assert((rect_frame & 15) == 0 && c->cursor == block_a + 1);

    // Bit set, native pass: begin marker with the entry's sequence, the draw, end marker.
    runtime_disabled_optimizations = SPARTAN_NATIVE_MESH_BIT;
    rect(ctx, 4, reinterpret_cast<uintptr_t>(vertices), sizeof(vertices));
    assert((rect_frame & 15) == 0 && rect_seen[3] == sizeof(vertices));
    const uint32_t* m = block_a + 1;
    assert(m[0] == 0xc0021000u && m[1] == SPARTAN_RECT_BEGIN_MAGIC && m[2] == 1 && m[3] == 0);
    assert(m[4] == 0xc0042d00u);
    assert(m[5] == 0xc0021000u && m[6] == SPARTAN_RECT_END_MAGIC && m[7] == 1);
    assert(c->cursor == block_a + 10);
    SpartanNativeRect entry;
    assert(spartanport_native_take(&spartanport_native_queue, 0, &entry));
    assert(entry.pass == SPARTAN_NATIVE_BLOOM_UPSAMPLE && entry.ps_hash == hash && entry.primitive == 4);
    assert(entry.vertex_bytes == sizeof(vertices) && !std::memcmp(entry.vertices, vertices, sizeof(vertices)));
    assert(!spartanport_native_take(&spartanport_native_queue, 1, &entry)); // not handed out

    // Another pixel shader: the engine's commands only.
    std::memset(&ps_code[12], 0, 8);
    rect(ctx, 4, reinterpret_cast<uintptr_t>(vertices), sizeof(vertices));
    assert(c->cursor == block_a + 11 && block_a[10] == 0xc0042d00u);
#ifdef _WIN32
    VirtualFree(code, 0, MEM_RELEASE);
#else
    munmap(code, 4096);
#endif
    std::puts("native-mesh-test: rectangle wrapper OK");
}

// The engine mesh hook: the kind from the material's shader objects, the bones from the skeleton.
alignas(256) uint32_t mesh_code[2][64]; // vertex, pixel
alignas(16) unsigned char material[0x100], instance[0x80], skeleton[0x120];

void TestEngineMesh() {
#ifdef _WIN32
    auto* code = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    assert(code);
#else
    auto* code = static_cast<unsigned char*>(
        mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(code != MAP_FAILED);
#endif
    static const unsigned char prologue[] = {0x48, 0x89, 0xc0, 0x48, 0x89, 0xc0};
    const unsigned n = spartanport_funnel_wrapper(code, code + 256, prologue, sizeof(prologue),
                                                  reinterpret_cast<uintptr_t>(&Original),
                                                  reinterpret_cast<uintptr_t>(&spartanport_nmesh_begin),
                                                  reinterpret_cast<uintptr_t>(&spartanport_nmesh_end),
                                                  SPARTAN_MESH_STACK_ARGS);
    assert(n < 256);
    const auto funnel = reinterpret_cast<Funnel>(code);
    // The velocity pair; this test puts its shader objects at +0xa0 and +0xc0 of the material.
    const uint64_t hashes[2] = {0xd0b03eeba10c6e6bull, 0xd0b03eebc03ffde3ull};
    for (unsigned s = 0; s < 2; ++s) {
        mesh_code[s][0] = 0xbeeb03ffu;
        mesh_code[s][1] = 3;
        std::memcpy(&mesh_code[s][8], "OrbShdr", 7);
        std::memcpy(&mesh_code[s][12], &hashes[s], 8);
        const auto code_address = reinterpret_cast<uintptr_t>(mesh_code[s]);
        const size_t field = 0x84 + 4 * s, object = 0xa0 + 0x20 * s;
        Put(material, object, FakePs{0, uint32_t(code_address >> 8), uint32_t(code_address >> 40)});
        Put(material, field, int32_t(object - field));
    }
    const uint64_t palette = 0x7f0012345600ull; // copied, never read
    Put(instance, 0x68, reinterpret_cast<uintptr_t>(skeleton));
    Put(skeleton, 0xa0, palette);
    Put(skeleton, 0x11e, uint16_t(37));
    FakeCb cb{0, block_a + 64, block_a, &NewBlock, 0x1234};
    const auto cb_address = reinterpret_cast<uintptr_t>(&cb);
    const auto material_address = reinterpret_cast<uintptr_t>(material);

    // Bit set: begin marker with the entry's sequence + 1, the draw, end marker with the same.
    runtime_disabled_optimizations = SPARTAN_NATIVE_MESH_BIT;
    assert(funnel(cb_address, 2, reinterpret_cast<uintptr_t>(instance), material_address, 5, 6, 7, 8, 9, 10,
                  0xf0) == ~0xf0u);
    const uint32_t* m = block_a;
    const uint64_t key = m[2] | uint64_t(m[3]) << 32;
    assert(m[0] == 0xc0021000u && m[1] == SPARTAN_NMESH_BEGIN_MAGIC && key);
    assert(m[4] == 0xc0042700u);
    assert(m[5] == 0xc0021000u && m[6] == SPARTAN_NMESH_END_MAGIC && m[7] == uint32_t(key) &&
           m[8] == uint32_t(key >> 32));
    assert(cb.cursor == block_a + 9);
    SpartanNativeRect entry;
    assert(spartanport_native_take(&spartanport_native_queue, key - 1, &entry));
    assert(entry.mesh_kind == SPARTAN_NATIVE_VELOCITY && entry.bone_count == 37 && entry.bones == palette);

    // No vertex shader object and no instance: a material call without bones.
    Put(material, 0x84, int32_t(0));
    assert(funnel(cb_address, 2, 0, material_address, 5, 6, 7, 8, 9, 10, 0xf0) == ~0xf0u);
    m = block_a + 9;
    assert(m[1] == SPARTAN_NMESH_BEGIN_MAGIC && m[2] == uint32_t(key + 1) && m[4] == 0xc0042700u);
    assert(m[6] == SPARTAN_NMESH_END_MAGIC && m[7] == uint32_t(key + 1) && cb.cursor == block_a + 18);
    assert(spartanport_native_take(&spartanport_native_queue, key, &entry));
    assert(entry.mesh_kind == SPARTAN_NATIVE_MATERIAL && entry.bone_count == 0 && entry.bones == 0);

    // A whole ring later the first entry was overwritten: its draws go through the emulation.
    for (unsigned i = 0; i < SPARTAN_NATIVE_QUEUE_SIZE; ++i) {
        uint64_t seq;
        SpartanNativeRect* e = spartanport_native_reserve(&spartanport_native_queue, &seq);
        spartanport_native_publish(e, seq);
    }
    assert(!spartanport_native_take(&spartanport_native_queue, key - 1, &entry));
    assert(spartanport_native_take(&spartanport_native_queue, key - 1 + SPARTAN_NATIVE_QUEUE_SIZE, &entry));
#ifdef _WIN32
    VirtualFree(code, 0, MEM_RELEASE);
#else
    munmap(code, 4096);
#endif
    std::puts("native-mesh-test: engine mesh OK");
}

void TestAnalysis() {
    using namespace SpartanMeshRanges;
    // SET_SH_REG 0x4c with two dwords, then DrawIndex2.
    uint32_t range[] = {0xc0027600u, 0x4c, 0x1000, 0x2000, 0xc0042700u, 3, 0, 0, 3, 0};
    Tracker t;
    t.Begin(range, range, 7);
    t.End(range + 10, range, 7);
    t.Begin(range, range, 7);
    t.End(range + 10, range, 7);
    assert(t.analysis.ranges == 2 && t.analysis.new_keys == 1 && t.analysis.identical == 1);
    assert(t.analysis.draws == 2);
    range[3] = 0x3000; // the second user data dword changes per instance
    t.Begin(range, range, 7);
    t.End(range + 10, range, 7);
    assert(t.analysis.same_length == 2 && t.analysis.identical == 1 && t.analysis.changed_dwords == 1);
    assert(t.analysis.changed_slots.at(Slot(0x76, 0x4d)) == 1);
    // A range split across blocks, and an end without a begin, are not measured.
    t.Begin(range, range, 7);
    t.End(range + 10, range + 1, 7);
    t.End(range + 10, range, 7);
    assert(t.analysis.unpaired == 2 && t.analysis.ranges == 3);
    t.Report(stdout, 1);
    assert(t.analysis.ranges == 0 && t.analysis.Keys() == 1);
    std::puts("native-mesh-test: analysis OK");
}

void TestDepthKind() {
    assert(spartanport_native_depth_kind(0xaed40011d135bdf8ull, 0xaed40011eb5259f3ull) == SPARTAN_DEPTH_PREPASS_A);
    assert(spartanport_native_depth_kind(0xa80c854a850abe7dull, 0xa80c854a2e2637eaull) == SPARTAN_DEPTH_SHADOW);
    // Swapped stages and a full-screen depth fill stay emulated; the alpha-tested pairs have their own kinds.
    assert(spartanport_native_depth_kind(0xaed40011eb5259f3ull, 0xaed40011d135bdf8ull) == SPARTAN_DEPTH_NONE);
    assert(spartanport_native_depth_kind(0x71f89d938b222cc9ull, 0x71f89d932abf2a24ull) == SPARTAN_DEPTH_PREPASS_ALPHA);
    assert(spartanport_native_depth_kind(0xabe928354c3bfeaaull, 0xabe928359486ad3dull) == SPARTAN_DEPTH_SHADOW_ALPHA);
    assert(spartanport_native_depth_kind(0, 0x2bde139b2d7fe5beull) == SPARTAN_DEPTH_NONE);
    std::puts("native-mesh-test: depth kinds OK");
}

void SetEnv(const char* name, const char* value) { // nullptr: unset
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    value ? setenv(name, value, 1) : unsetenv(name);
#endif
}

void TestSwitch() {
    // Unset, a switch follows the launcher's native renderer switch; its own variable wins.
    SetEnv("SPARTAN_NATIVE_RENDERER", nullptr);
    SetEnv("SPARTAN_NATIVE_MSAA", nullptr);
    assert(!spartanport_native_switch("SPARTAN_NATIVE_MSAA", "1"));
    SetEnv("SPARTAN_NATIVE_RENDERER", "1");
    assert(!std::strcmp(spartanport_native_switch("SPARTAN_NATIVE_MSAA", "1"), "1"));
    assert(!std::strcmp(spartanport_native_switch("SPARTAN_NATIVE_FULLSCREEN", "2"), "2"));
    SetEnv("SPARTAN_NATIVE_MSAA", "0");
    assert(!std::strcmp(spartanport_native_switch("SPARTAN_NATIVE_MSAA", "1"), "0"));
    SetEnv("SPARTAN_NATIVE_RENDERER", "0");
    SetEnv("SPARTAN_NATIVE_MSAA", nullptr);
    assert(!spartanport_native_switch("SPARTAN_NATIVE_MSAA", "1"));
    SetEnv("SPARTAN_NATIVE_RENDERER", nullptr);
    std::puts("native-mesh-test: switch OK");
}
} // namespace

int main() {
    TestSwitch();
    TestDepthKind();
    TestWrapper();
    TestRectWrapper();
    TestEngineMesh(); // after the rectangle test, which expects the queue's first sequences
    TestAnalysis();
    return 0;
}
