// Ola Vision Test (brain test 1.1): a small vision AI (llama.cpp + mtmd) inside a PS4 mini app.
//
// Step 2 of Ola Assistant. It answers: can the AI look at a PS4 screenshot, and how fast?
//   - loads the language model and its vision part from /data/ola/models
//       (the .gguf whose name has "mmproj" in it is the vision part)
//   - finds your newest Share screenshot in /user/av_contents/photo (or /data/ola/test.jpg)
//   - asks the AI what is happening and what to do next
//   - writes everything to /data/ola/brain_run<N>.txt, shows a summary and closes
// Without a vision file or a screenshot it falls back to the text-only test from 1.0.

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
#include "mtmd.h"
#include "mtmd-helper.h"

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
static const char *PHOTO_DIR = "/user/av_contents/photo";
static const int THREADS = 6;
static const int IMAGE_MAX_TOKENS = 256;   // caps how many pieces a screenshot becomes (speed)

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

static void llama_log_cb(enum ggml_log_level level, const char *text, void *)
{
    if (level == GGML_LOG_LEVEL_DEBUG) return;
    logf("%s", text);
}

static std::string lower(std::string s) { std::transform(s.begin(), s.end(), s.begin(), ::tolower); return s; }

// First .gguf in MODEL_DIR whose name does / doesn't contain "mmproj".
static std::string find_gguf(bool want_mmproj)
{
    std::vector<std::string> names;
    if (DIR *d = opendir(MODEL_DIR)) {
        while (dirent *e = readdir(d)) {
            std::string n = e->d_name, low = lower(n);
            if (low.size() < 6 || low.substr(low.size() - 5) != ".gguf") continue;
            if ((low.find("mmproj") != std::string::npos) != want_mmproj) continue;
            names.push_back(n);
        }
        closedir(d);
    }
    if (names.empty()) return "";
    std::sort(names.begin(), names.end());
    return std::string(MODEL_DIR) + "/" + names[0];
}

static bool is_image(const std::string &n)
{
    std::string l = lower(n);
    auto ends = [&](const char *x) { size_t k = strlen(x); return l.size() >= k && l.compare(l.size() - k, k, x) == 0; };
    return ends(".jpg") || ends(".jpeg") || ends(".png");
}

// Newest image file under `dir` (searched a few folders deep).
static void newest_image(const std::string &dir, int depth, std::string &best, time_t &best_t)
{
    if (depth > 5) return;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::string p = dir + "/" + e->d_name;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) newest_image(p, depth + 1, best, best_t);
        else if (is_image(e->d_name) && st.st_mtime >= best_t) { best = p; best_t = st.st_mtime; }
    }
    closedir(d);
}

static int generate(llama_context *ctx, const llama_vocab *vocab, int max_new, std::string &out, double &secs)
{
    llama_sampler *smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(smpl, llama_sampler_init_penalties(llama_vocab_n_tokens(vocab), 64, 1.1f, 0.0f, 0.0f));
    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());
    int n = 0;
    double t = now_s();
    for (; n < max_new; n++) {
        llama_token tok = llama_sampler_sample(smpl, ctx, -1);
        if (llama_vocab_is_eog(vocab, tok)) break;
        char buf[256];
        int m = llama_token_to_piece(vocab, tok, buf, sizeof(buf), 0, false);
        if (m > 0) out.append(buf, m);
        if (llama_decode(ctx, llama_batch_get_one(&tok, 1)) != 0) { logf("decode failed at token %d\n", n); break; }
    }
    secs = now_s() - t;
    llama_sampler_free(smpl);
    return n;
}

