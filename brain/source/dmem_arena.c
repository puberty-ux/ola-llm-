/* Puts llama.cpp's big buffers (model weights, KV cache, work buffers) into the PS4's fast
 * "direct" memory instead of regular system memory.
 *
 * Why: a mini app gets ~736 MiB of direct memory but only ~255 MiB of system memory that the
 * PS4 is happy to give. Taking more system memory works, but makes the console swap and lag
 * (seen in the Ola Mini Test and in PS4LM's notes). So weights go to direct memory first.
 *
 * How: ggml.c's ggml_aligned_malloc/ggml_aligned_free are renamed at build time to
 * ggml_aligned_malloc_sys/_free_sys (see the build workflow). These replacements hand out
 * big blocks from one direct-memory arena and fall back to the original for small ones or
 * when the arena is full. The arena is a simple bump allocator: frees inside it are ignored
 * unless it is the most recent block, which is fine for a load-once, run, exit app. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <orbis/libkernel.h>

void *ggml_aligned_malloc_sys(size_t size);
void ggml_aligned_free_sys(void *ptr, size_t size);

#define ARENA_MIN_BLOCK (1ull << 20)    /* only blocks of 1 MiB or more go to direct memory */
#define ARENA_ALIGN     64ull

static uint8_t *g_base = NULL;
static uint64_t g_size = 0, g_used = 0, g_last_off = 0, g_last_size = 0;
static off_t    g_phys = 0;
static uint64_t g_fallback_bytes = 0, g_arena_blocks = 0;

/* Reserve as much direct memory as possible, leaving `keep_mib` for the system. */
uint64_t ola_arena_init(uint64_t max_mib, uint64_t keep_mib)
{
    if (g_base) return g_size;
    uint64_t pool = sceKernelGetDirectMemorySize();
    uint64_t want = (max_mib << 20);
    if (pool > (keep_mib << 20) && want > pool - (keep_mib << 20)) want = pool - (keep_mib << 20);
    want &= ~((2ull << 20) - 1);
    for (; want >= (64ull << 20); want -= (32ull << 20)) {
        off_t phys = 0;
        if (sceKernelAllocateDirectMemory(0, (off_t)pool, want, 2ull << 20, ORBIS_KERNEL_WB_ONION, &phys) != 0) continue;
        void *va = NULL;
        if (sceKernelMapDirectMemory(&va, want, ORBIS_KERNEL_PROT_CPU_RW, 0, phys, 2ull << 20) != 0) {
            sceKernelReleaseDirectMemory(phys, want);
            continue;
        }
        g_base = (uint8_t *)va; g_size = want; g_phys = phys; g_used = 0;
        return g_size;
    }
    return 0;
}

void ola_arena_stats(uint64_t *size, uint64_t *used, uint64_t *blocks, uint64_t *fallback)
{
    if (size) *size = g_size;
    if (used) *used = g_used;
    if (blocks) *blocks = g_arena_blocks;
    if (fallback) *fallback = g_fallback_bytes;
}

void ola_arena_release(void)
{
    if (!g_base) return;
    sceKernelMunmap(g_base, g_size);
    sceKernelReleaseDirectMemory(g_phys, g_size);
    g_base = NULL; g_size = g_used = 0;
}

/* Last resort when posix_memalign fails (seen in shadPS4 for big blocks): plain malloc, aligned by
 * hand. These blocks are remembered so ggml_aligned_free can give them back correctly. */
#define MANUAL_MAX 64
static void *g_manual_aligned[MANUAL_MAX], *g_manual_raw[MANUAL_MAX];

static void *manual_alloc(size_t size)
{
    for (int i = 0; i < MANUAL_MAX; i++) {
        if (g_manual_aligned[i]) continue;
        void *raw = malloc(size + 64);
        if (!raw) return NULL;
        void *al = (void *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
        g_manual_raw[i] = raw;
        g_manual_aligned[i] = al;
        return al;
    }
    return NULL;
}

static int manual_free(void *ptr)
{
    for (int i = 0; i < MANUAL_MAX; i++)
        if (g_manual_aligned[i] == ptr) { free(g_manual_raw[i]); g_manual_aligned[i] = g_manual_raw[i] = NULL; return 1; }
    return 0;
}

void *ggml_aligned_malloc(size_t size)
{
    if (g_base && size >= ARENA_MIN_BLOCK) {
        uint64_t off = (g_used + ARENA_ALIGN - 1) & ~(ARENA_ALIGN - 1);
        if (off + size <= g_size) {
            g_last_off = off; g_last_size = size;
            g_used = off + size;
            g_arena_blocks++;
            return g_base + off;
        }
    }
    void *p = ggml_aligned_malloc_sys(size);
    if (!p) p = manual_alloc(size);
    if (p) g_fallback_bytes += size;
    return p;
}

void ggml_aligned_free(void *ptr, size_t size)
{
    if (!ptr) return;
    if (g_base && (uint8_t *)ptr >= g_base && (uint8_t *)ptr < g_base + g_size) {
        uint64_t off = (uint64_t)((uint8_t *)ptr - g_base);
        if (off == g_last_off && off + g_last_size == g_used) { g_used = off; g_last_size = 0; }  /* undo the latest block */
        return;
    }
    if (g_fallback_bytes >= size) g_fallback_bytes -= size;
    if (manual_free(ptr)) return;
    ggml_aligned_free_sys(ptr, size);
}
