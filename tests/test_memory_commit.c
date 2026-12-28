/* The guest memory pool when it takes the last of Windows' commit limit: the section is created
 * and its view is refused (src/runtime_memory.c). The full pool must come back reserved. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
static int refusals = 1;
static PVOID refuse_view(HANDLE s, HANDLE p, PVOID at, ULONG64 off, SIZE_T n, ULONG type, ULONG prot,
                         MEM_EXTENDED_PARAMETER *ext, ULONG count) {
    if (!at && refusals-- > 0) { SetLastError(ERROR_COMMITMENT_LIMIT); return NULL; }
    return MapViewOfFile3(s, p, at, off, n, type, prot, ext, count);
}
static BOOL plenty(MEMORYSTATUSEX *m) { m->ullAvailPageFile = UINT64_C(1) << 40; return TRUE; }
#define MapViewOfFile3 refuse_view
#define GlobalMemoryStatusEx plenty
#include "../src/runtime_memory.c"

int32_t *runtime_errno(void) { static int32_t value; return &value; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *name) {
    (void)table; (void)count; (void)name;
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    _putenv("SPARTAN_DMEM_MB=6144"); /* above the PS4's 5056, small enough to commit here */
    int64_t phys = -1;
    void *at = NULL;
    assert(!direct_allocate(0, (int64_t)POOL_SIZE, 1 << 20, 0, 0, &phys));
    assert(!direct_map(&at, 1 << 20, 3, 0, phys, 0));
    memset(at, 0x5a, 1 << 20);
    assert(refusals < 0 && commit_on_map && POOL_SIZE > RETAIL_POOL);
    puts("memory-commit-test ok");
    return 0;
}
