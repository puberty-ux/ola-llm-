// Ola Brain Test: runs a small language model (llama.cpp) inside a PS4 mini app.
//
// Step 1 of Ola Assistant. It answers: does the AI engine run inside a mini app, and how fast?
//   - loads the first .gguf model in /data/ola/models (not an mmproj file)
//   - puts the model's memory in the fast direct-memory arena (dmem_arena.c)
//   - asks it a Spider-Man question, with 6 threads and then 4 threads
//   - writes everything to /data/ola/brain_run<N>.txt, shows a summary and closes
//
// Open it from the home screen, or with a game paused behind it (PS button).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <string>
#include <vector>
#include <algorithm>
#include <dirent.h>
#include <sys/stat.h>
#include <orbis/libkernel.h>

#include "llama.h"

extern "C" {
int sceSystemServiceLoadExec(const char *path, const char *args[]);
uint64_t ola_arena_init(uint64_t max_mib, uint64_t keep_mib);
void ola_arena_stats(uint64_t *size, uint64_t *used, uint64_t *blocks, uint64_t *fallback);
long ola_syscall(long num, ...);
}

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

static const char *OLA_DIR = "/data/ola";
static const char *MODEL_DIR = "/data/ola/models";

static FILE *g_log = nullptr;

static void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf(const char *fmt, ...)
{
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log);
}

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

[[noreturn]] static void finish(const char *msg)
{
    if (msg) notify(msg);
    if (g_log) { fclose(g_log); g_log = nullptr; }
    sceKernelUsleep(5 * 1000 * 1000);
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(1000 * 1000);
}

static double now_s() { return (double)sceKernelGetProcessTime() / 1e6; }
static double mib(uint64_t b) { return (double)b / (1024.0 * 1024.0); }

// llama.cpp's own log lines go into our file (useful when something fails on the console).
static void llama_log_cb(enum ggml_log_level level, const char *text, void *)
{
    if (level == GGML_LOG_LEVEL_DEBUG) return;
    logf("%s", text);
}

static std::string find_model()
{
    std::vector<std::string> names;
    if (DIR *d = opendir(MODEL_DIR)) {
        while (dirent *e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() < 6 || n.substr(n.size() - 5) != ".gguf") continue;
            std::string low = n;
            std::transform(low.begin(), low.end(), low.begin(), ::tolower);
            if (low.find("mmproj") != std::string::npos) continue;
            names.push_back(n);
        }
        closedir(d);
    }
    if (names.empty()) return "";
    std::sort(names.begin(), names.end());
    return std::string(MODEL_DIR) + "/" + names[0];
}

struct RunResult { int prompt_tokens = 0, gen_tokens = 0; double prefill_s = 0, gen_s = 0; std::string text; bool ok = false; };

static RunResult run_once(llama_context *ctx, const llama_vocab *vocab, const std::string &prompt, int threads, int max_new)
{
    RunResult r;
    llama_set_n_threads(ctx, threads, threads);
    llama_memory_clear(llama_get_memory(ctx), true);

    std::vector<llama_token> toks(prompt.size() + 16);
    int n = llama_tokenize(vocab, prompt.c_str(), (int32_t)prompt.size(), toks.data(), (int32_t)toks.size(), true, true);
    if (n < 0) { logf("tokenize failed (%d)\n", n); return r; }
    toks.resize(n);
    r.prompt_tokens = n;

    double t0 = now_s();
    if (llama_decode(ctx, llama_batch_get_one(toks.data(), n)) != 0) { logf("prompt decode failed\n"); return r; }
    r.prefill_s = now_s() - t0;

    llama_sampler *smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());

    double t1 = now_s();
    for (int i = 0; i < max_new; i++) {
        llama_token t = llama_sampler_sample(smpl, ctx, -1);
        if (llama_vocab_is_eog(vocab, t)) break;
        char buf[256];
        int m = llama_token_to_piece(vocab, t, buf, sizeof(buf), 0, false);
        if (m > 0) r.text.append(buf, m);
        r.gen_tokens++;
        if (llama_decode(ctx, llama_batch_get_one(&t, 1)) != 0) { logf("decode failed at token %d\n", i); break; }
    }
    r.gen_s = now_s() - t1;
    llama_sampler_free(smpl);
    r.ok = true;
    return r;
}

