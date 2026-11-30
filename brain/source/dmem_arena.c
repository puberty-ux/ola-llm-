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
 * when the arena is full. Inside the arena, blocks are kept in a small sorted table and a new
 * block takes the first gap that fits, so memory freed by llama.cpp (for example when it grows
 * its work buffer for the screenshot step) is reused instead of lost. */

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
static uint64_t g_size = 0, g_used = 0;
#define ARENA_MAX_BLOCKS 256
static struct { uint64_t off, size; } g_blk[ARENA_MAX_BLOCKS];   /* sorted by off */
static int g_nblk = 0;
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
    g_base = NULL; g_size = g_used = 0; g_nblk = 0;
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

/* first gap that fits; returns the offset or UINT64_MAX */
static uint64_t arena_take(uint64_t size)
{
    if (g_nblk >= ARENA_MAX_BLOCKS) return UINT64_MAX;
    uint64_t prev_end = 0;
    for (int i = 0; i <= g_nblk; i++) {
        uint64_t start = (prev_end + ARENA_ALIGN - 1) & ~(ARENA_ALIGN - 1);
        uint64_t limit = (i < g_nblk) ? g_blk[i].off : g_size;
        if (start + size <= limit) {
            memmove(&g_blk[i + 1], &g_blk[i], (size_t)(g_nblk - i) * sizeof(g_blk[0]));
            g_blk[i].off = start; g_blk[i].size = size;
            g_nblk++;
            g_used += size;
            g_arena_blocks++;
            return start;
        }
        if (i < g_nblk) prev_end = g_blk[i].off + g_blk[i].size;
    }
    return UINT64_MAX;
}

static void arena_give(uint64_t off)
{
    for (int i = 0; i < g_nblk; i++) {
        if (g_blk[i].off != off) continue;
        g_used -= g_blk[i].size;
        memmove(&g_blk[i], &g_blk[i + 1], (size_t)(g_nblk - i - 1) * sizeof(g_blk[0]));
        g_nblk--;
        if (g_arena_blocks) g_arena_blocks--;
        return;
    }
}

void *ggml_aligned_malloc(size_t size)
{
    if (g_base && size >= ARENA_MIN_BLOCK) {
        uint64_t off = arena_take(size);
        if (off != UINT64_MAX) return g_base + off;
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
        arena_give((uint64_t)((uint8_t *)ptr - g_base));
        return;
    }
    if (g_fallback_bytes >= size) g_fallback_bytes -= size;
    if (manual_free(ptr)) return;
    ggml_aligned_free_sys(ptr, size);
}
