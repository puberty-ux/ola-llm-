// mem_probe 1.1: a GoldHEN plugin that measures how much GPU memory a game leaves free.
//
// Step 1 of the in-game assistant project. It answers one question per game:
// "Is there room for a small vision model (Qwen3.5-0.8B or 2B) while this game runs?"
//
// How it measures (two independent ways, so they check each other):
//   1. Map walks: every 2 seconds it reads the kernel's direct-memory map (the memory the GPU uses)
//      and records the free total, the biggest free block, and the 4 biggest blocks together.
//   2. Live tracking: it watches every direct-memory allocate/release the game makes, so the exact
//      peak is caught even if it only lasts a moment between two samples. It also counts any
//      allocation the game FAILED, which means the game was already out of memory.
//
// Files (one set per game, named by title ID, e.g. CUSA02299 = Spider-Man US):
//   /data/GoldHEN/mem_probe/<TITLEID>.log          one line every 2 s (CSV)
//   /data/GoldHEN/mem_probe/<TITLEID>_summary.txt  worst moments + verdict (updated live)
//
// Hold R1 + TOUCHPAD for 2 seconds: shows the numbers as a notification and writes a MARK line
// into the log, so you can tag moments ("big fight now") to find them later.
//
// It never allocates GPU memory and never changes the game's memory. The allocation hooks only
// count: every call goes straight through to the real function and its result is returned unchanged.

#include <Common.h>
#include <stdbool.h>
#include <time.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include "plugin_common.h"

#define PLUGIN_NAME "mem_probe"
#define PLUGIN_VER  "1.1"
#define LOG_DIR GOLDHEN_PATH "/" PLUGIN_NAME

attr_public const char *g_pluginName = PLUGIN_NAME;
attr_public const char *g_pluginDesc = "Logs how much GPU memory a game leaves free.";
attr_public const char *g_pluginAuth = "Ola LLM";
attr_public u32 g_pluginVersion = 0x00000110; // 1.10

// ---- settings -------------------------------------------------------------------------------
#define SAMPLE_MS        2000         // map walk every 2 s
#define START_DELAY_SEC  10           // first file write after the game has started
#define COMBO_HOLD_US    2000000ull   // hold the combo this long

#ifndef ORBIS_PAD_BUTTON_TOUCH_PAD
#define ORBIS_PAD_BUTTON_TOUCH_PAD 0x00100000
#endif
#define COMBO (ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD)

// GPU memory each model needs at 4-bit (weights incl. vision encoder + caches + work buffers).
// Qwen3.5-0.8B: 0.9B params -> ~0.5 GiB weights. Qwen3.5-2B: ~2.3B -> ~1.25 GiB weights.
#define NEED_08B (700ull << 20)   // ~0.7 GiB
#define NEED_2B  (1536ull << 20)  // ~1.5 GiB

// ---- kernel functions we read or watch --------------------------------------------------------
int32_t sceKernelAllocateDirectMemory(long searchStart, long searchEnd, size_t length, size_t alignment, int type, long *physAddrOut);
int32_t sceKernelReleaseDirectMemory(long start, size_t length);
HOOK_INIT(sceKernelAllocateDirectMemory);
HOOK_INIT(sceKernelReleaseDirectMemory);

typedef struct { uint64_t start, end; int32_t type; uint32_t pad; } DmemInfo;
_Static_assert(sizeof(DmemInfo) == 24, "DirectMemoryQuery ABI");

// ---- live tracking (written from the game's threads, so atomics only) -------------------------
static volatile int64_t  g_alloc_now = 0;     // bytes the game holds right now (from the hooks)
static volatile int64_t  g_alloc_peak = 0;    // the most it ever held
static volatile uint64_t g_n_alloc = 0, g_n_release = 0, g_n_fail = 0;
static volatile uint64_t g_biggest_alloc = 0; // largest single allocation
static volatile uint64_t g_pool = 0;