int main()
{
    static uint8_t jb_backup[512];
    ola_syscall(500, 2 /* GoldHEN jailbreak */, jb_backup);

    mkdir(OLA_DIR, 0777);
    mkdir(MODEL_DIR, 0777);

    int run = 1;
    if (FILE *c = fopen("/data/ola/brain_counter.txt", "r")) { if (fscanf(c, "%d", &run) == 1) run++; else run = 1; fclose(c); }
    if (FILE *c = fopen("/data/ola/brain_counter.txt", "w")) { fprintf(c, "%d\n", run); fclose(c); }
    char path[128];
    snprintf(path, sizeof(path), "/data/ola/brain_run%d.txt", run);
    g_log = fopen(path, "w");
    logf("Ola Brain Test 1.0, run %d\n(write down whether a game was paused behind this run)\n\n", run);

    std::string model_path = find_model();
    if (model_path.empty()) {
        logf("No model found in %s\n", MODEL_DIR);
        finish("Ola Brain Test: no model found.\nPut a .gguf file in /data/ola/models over FTP.");
    }
    logf("model: %s\n", model_path.c_str());
    notify("Ola Brain Test: loading the AI model...\nThis takes up to a minute. Don't close it.");

    // Fast memory first: keep 32 MiB of the mini app's direct memory for the system.
    uint64_t arena = ola_arena_init(768, 32);
    logf("direct-memory arena: %.0f MiB\n\n", mib(arena));

    llama_log_set(llama_log_cb, nullptr);
    llama_backend_init();

    llama_model_params mp = llama_model_default_params();
    mp.n_gpu_layers = 0;
    mp.load_mode = LLAMA_LOAD_MODE_NONE;  // read weights into memory: mmap'd weights run ~13x slower on PS4 (PS4LM notes)

    double t0 = now_s();
    llama_model *model = llama_model_load_from_file(model_path.c_str(), mp);
    double load_s = now_s() - t0;
    if (!model) {
        logf("\nmodel load FAILED after %.1f s\n", load_s);
        finish("Ola Brain Test: model failed to load.\nSend me /data/ola/brain_run file.");
    }
    logf("\nmodel loaded in %.1f s, size %.0f MiB\n", load_s, mib(llama_model_size(model)));

    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = 1024;
    cp.n_batch = 512;
    cp.n_ubatch = 512;
    cp.n_threads = 6;
    cp.n_threads_batch = 6;
    llama_context *ctx = llama_init_from_model(model, cp);
    if (!ctx) {
        logf("context creation FAILED\n");
        finish("Ola Brain Test: context failed.\nSend me /data/ola/brain_run file.");
    }
    const llama_vocab *vocab = llama_model_get_vocab(model);

    uint64_t asz, aused, ablocks, afall;
    ola_arena_stats(&asz, &aused, &ablocks, &afall);
    logf("memory: %.0f of %.0f MiB direct used (%llu blocks), %.0f MiB system memory\n\n",
         mib(aused), mib(asz), (unsigned long long)ablocks, mib(afall));

    // Qwen-style chat prompt with thinking switched off.
    const std::string prompt =
        "<|im_start|>system\nYou are Ola, a friendly game guide for Marvel's Spider-Man on PS4. "
        "Answer in at most 2 short sentences.<|im_end|>\n"
        "<|im_start|>user\nI'm stuck in a fight with lots of enemies. Any tips?<|im_end|>\n"
        "<|im_start|>assistant\n<think>\n\n</think>\n\n";

    char msg[700];
    RunResult best;
    double best_rate = 0;
    int best_threads = 0;
    const int thread_counts[] = { 6, 4 };
    for (int th : thread_counts) {
        RunResult r = run_once(ctx, vocab, prompt, th, 64);
        if (!r.ok) { logf("run with %d threads failed\n", th); continue; }
        double pre = r.prefill_s > 0 ? r.prompt_tokens / r.prefill_s : 0;
        double gen = r.gen_s > 0 ? r.gen_tokens / r.gen_s : 0;
        logf("== %d threads ==\n  reading: %d tokens in %.2f s = %.1f tokens/s\n  writing: %d tokens in %.2f s = %.1f tokens/s\n  answer: %s\n\n",
             th, r.prompt_tokens, r.prefill_s, pre, r.gen_tokens, r.gen_s, gen, r.text.c_str());
        if (gen > best_rate) { best_rate = gen; best = r; best_threads = th; }
    }

    if (best_threads == 0) finish("Ola Brain Test: the model ran into an error.\nSend me /data/ola/brain_run file.");

    double pre_rate = best.prefill_s > 0 ? best.prompt_tokens / best.prefill_s : 0;
    logf("BEST: %d threads, reading %.1f tok/s, writing %.1f tok/s, load %.1f s\n", best_threads, pre_rate, best_rate, load_s);

    std::string preview = best.text.substr(0, 160);
    snprintf(msg, sizeof(msg), "Ola Brain Test run %d: it works!\nload %.0f s, read %.0f tok/s, write %.1f tok/s (%d threads)\n\"%s\"",
             run, load_s, pre_rate, best_rate, best_threads, preview.c_str());

    llama_free(ctx);
    llama_model_free(model);
    llama_backend_free();
    finish(msg);
}
