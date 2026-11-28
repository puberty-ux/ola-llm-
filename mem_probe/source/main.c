// mem_probe: a GoldHEN plugin that measures how much GPU-usable memory a game leaves free.
//
// Step 1 of the in-game assistant project. It answers one question per game:
// "Is there room for a small vision model (Qwen3.5-0.8B or 2B) while this game runs?"
//
// What it does, and nothing more:
//   - Every 10 seconds it reads the console's direct-memory map (the memory the GPU uses) and the
//     flexible-memory budget, and appends one line to /data/GoldHEN/mem_probe/<TITLEID>.log
//   - It keeps the session's worst case (the least memory that was ever free) in
//     /data/GoldHEN/mem_probe/<TITLEID>_summary.txt
//   - Hold R1 + TOUCHPAD for 2 seconds to see the current numbers as a notification.
//
// It allocates nothing, hooks nothing and never touches the game's memory: it only asks the kernel
// for the memory map (the same read-only queries vcfg uses for its planner).

#include <Common.h>
#include <stdbool.h>
#include <time.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include "plugin_common.h"

#define PLUGIN_NAME "mem_probe"
#define LOG_DIR GOLDHEN_PATH "/" PLUGIN_NAME

attr_public const char *g_pluginName = PLUGIN_NAME;
attr_public const char *g_pluginDesc = "Logs how much GPU memory a game leaves free.";
attr_public const char *g_pluginAuth = "you + Claude";
attr_public u32 g_pluginVersion = 0x00000100; // 1.00

// ---- settings -------------------------------------------------------------------------------
#define SAMPLE_SECONDS   10
#define START_DELAY_SEC  15          // let the game boot before the first sample
#define COMBO_HOLD_US    2000000ull  // hold the combo this long

#ifndef ORBIS_PAD_BUTTON_TOUCH_PAD
#define ORBIS_PAD_BUTTON_TOUCH_PAD 0x00100000
#endif
#define COMBO (ORBIS_PAD_BUTTON_R1 | ORBIS_PAD_BUTTON_TOUCH_PAD)

// Rough memory each model would need on the GPU at 4-bit (weights + vision encoder + caches + buffers).
#define NEED_08B (700ull << 20)   // Qwen3.5-0.8B: ~0.7 GiB
#define NEED_2B  (1536ull << 20)  // Qwen3.5-2B:   ~1.5 GiB

// ---- kernel queries (read-only) -------------------------------------------------------------
// Layout matches the OpenOrbis declaration (checked the same way in vcfg).
typedef struct { uint64_t start, end; int32_t type; uint32_t pad; } DmemInfo;
_Static_assert(sizeof(DmemInfo) == 24, "DirectMemoryQuery ABI");

typedef struct {
    uint64_t pool;          // all direct memory this process may use
    uint64_t free_total;    // sum of all free ranges
    uint64_t free_largest;  // biggest single free range (what one allocation can get)
    uint32_t free_ranges;   // how many separate free ranges
    uint64_t flex_free;     // flexible (system) memory still available
    int32_t  query_rc;      // 0 = the map walk finished cleanly
} MemSample;

static void take_sample(MemSample *s)
{
    memset(s, 0, sizeof(*s));
    s->pool = sceKernelGetDirectMemorySize();
    uint64_t pos = 0;
    for (int i = 0; i < 512 && pos < s->pool; i++) {
        DmemInfo d = {0};
        int32_t r = sceKernelDirectMemoryQuery((off_t)pos, 1 /* next allocated range at or after pos */, &d, sizeof(d));
        if (r != 0) {                       // nothing allocated after pos: the rest is free
            uint64_t gap = s->pool - pos;
            if (gap) { s->free_total += gap; s->free_ranges++; if (gap > s->free_largest) s->free_largest = gap; }
            break;
        }
        if (d.end <= pos || d.start >= d.end || d.end > s->pool) { s->query_rc = -1; break; } // bad data: stop
        if (d.start > pos) {
            uint64_t gap = d.start - pos;
            s->free_total += gap; s->free_ranges++;
            if (gap > s->free_largest) s->free_largest = gap;
        }
        pos = d.end;
    }
    size_t flex = 0;
    if (((int32_t (*)(size_t *))(void *)sceKernelAvailableFlexibleMemorySize)(&flex) == 0) s->flex_free = flex;
}

static double mib(uint64_t b) { return (double)b / (1024.0 * 1024.0); }

static const char *verdict(uint64_t largest)
{
    if (largest >= NEED_2B)  return "2B model fits";
    if (largest >= NEED_08B) return "0.8B model fits";
    return "no model fits";
}