static void track_peak(int64_t now)
{
    int64_t p = __atomic_load_n(&g_alloc_peak, __ATOMIC_RELAXED);
    while (now > p && !__atomic_compare_exchange_n(&g_alloc_peak, &p, now, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

int32_t sceKernelAllocateDirectMemory_hook(long searchStart, long searchEnd, size_t length, size_t alignment, int type, long *physAddrOut)
{
    int32_t r = HOOK_CONTINUE(sceKernelAllocateDirectMemory, int32_t (*)(long, long, size_t, size_t, int, long *),
                              searchStart, searchEnd, length, alignment, type, physAddrOut);
    if (r == 0) {
        __atomic_add_fetch(&g_n_alloc, 1, __ATOMIC_RELAXED);
        track_peak(__atomic_add_fetch(&g_alloc_now, (int64_t)length, __ATOMIC_RELAXED));
        uint64_t b = __atomic_load_n(&g_biggest_alloc, __ATOMIC_RELAXED);
        while (length > b && !__atomic_compare_exchange_n(&g_biggest_alloc, &b, length, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    } else {
        __atomic_add_fetch(&g_n_fail, 1, __ATOMIC_RELAXED);
    }
    return r;
}

int32_t sceKernelReleaseDirectMemory_hook(long start, size_t length)
{
    int32_t r = HOOK_CONTINUE(sceKernelReleaseDirectMemory, int32_t (*)(long, size_t), start, length);
    if (r == 0) {
        __atomic_add_fetch(&g_n_release, 1, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&g_alloc_now, (int64_t)length, __ATOMIC_RELAXED);
    }
    return r;
}

// ---- map walk (read-only) ---------------------------------------------------------------------
typedef struct {
    uint64_t pool;          // all direct memory this process may use
    uint64_t free_total;    // sum of all free ranges
    uint64_t free_largest;  // biggest single free range (what one allocation can get)
    uint64_t free_top4;     // 4 biggest free ranges together (a model split into 4 pieces)
    uint32_t free_ranges;   // how many separate free ranges
    uint64_t flex_free;     // flexible (system) memory still available
    int32_t  query_rc;      // 0 = the map walk finished cleanly
} MemSample;

static void add_gap(MemSample *s, uint64_t gap, uint64_t top[4])
{
    if (!gap) return;
    s->free_total += gap;
    s->free_ranges++;
    if (gap > s->free_largest) s->free_largest = gap;
    for (int i = 0; i < 4; i++) {                       // keep the 4 biggest, largest first
        if (gap > top[i]) { for (int j = 3; j > i; j--) top[j] = top[j - 1]; top[i] = gap; break; }
    }
}

static void take_sample(MemSample *s)
{
    uint64_t top[4] = {0};
    memset(s, 0, sizeof(*s));
    s->pool = sceKernelGetDirectMemorySize();
    uint64_t pos = 0;
    for (int i = 0; i < 1024 && pos < s->pool; i++) {
        DmemInfo d = {0};
        int32_t r = sceKernelDirectMemoryQuery((off_t)pos, 1 /* next allocated range at or after pos */, &d, sizeof(d));
        if (r != 0) { add_gap(s, s->pool - pos, top); break; }          // nothing allocated after pos
        if (d.end <= pos || d.start >= d.end || d.end > s->pool) { s->query_rc = -1; break; }
        if (d.start > pos) add_gap(s, d.start - pos, top);
        pos = d.end;
    }
    s->free_top4 = top[0] + top[1] + top[2] + top[3];
    size_t flex = 0;
    if (((int32_t (*)(size_t *))(void *)sceKernelAvailableFlexibleMemorySize)(&flex) == 0) s->flex_free = flex;
}

static double mib(uint64_t b) { return (double)b / (1024.0 * 1024.0); }

static const char *verdict(uint64_t room)
{
    if (room >= NEED_2B)  return "2B model fits";
    if (room >= NEED_08B) return "0.8B model fits";
    return "no model fits";
}

// ---- state ------------------------------------------------------------------------------------
static char      g_title[16] = "UNKNOWN";
static bool      g_running = false;
static MemSample g_last;
static MemSample g_worst_largest, g_worst_top4, g_worst_total;   // each: the sample where that number was lowest
static bool      g_have_worst = false;
static uint64_t  g_samples = 0, g_marks = 0;
static uint64_t  g_t0 = 0;
static int64_t   g_baseline = 0;    // memory already in use when the plugin started (before the hooks)

static uint64_t secs(void) { return (sceKernelGetProcessTime() - g_t0) / 1000000ull; }

static void update_worst(void)
{
    if (!g_have_worst) { g_worst_largest = g_worst_top4 = g_worst_total = g_last; g_have_worst = true; return; }
    if (g_last.free_largest < g_worst_largest.free_largest) g_worst_largest = g_last;
    if (g_last.free_top4    < g_worst_top4.free_top4)       g_worst_top4 = g_last;
    if (g_last.free_total   < g_worst_total.free_total)     g_worst_total = g_last;
}

static void write_summary(void)
{
    char path[MAX_PATH_];
    snprintf(path, sizeof(path), LOG_DIR "/%s_summary.txt", g_title);
    FILE *f = fopen(path, "w");
    if (!f) return;

    int64_t peak = __atomic_load_n(&g_alloc_peak, __ATOMIC_RELAXED) + g_baseline;
    int64_t peak_free = (int64_t)g_last.pool - peak;
    if (peak_free < 0) peak_free = 0;
    uint64_t one_block = g_worst_largest.free_largest;
    uint64_t four_blocks = g_worst_top4.free_top4;

    fprintf(f,
        "mem_probe %s summary for %s\n"
        "%llu samples over %llu min, %llu marks\n\n"
        "VERDICT\n"
        "  one block (simplest engine):   %s  (%.0f MiB at the worst moment)\n"
        "  up to 4 blocks (split model):  %s  (%.0f MiB at the worst moment)\n"
        "  needs: ~%.0f MiB for Qwen3.5-0.8B, ~%.0f MiB for Qwen3.5-2B\n\n"
        "MAP WALKS (every %d s)\n"
        "  pool:          %.0f MiB\n"
        "  now:           free %.0f MiB, biggest block %.0f, 4 biggest %.0f, %u ranges, flexible %.0f\n"
        "  worst block:   %.0f MiB  (free total then %.0f)\n"
        "  worst 4 blocks:%.0f MiB\n"
        "  worst total:   %.0f MiB free\n\n"
        "LIVE TRACKING (every allocation the game made)\n"
        "  in use at start: %.0f MiB, peak in use: %.0f MiB -> lowest free: %.0f MiB\n"
        "  allocations: %llu, releases: %llu, biggest single: %.0f MiB\n"
        "  FAILED allocations: %llu%s\n",
        PLUGIN_VER, g_title,
        (unsigned long long)g_samples, (unsigned long long)(secs() / 60), (unsigned long long)g_marks,
        verdict(one_block), mib(one_block),
        verdict(four_blocks), mib(four_blocks),
        mib(NEED_08B), mib(NEED_2B),
        SAMPLE_MS / 1000,
        mib(g_last.pool),
        mib(g_last.free_total), mib(g_last.free_largest), mib(g_last.free_top4), g_last.free_ranges, mib(g_last.flex_free),
        mib(g_worst_largest.free_largest), mib(g_worst_largest.free_total),
        mib(g_worst_top4.free_top4),
        mib(g_worst_total.free_total),
        mib((uint64_t)g_baseline), mib((uint64_t)peak), mib((uint64_t)peak_free),
        (unsigned long long)g_n_alloc, (unsigned long long)g_n_release, mib(g_biggest_alloc),
        (unsigned long long)g_n_fail, g_n_fail ? "  (the game itself ran out of memory at times)" : "");
    fclose(f);
}

static void log_sample(FILE *log, const MemSample *s)
{
    if (!log) return;
    fprintf(log, "%llu,%.0f,%.0f,%.0f,%.0f,%u,%.0f,%.0f,%.0f,%llu,%d\n", (unsigned long long)secs(),
            mib(s->pool), mib(s->free_total), mib(s->free_largest), mib(s->free_top4), s->free_ranges, mib(s->flex_free),
            mib((uint64_t)(__atomic_load_n(&g_alloc_now, __ATOMIC_RELAXED) + g_baseline)),
            mib((uint64_t)(__atomic_load_n(&g_alloc_peak, __ATOMIC_RELAXED) + g_baseline)),
            (unsigned long long)g_n_fail, s->query_rc);
    fflush(log);
}

static void mark(FILE *log)
{
    g_marks++;
    if (log) { fprintf(log, "# MARK %llu at %llu s\n", (unsigned long long)g_marks, (unsigned long long)secs()); fflush(log); }
    Notify(TEX_ICON_SYSTEM,
        "mem_probe %s  mark %llu\nfree %.0f MiB, block %.0f, 4 blocks %.0f\nworst block %.0f: %s",
        g_title, (unsigned long long)g_marks, mib(g_last.free_total), mib(g_last.free_largest), mib(g_last.free_top4),
        mib(g_worst_largest.free_largest), verdict(g_worst_largest.free_largest));
}

// ---- controller -------------------------------------------------------------------------------
static int32_t open_pad(void)
{
    int32_t user = 0;
    OrbisUserServiceInitializeParams p;
    p.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    sceUserServiceInitialize(&p);                      // already initialised by the game: harmless
    if (sceUserServiceGetInitialUser(&user) != 0) return -1;
    int32_t h = scePadOpen(user, 0, 0, 0);
    if (h == ORBIS_PAD_ERROR_ALREADY_OPENED) h = scePadGetHandle(user, 0, 0);   // the game owns it: share
    return h;
}

// ---- main thread --------------------------------------------------------------------------------
static void *probe_thread(void *arg)
{
    (void)arg;
    sleep(START_DELAY_SEC);
    sceKernelMkdir(GOLDHEN_PATH, 0777);
    sceKernelMkdir(LOG_DIR, 0777);

    char path[MAX_PATH_];
    snprintf(path, sizeof(path), LOG_DIR "/%s.log", g_title);
    FILE *log = fopen(path, "a");
    if (log) {
        fprintf(log, "# mem_probe %s, new session %s, every %d ms\n"
                     "# seconds,pool_mib,free_total_mib,free_largest_mib,free_top4_mib,free_ranges,flex_free_mib,"
                     "inuse_now_mib,inuse_peak_mib,failed_allocs,query_rc\n",
                PLUGIN_VER, g_title, SAMPLE_MS);
        fflush(log);
    }

    scePadInit();
    int32_t pad = open_pad();
    uint64_t combo_since = 0, next_sample = 0, next_pad_try = 0;
    bool combo_fired = false;

    Notify(TEX_ICON_SYSTEM, "mem_probe %s running on %s\nHold R1 + TOUCHPAD 2 s to check / mark", PLUGIN_VER, g_title);

    while (g_running) {
        uint64_t now = sceKernelGetProcessTime();

        if (now >= next_sample) {
            take_sample(&g_last);
            g_samples++;
            update_worst();
            log_sample(log, &g_last);
            if (g_samples % 5 == 1) write_summary();      // every 10 s is plenty for the summary file
            next_sample = now + SAMPLE_MS * 1000ull;
        }

        if (pad > 0) {
            OrbisPadData d;
            if (scePadReadState(pad, &d) == 0 && d.connected) {
                if ((d.buttons & COMBO) == COMBO) {
                    if (!combo_since) combo_since = now;
                    if (!combo_fired && now - combo_since >= COMBO_HOLD_US) {
                        take_sample(&g_last);
                        update_worst();
                        mark(log);
                        write_summary();
                        combo_fired = true;
                    }
                } else { combo_since = 0; combo_fired = false; }
            }
        } else if (now >= next_pad_try) {
            pad = open_pad();                              // the controller may connect later
            next_pad_try = now + 5000000ull;
        }

        sceKernelUsleep(100000);   // 10 checks a second: light on the CPU
    }

    write_summary();
    if (log) fclose(log);
    scePthreadExit(NULL);
    return NULL;
}

s32 attr_public plugin_load(s32 argc, const char *argv[])
{
    final_printf("[GoldHEN] <%s\\Ver.0x%08x> %s\n", g_pluginName, g_pluginVersion, __func__);
    boot_ver();
    struct proc_info info;
    if (sys_sdk_proc_info(&info) == 0 && info.titleid[0]) {
        strncpy(g_title, info.titleid, sizeof(g_title) - 1);
        g_title[sizeof(g_title) - 1] = 0;
    }
    g_t0 = sceKernelGetProcessTime();

    // Baseline before the hooks: whatever is already allocated is counted once here.
    MemSample s;
    take_sample(&s);
    g_pool = s.pool;
    g_baseline = (int64_t)(s.pool - s.free_total);

    HOOK32(sceKernelAllocateDirectMemory);
    HOOK32(sceKernelReleaseDirectMemory);

    g_running = true;
    OrbisPthread t;
    scePthreadCreate(&t, NULL, probe_thread, NULL, "mem_probe");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[])
{
    g_running = false;
    UNHOOK(sceKernelAllocateDirectMemory);
    UNHOOK(sceKernelReleaseDirectMemory);
    return 0;
}

s32 attr_module_hidden module_start(s64 argc, const void *args) { return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { return 0; }
