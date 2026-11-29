// Ola Mini Test: measures what a PS4 "mini app" gets while a game is paused behind it.
//
// Mini apps (param.sfo CATEGORY "gde", like Itemzflow and Apollo) open on top of a running game
// instead of closing it. The planned AI assistant would be one. This app answers:
//   - how much direct memory (fast RAM) can a mini app really allocate and use?
//   - how much flexible (system) memory?
//   - how many CPU cores does it get, and how fast are they?
//
// It writes the results to /data/GoldHEN/mem_probe/miniapp_run<N>.txt, shows a summary
// notification and closes itself. Everything it allocates is released before it exits.
// It only maps memory for the CPU (never for the GPU), which avoids the known freeze with
// GPU-visible mappings in gde apps.

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <orbis/libkernel.h>

int sceSystemServiceLoadExec(const char *path, const char *args[]);

#define OUT_DIR "/data/GoldHEN/mem_probe"

// ---- GoldHEN jailbreak (lets this app write to /data/GoldHEN) ----------------------------------
__asm__(
    ".intel_syntax noprefix\n"
    ".global ola_syscall\n"
    "ola_syscall:\n"
    "  mov rax, 0\n"
    "  mov r10, rcx\n"
    "  syscall\n"
    "  jb 1f\n"
    "  ret\n"
    "1:\n"
    "  mov rax, -1\n"
    "  ret\n"
    ".att_syntax prefix\n");
long ola_syscall(long num, ...);
static void goldhen_jailbreak(void) { static uint8_t backup[512]; ola_syscall(500, 2, backup); }

// ---- helpers ---------------------------------------------------------------------------------------
static void notify(const char *text)
{
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = NotificationRequest;
    req.useIconImageUri = 1;
    req.targetId = -1;
    strncpy(req.message, text, sizeof(req.message) - 1);
    strcpy(req.iconUri, "cxml://psnotification/tex_icon_system");
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static double mib(uint64_t b) { return (double)b / (1024.0 * 1024.0); }
static uint64_t now_us(void) { return sceKernelGetProcessTime(); }

static char g_report[8192];
static size_t g_len = 0;
static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(g_report + g_len, sizeof(g_report) - g_len, fmt, ap);
    va_end(ap);
    if (n > 0) g_len += (size_t)n < sizeof(g_report) - g_len ? (size_t)n : sizeof(g_report) - g_len - 1;
}

// ---- 1. direct memory ---------------------------------------------------------------------------
#define DCHUNK   (32ull << 20)     // 32 MiB pieces
#define DMAX     192               // stop at 6 GiB
typedef struct { off_t phys; void *va; } DPiece;
static DPiece g_d[DMAX];

typedef int32_t (*AvailFn)(off_t, off_t, size_t, off_t *, size_t *);

static uint64_t test_direct(uint64_t *pool_out, uint64_t *avail_out)
{
    uint64_t pool = sceKernelGetDirectMemorySize();
    off_t st = 0; size_t avail = 0;
    int32_t ar = ((AvailFn)(void *)sceKernelAvailableDirectMemorySize)(0, (off_t)pool, 0x10000, &st, &avail);
    *pool_out = pool;
    *avail_out = ar == 0 ? avail : 0;

    int n = 0;
    uint64_t got = 0;
    int32_t last_err = 0;
    for (; n < DMAX; n++) {
        off_t phys = 0;
        int32_t r = sceKernelAllocateDirectMemory(0, (off_t)pool, DCHUNK, 0x10000, ORBIS_KERNEL_WB_ONION, &phys);
        if (r != 0) { last_err = r; break; }
        void *va = NULL;
        r = sceKernelMapDirectMemory(&va, DCHUNK, ORBIS_KERNEL_PROT_CPU_RW, 0, phys, 0x10000);
        if (r != 0) { sceKernelReleaseDirectMemory(phys, DCHUNK); last_err = r; break; }
        for (uint64_t o = 0; o < DCHUNK; o += 16384) ((volatile uint8_t *)va)[o] = 1;   // really use it
        g_d[n].phys = phys; g_d[n].va = va;
        got += DCHUNK;
    }
    for (int i = 0; i < n; i++) { sceKernelMunmap(g_d[i].va, DCHUNK); sceKernelReleaseDirectMemory(g_d[i].phys, DCHUNK); }

    out("DIRECT MEMORY (fast RAM, what a GPU model would use)\n");
    out("  pool size reported:      %.0f MiB\n", mib(pool));
    out("  biggest free block:      %.0f MiB (query rc %d)\n", mib(*avail_out), ar);
    out("  really allocated+used:   %.0f MiB in %d x 32 MiB%s (stopped with 0x%08x)\n\n",
        mib(got), n, n == DMAX ? " (hit the 6 GiB test cap)" : "", (unsigned)last_err);
    return got;
}

// ---- 2. flexible memory --------------------------------------------------------------------------
#define FCHUNK (16ull << 20)
#define FMAX   192                 // stop at 3 GiB
static void *g_f[FMAX];