static const char *SYSTEM =
    "<|im_start|>system\nYou are Ola, a friendly game guide that lives inside a PS4. "
    "The player is stuck and sent you a screenshot of their game. Say briefly what you see, "
    "then give one clear tip on what to do next. Keep it under 60 words.<|im_end|>\n";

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
    logf("Ola Vision Test 1.1, run %d\n(write down whether a game was paused behind this run)\n\n", run);

    std::string model_path = find_gguf(false), mmproj_path = find_gguf(true);
    if (model_path.empty()) finish("Ola Vision Test: no model found.\nPut the .gguf files in /data/ola/models over FTP.");
    logf("model:  %s\nvision: %s\n", model_path.c_str(), mmproj_path.empty() ? "(none)" : mmproj_path.c_str());

    std::string shot;
    time_t shot_t = 0;
    newest_image(PHOTO_DIR, 0, shot, shot_t);
    struct stat tst;
    if (shot.empty() && stat("/data/ola/test.jpg", &tst) == 0) shot = "/data/ola/test.jpg";
    logf("screenshot: %s\n", shot.empty() ? "(none found)" : shot.c_str());

    notify("Ola Vision Test: loading the AI...\nThis takes up to a minute. Don't close it.");

    uint64_t arena = ola_arena_init(768, 32);
    logf("direct-memory arena: %.0f MiB\n\n", mib(arena));

    llama_log_set(llama_log_cb, nullptr);
    mtmd_helper_log_set(llama_log_cb, nullptr);
    llama_backend_init();

    llama_model_params mp = llama_model_default_params();
    mp.n_gpu_layers = 0;
    mp.load_mode = LLAMA_LOAD_MODE_NONE;   // mmap'd weights run ~13x slower on PS4 (PS4LM notes)

    double t0 = now_s();
    llama_model *model = llama_model_load_from_file(model_path.c_str(), mp);
    double load_s = now_s() - t0;
    if (!model) finish("Ola Vision Test: model failed to load.\nSend me the /data/ola/brain_run file.");
    logf("\nmodel loaded in %.1f s\n", load_s);

    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = 2048;
    cp.n_batch = 256;
    cp.n_ubatch = 128;        // 1.0 used 512: its 496 MiB work buffer spilled into system memory
    cp.n_threads = THREADS;
    cp.n_threads_batch = THREADS;
    llama_context *ctx = llama_init_from_model(model, cp);
    if (!ctx) finish("Ola Vision Test: context failed.\nSend me the /data/ola/brain_run file.");
    const llama_vocab *vocab = llama_model_get_vocab(model);

    mtmd_context *mctx = nullptr;
    double vload_s = 0;
    if (!mmproj_path.empty() && !shot.empty()) {
        mtmd_context_params vp = mtmd_context_params_default();
        vp.use_gpu = false;
        vp.n_threads = THREADS;
        vp.print_timings = true;
        vp.warmup = false;
        vp.image_max_tokens = IMAGE_MAX_TOKENS;
        double v0 = now_s();
        mctx = mtmd_init_from_file(mmproj_path.c_str(), model, vp);
        vload_s = now_s() - v0;
        logf("\nvision part %s in %.1f s\n", mctx ? "loaded" : "FAILED to load", vload_s);
    }

    uint64_t asz, aused, ablocks, afall;
    ola_arena_stats(&asz, &aused, &ablocks, &afall);
    logf("memory: %.0f of %.0f MiB direct used (%llu blocks), %.0f MiB system memory\n\n",
         mib(aused), mib(asz), (unsigned long long)ablocks, mib(afall));

    char msg[900];
    if (mctx) {
        // ---- vision run ----
        double tb = now_s();
        mtmd_helper_bitmap_wrapper bw = mtmd_helper_bitmap_init_from_file(mctx, shot.c_str(), false, mtmd_helper_init_opt_default());
        if (!bw.bitmap) finish("Ola Vision Test: couldn't open the screenshot.\nSend me the /data/ola/brain_run file.");
        logf("screenshot %ux%u decoded in %.2f s\n", mtmd_bitmap_get_nx(bw.bitmap), mtmd_bitmap_get_ny(bw.bitmap), now_s() - tb);

        std::string prompt = std::string(SYSTEM) + "<|im_start|>user\n" + mtmd_default_marker() +
                             "\nI'm stuck. What's happening here and what should I do next?<|im_end|>\n"
                             "<|im_start|>assistant\n<think>\n\n</think>\n\n";
        mtmd_input_text txt = { prompt.c_str(), prompt.size(), true, true };
        mtmd_input_chunks *chunks = mtmd_input_chunks_init();
        const mtmd_bitmap *bms[1] = { bw.bitmap };
        int tr = mtmd_tokenize(mctx, chunks, &txt, bms, 1);
        if (tr != 0) { logf("mtmd_tokenize failed: %d\n", tr); finish("Ola Vision Test: couldn't prepare the screenshot.\nSend me the /data/ola/brain_run file."); }

        double t_img = 0, t_txt = 0;
        int n_img = 0, n_txt = 0;
        llama_pos n_past = 0;
        size_t nc = mtmd_input_chunks_size(chunks);
        for (size_t i = 0; i < nc; i++) {
            const mtmd_input_chunk *ch = mtmd_input_chunks_get(chunks, i);
            bool is_img = mtmd_input_chunk_get_type(ch) == MTMD_INPUT_CHUNK_TYPE_IMAGE;
            int ntok = (int)mtmd_input_chunk_get_n_tokens(ch);
            double ts = now_s();
            llama_pos np = n_past;
            if (mtmd_helper_eval_chunk_single(mctx, ctx, ch, n_past, 0, cp.n_batch, i == nc - 1, &np) != 0) {
                logf("eval of chunk %zu failed\n", i);
                finish("Ola Vision Test: the AI failed reading the screenshot.\nSend me the /data/ola/brain_run file.");
            }
            n_past = np;
            double dt = now_s() - ts;
            if (is_img) { t_img += dt; n_img += ntok; } else { t_txt += dt; n_txt += ntok; }
        }
        logf("\nlooking at the screenshot: %d image tokens in %.1f s (vision encoder + reading)\n", n_img, t_img);
        logf("reading the text: %d tokens in %.1f s\n", n_txt, t_txt);

        std::string answer;
        double gen_s = 0;
        int n_gen = generate(ctx, vocab, 120, answer, gen_s);
        logf("writing: %d tokens in %.1f s = %.1f tokens/s\n\nANSWER:\n%s\n\n", n_gen, gen_s, gen_s > 0 ? n_gen / gen_s : 0, answer.c_str());

        double total = t_img + t_txt + gen_s;
        logf("TOTAL from screenshot to answer: %.1f s (plus %.1f s loading)\n", total, load_s + vload_s);
        snprintf(msg, sizeof(msg), "Ola Vision Test run %d: %.0f s per answer (+%.0f s loading)\n\"%s\"",
                 run, total, load_s + vload_s, answer.substr(0, 400).c_str());

        mtmd_input_chunks_free(chunks);
        mtmd_bitmap_free(bw.bitmap);
        mtmd_free(mctx);
    } else {
        // ---- text-only fallback ----
        std::string prompt = std::string(SYSTEM) + "<|im_start|>user\nI'm stuck in a fight with lots of enemies. Any tips?<|im_end|>\n"
                             "<|im_start|>assistant\n<think>\n\n</think>\n\n";
        std::vector<llama_token> toks(prompt.size() + 16);
        int n = llama_tokenize(vocab, prompt.c_str(), (int32_t)prompt.size(), toks.data(), (int32_t)toks.size(), true, true);
        if (n < 0) finish("Ola Vision Test: tokenize failed.");
        toks.resize(n);
        double ts = now_s();
        for (int i = 0; i < n; i += cp.n_batch) {
            int k = std::min<int>(cp.n_batch, n - i);
            if (llama_decode(ctx, llama_batch_get_one(toks.data() + i, k)) != 0) finish("Ola Vision Test: prompt failed.");
        }
        double pre = now_s() - ts;
        std::string answer;
        double gen_s = 0;
        int n_gen = generate(ctx, vocab, 80, answer, gen_s);
        logf("TEXT ONLY (%s missing)\nreading %d tokens in %.1f s, writing %d tokens in %.1f s\nANSWER:\n%s\n",
             mmproj_path.empty() ? "vision file" : "screenshot", n, pre, n_gen, gen_s, answer.c_str());
        snprintf(msg, sizeof(msg), "Ola Vision Test run %d: text only (%s missing)\n\"%s\"",
                 run, mmproj_path.empty() ? "vision file" : "screenshot", answer.substr(0, 300).c_str());
    }

    llama_free(ctx);
    llama_model_free(model);
    llama_backend_free();
    finish(msg);
}