// ---- state ------------------------------------------------------------------------------------
static char     g_title[16] = "UNKNOWN";
static bool     g_running = false;
static MemSample g_last, g_worst;   // g_worst: lowest free_largest seen this session
static bool     g_have_worst = false;
static uint64_t g_samples = 0;
static uint64_t g_t0 = 0;

static void write_summary(void)
{
    char path[MAX_PATH_];
    snprintf(path, sizeof(path), LOG_DIR "/%s_summary.txt", g_title);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f,
        "mem_probe summary for %s\n"
        "samples: %llu over %llu minutes\n\n"
        "direct memory pool: %.0f MiB\n"
        "NOW   free total %.0f MiB, largest block %.0f MiB, %u ranges, flexible free %.0f MiB\n"
        "WORST free total %.0f MiB, largest block %.0f MiB, %u ranges, flexible free %.0f MiB\n\n"
        "verdict (worst case): %s\n"
        "(needs about %.0f MiB for Qwen3.5-0.8B, %.0f MiB for Qwen3.5-2B)\n",
        g_title, (unsigned long long)g_samples,
        (unsigned long long)((sceKernelGetProcessTime() - g_t0) / 60000000ull),
        mib(g_last.pool),
        mib(g_last.free_total), mib(g_last.free_largest), g_last.free_ranges, mib(g_last.flex_free),
        mib(g_worst.free_total), mib(g_worst.free_largest), g_worst.free_ranges, mib(g_worst.flex_free),
        verdict(g_worst.free_largest), mib(NEED_08B), mib(NEED_2B));
    fclose(f);
}

static void log_sample(FILE *log, const MemSample *s)
{
    if (!log) return;
    uint64_t sec = (sceKernelGetProcessTime() - g_t0) / 1000000ull;
    fprintf(log, "%llu,%.0f,%.0f,%.0f,%u,%.0f,%d\n", (unsigned long long)sec,
            mib(s->pool), mib(s->free_total), mib(s->free_largest), s->free_ranges, mib(s->flex_free), s->query_rc);
    fflush(log);
}

static void show_popup(void)
{
    Notify(TEX_ICON_SYSTEM,
        "mem_probe %s\nfree now: %.0f MiB (biggest %.0f)\nworst: %.0f MiB biggest\n%s",
        g_title, mib(g_last.free_total), mib(g_last.free_largest),
        mib(g_have_worst ? g_worst.free_largest : g_last.free_largest),
        verdict(g_have_worst ? g_worst.free_largest : g_last.free_largest));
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
        fprintf(log, "# new session %s, every %d s\n# seconds,pool_mib,free_total_mib,free_largest_mib,free_ranges,flex_free_mib,query_rc\n",
                g_title, SAMPLE_SECONDS);
        fflush(log);
    }

    scePadInit();
    int32_t pad = open_pad();
    uint64_t combo_since = 0, next_sample = 0;
    bool combo_fired = false;

    Notify(TEX_ICON_SYSTEM, "mem_probe running on %s\nHold R1 + TOUCHPAD 2 s for numbers", g_title);

    while (g_running) {
        uint64_t now = sceKernelGetProcessTime();

        if (now >= next_sample) {
            take_sample(&g_last);
            g_samples++;
            if (!g_have_worst || g_last.free_largest < g_worst.free_largest) { g_worst = g_last; g_have_worst = true; }
            log_sample(log, &g_last);
            write_summary();
            next_sample = now + SAMPLE_SECONDS * 1000000ull;
        }

        if (pad > 0) {
            OrbisPadData d;
            if (scePadReadState(pad, &d) == 0 && d.connected) {
                if ((d.buttons & COMBO) == COMBO) {
                    if (!combo_since) combo_since = now;
                    if (!combo_fired && now - combo_since >= COMBO_HOLD_US) {
                        take_sample(&g_last);
                        show_popup();
                        combo_fired = true;
                    }
                } else { combo_since = 0; combo_fired = false; }
            }
        } else if (g_samples % 6 == 0) {
            pad = open_pad();   // the controller may connect later
        }

        sceKernelUsleep(100000);   // 10 checks a second: light on the CPU
    }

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
    g_running = true;
    OrbisPthread t;
    scePthreadCreate(&t, NULL, probe_thread, NULL, "mem_probe");
    return 0;
}

s32 attr_public plugin_unload(s32 argc, const char *argv[])
{
    g_running = false;
    return 0;
}

s32 attr_module_hidden module_start(s64 argc, const void *args) { return 0; }
s32 attr_module_hidden module_stop(s64 argc, const void *args) { return 0; }