static uint64_t test_flexible(uint64_t *avail_out)
{
    size_t avail = 0;
    sceKernelAvailableFlexibleMemorySize(&avail);
    *avail_out = avail;

    int n = 0;
    for (; n < FMAX; n++) {
        void *p = mmap(NULL, FCHUNK, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (p == MAP_FAILED || !p) break;
        for (uint64_t o = 0; o < FCHUNK; o += 16384) ((volatile uint8_t *)p)[o] = 1;
        g_f[n] = p;
    }
    for (int i = 0; i < n; i++) munmap(g_f[i], FCHUNK);
    uint64_t got = (uint64_t)n * FCHUNK;

    out("FLEXIBLE MEMORY (regular system RAM)\n");
    out("  available reported:      %.0f MiB\n", mib(avail));
    out("  really allocated+used:   %.0f MiB%s\n\n", mib(got), n == FMAX ? " (hit the 3 GiB test cap)" : "");
    return got;
}

// ---- 3. CPU cores and speed -------------------------------------------------------------------------
#define VEC 4096
typedef struct { uint64_t iters; int id; volatile float sink; } Work;
static float g_a[8][VEC], g_b[8][VEC];

static void *cpu_worker(void *arg)
{
    Work *w = (Work *)arg;
    float *a = g_a[w->id & 7], *b = g_b[w->id & 7];   // each thread has its own arrays
    float acc0 = 0, acc1 = 0, acc2 = 0, acc3 = 0;
    for (uint64_t it = 0; it < w->iters; it++) {
        for (int i = 0; i < VEC; i += 4) {
            acc0 += a[i] * b[i]; acc1 += a[i + 1] * b[i + 1];
            acc2 += a[i + 2] * b[i + 2]; acc3 += a[i + 3] * b[i + 3];
        }
    }
    w->sink = acc0 + acc1 + acc2 + acc3;
    return NULL;
}

// Runs `threads` workers with the same work each; returns total GFLOPS.
static double run_cpu(int threads, uint64_t iters, double *secs_out)
{
    static Work w[8];
    OrbisPthread t[8];
    uint64_t t0 = now_us();
    for (int i = 0; i < threads; i++) {
        w[i].iters = iters;
        w[i].id = i;
        char name[16]; snprintf(name, sizeof(name), "ola_cpu%d", i);
        scePthreadCreate(&t[i], NULL, cpu_worker, &w[i], name);
    }
    for (int i = 0; i < threads; i++) scePthreadJoin(t[i], NULL);
    double secs = (double)(now_us() - t0) / 1e6;
    *secs_out = secs;
    double flops = 2.0 * VEC * (double)iters * threads;
    return secs > 0 ? flops / secs / 1e9 : 0;
}

static void test_cpu(double *best_gflops, double *cores_equiv)
{
    for (int k = 0; k < 8; k++) for (int i = 0; i < VEC; i++) { g_a[k][i] = 1.0f + i * 1e-6f; g_b[k][i] = 0.5f; }
    const uint64_t iters = 30000;   // about 0.25 GFLOP per thread
    static const int counts[] = { 1, 2, 3, 4, 6, 7 };
    double single = 0, best = 0;
    out("CPU (each thread does the same work; total speed shows how many cores we really get)\n");
    for (unsigned c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
        double secs = 0;
        double g = run_cpu(counts[c], iters, &secs);
        if (counts[c] == 1) single = g;
        if (g > best) best = g;
        out("  %d thread(s): %.2f GFLOPS total, %.2f s  (= %.1f cores worth)\n",
            counts[c], g, secs, single > 0 ? g / single : 0);
    }
    *best_gflops = best;
    *cores_equiv = single > 0 ? best / single : 0;
    out("\n");
}

// ---- main ---------------------------------------------------------------------------------------
int main(void)
{
    goldhen_jailbreak();
    notify("Ola Mini Test: measuring memory and CPU...\nTakes about 30 seconds. Don't close it.");

    mkdir("/data/GoldHEN", 0777);
    mkdir(OUT_DIR, 0777);

    // run counter so each run gets its own file
    int run = 1;
    FILE *c = fopen(OUT_DIR "/miniapp_counter.txt", "r");
    if (c) { if (fscanf(c, "%d", &run) != 1) run = 1; else run++; fclose(c); }
    c = fopen(OUT_DIR "/miniapp_counter.txt", "w");
    if (c) { fprintf(c, "%d\n", run); fclose(c); }

    out("Ola Mini Test 1.0, run %d\n", run);
    out("(write down whether a game was paused behind this run, and which one)\n\n");

    uint64_t pool = 0, davail = 0, favail = 0;
    double gflops = 0, cores = 0;
    uint64_t dgot = test_direct(&pool, &davail);
    uint64_t fgot = test_flexible(&favail);
    test_cpu(&gflops, &cores);

    uint64_t total = dgot + fgot;
    const char *fit =
        total >= (1300ull << 20) ? "Qwen3.5-0.8B (4-bit) + vision should fit" :
        total >= (700ull << 20)  ? "only a squeezed 0.8B (3-bit) or SmolVLM-256M fits" :
        total >= (350ull << 20)  ? "only SmolVLM-256M fits" :
                                   "too little memory for any vision model";
    out("VERDICT: %.0f MiB usable in total -> %s\n", mib(total), fit);

    char path[128];
    snprintf(path, sizeof(path), OUT_DIR "/miniapp_run%d.txt", run);
    FILE *f = fopen(path, "w");
    if (f) { fwrite(g_report, 1, g_len, f); fclose(f); }

    char msg[512];
    snprintf(msg, sizeof(msg),
             "Ola Mini Test run %d done\nfast RAM %.0f MiB, system RAM %.0f MiB\nCPU ~%.1f cores, %.1f GFLOPS\nSaved miniapp_run%d.txt",
             run, mib(dgot), mib(fgot), cores, gflops, run);
    notify(msg);

    sceKernelUsleep(5 * 1000 * 1000);
    sceSystemServiceLoadExec("exit", NULL);
    for (;;) sceKernelUsleep(1000 * 1000);
    return 0;
}
