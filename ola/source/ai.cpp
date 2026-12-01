#include "ai.h"

#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <set>
#include <dirent.h>
#include <sys/stat.h>
#include <orbis/libkernel.h>

#include "web.h"
#include "llama.h"
#include "mtmd.h"
#include "mtmd-helper.h"

extern "C" uint64_t ola_arena_init(uint64_t max_mib, uint64_t keep_mib);
extern "C" void ola_arena_stats(uint64_t *size, uint64_t *used, uint64_t *blocks, uint64_t *fallback);

static FILE *g_log_early();
static void log_memory(const char *when)
{
    FILE *f = g_log_early();
    if (!f) return;
    uint64_t size = 0, used = 0, blocks = 0, fb = 0;
    ola_arena_stats(&size, &used, &blocks, &fb);
    size_t flex = 0;
    sceKernelAvailableFlexibleMemorySize(&flex);
    fprintf(f, "[ola] memory %s: fast pool %llu MiB, used %llu MiB in %llu blocks, %llu MiB in normal memory; "
               "system memory still free %llu MiB\n", when,
            (unsigned long long)(size >> 20), (unsigned long long)(used >> 20), (unsigned long long)blocks,
            (unsigned long long)(fb >> 20), (unsigned long long)(flex >> 20));
    fflush(f);
}

Ai g_ai;

static const char *MODEL_DIR = "/data/ola/models";
static const char *PHOTO_DIR = "/user/av_contents/photo";
static const char *GUIDE_DIR = "/data/ola/guides";
static const int THREADS = 5;            // leave one core for the UI
static const int IMAGE_MAX_TOKENS = 256;

// ---- shared state --------------------------------------------------------------------------------
static std::mutex mu;
static std::condition_variable cv;
static std::string st_status = "Starting…";
static bool st_ready = false, st_vision = false, st_busy = false, st_done = true, st_has_job = false;
static std::string out_buf;
static Request job;
static std::atomic<bool> cancel_flag{false};
static std::vector<uint8_t> thumb;
static int thumb_w = 0, thumb_h = 0;
static bool thumb_ok = false;

static llama_model *model = nullptr;
static llama_context *lctx = nullptr;
static mtmd_context *mctx = nullptr;
static const llama_vocab *vocab = nullptr;
static FILE *g_log = nullptr;
static FILE *g_log_early() { return g_log; }

static void set_status(const std::string &s) { std::lock_guard<std::mutex> l(mu); st_status = s; }
static void emit(const std::string &s) { std::lock_guard<std::mutex> l(mu); out_buf += s; }

static void log_cb(enum ggml_log_level level, const char *text, void *)
{
    if (level == GGML_LOG_LEVEL_DEBUG || !g_log) return;
    fputs(text, g_log);
    fflush(g_log);
}

static std::string lower(std::string s) { std::transform(s.begin(), s.end(), s.begin(), ::tolower); return s; }

// Your own files in /data/ola/models win; otherwise use the models packed inside the PKG.
static std::string find_gguf_in(const std::string &dir, bool want_mmproj)
{
    std::vector<std::string> names;
    if (DIR *d = opendir(dir.c_str())) {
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
    return dir + "/" + names[0];
}

static std::string find_gguf(bool want_mmproj)
{
    std::string p = find_gguf_in(MODEL_DIR, want_mmproj);
    return p.empty() ? find_gguf_in("/app0/models", want_mmproj) : p;
}

// ---- screenshots --------------------------------------------------------------------------------
static bool is_image(const std::string &n)
{
    std::string l = lower(n);
    auto ends = [&](const char *x) { size_t k = strlen(x); return l.size() >= k && l.compare(l.size() - k, k, x) == 0; };
    return ends(".jpg") || ends(".jpeg") || ends(".png");
}

static void scan(const std::string &dir, const std::string &tid, int depth, Screenshot &best)
{
    if (depth > 5) return;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        std::string name = e->d_name, p = dir + "/" + name;
        struct stat st;
        if (stat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            // folders named like CUSA12345 tell us which game the screenshot is from
            std::string t = tid;
            if (name.size() == 9 && isalpha((unsigned char)name[0]) && isdigit((unsigned char)name[8])) t = name;
            scan(p, t, depth + 1, best);
        } else if (is_image(name) && (int64_t)st.st_mtime >= best.mtime) {
            best.path = p; best.title_id = tid; best.mtime = st.st_mtime;
        }
    }
    closedir(d);
}

Screenshot find_newest_screenshot()
{
    Screenshot s;
    scan(PHOTO_DIR, "", 0, s);
    struct stat st;
    if (s.path.empty() && stat("/data/ola/test.jpg", &st) == 0) { s.path = "/data/ola/test.jpg"; s.mtime = st.st_mtime; }
    if (s.path.empty() && stat("/app0/test/test.jpg", &st) == 0) { s.path = "/app0/test/test.jpg"; s.mtime = st.st_mtime; }  // emulator test image
    return s;
}

std::string game_name(const std::string &t)
{
    static const struct { const char *id, *name; } known[] = {
        { "CUSA02299", "Marvel's Spider-Man" }, { "CUSA11993", "Marvel's Spider-Man" }, { "CUSA11995", "Marvel's Spider-Man" },
        { "CUSA02819", "Ghost Recon Wildlands" }, { "CUSA04459", "Ghost Recon Wildlands" },
    };
    for (auto &k : known) if (t == k.id) return k.name;
    return "";
}

// ---- guide lookup: /data/ola/guides/<TITLEID>.txt, paragraphs split by blank lines -------------------
static std::set<std::string> words_of(const std::string &s)
{
    static const std::set<std::string> stop = { "the", "and", "you", "how", "what", "can", "for", "this", "that", "with",
                                                 "where", "should", "next", "are", "was", "have", "does", "get", "from" };
    std::set<std::string> w;
    std::string cur;
    for (char ch : s + " ") {
        if (isalnum((unsigned char)ch)) cur += (char)tolower((unsigned char)ch);
        else { if (cur.size() >= 3 && !stop.count(cur)) w.insert(cur); cur.clear(); }
    }
    return w;
}

static std::string notes_from(const std::string &path, const std::string &question, size_t max_paras, size_t max_chars)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return "";
    std::string all;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && all.size() < 2000000) all.append(buf, n);
    fclose(f);

    std::vector<std::string> paras;
    size_t p = 0;
    while (p < all.size()) {
        size_t e = all.find("\n\n", p);
        if (e == std::string::npos) e = all.size();
        if (e > p) paras.push_back(all.substr(p, e - p));
        p = e + 2;
    }
    auto q = words_of(question);
    std::vector<std::pair<int, size_t>> scored;
    for (size_t i = 0; i < paras.size(); i++) {
        int s = 0;
        for (auto &w : words_of(paras[i])) s += q.count(w);
        if (s > 0) scored.push_back({ s, i });
    }
    std::sort(scored.rbegin(), scored.rend());
    std::string notes;
    for (size_t k = 0; k < scored.size() && k < max_paras; k++) {
        if (notes.size() + paras[scored[k].second].size() > max_chars) break;
        notes += paras[scored[k].second] + "\n\n";
    }
    return notes;
}

static std::string guide_notes(const std::string &title_id, const std::string &question)
{
    if (title_id.empty()) return "";
    return notes_from(std::string(GUIDE_DIR) + "/" + title_id + ".txt", question, 2, 1500);
}

// Built-in PS4 facts (/app0/assets/knowledge/ps4.txt) plus the user's own /data/ola/guides/ps4.txt
static std::string ps4_notes(const std::string &question)
{
    std::string n = notes_from("/data/ola/guides/ps4.txt", question, 2, 1200);
    n += notes_from("/app0/assets/knowledge/ps4.txt", question, 3, 1800 - std::min<size_t>(n.size(), 1200));
    return n;
}

static const char *STYLE =
    " Write plain sentences: no Markdown, no ** or # symbols; for steps use short lines starting with '-'."
    " Only state facts you are sure about. If you are not sure, say so instead of guessing."
    " The player is on a PS4 with a DualShock 4 controller (no mouse or keyboard): name controller buttons like"
    " X, Circle, Square, Triangle, L1, R1, L2, R2, OPTIONS and the touchpad."
    " Don't help with pirating games.";

// ---- prompt -------------------------------------------------------------------------------------------
static std::string build_prompt(const Request &r, bool with_image, const std::string &web_ctx, bool web_failed)
{
    std::string game = game_name(r.title_id);
    std::string sys;
    if (r.mode == Mode::Game) {
        sys = "You are Ola, a friendly gaming assistant built into the player's PS4. ";
        sys += game.empty() ? "The player is playing a PS4 game. " : "The player is playing " + game + ". ";
        if (with_image) sys += "They sent a screenshot of their game. Look carefully at objective text, the map, menus, health and enemies. ";
        sys += "Give a short, practical tip (under 80 words). If you are not sure, say so and suggest what to check.";
        sys += STYLE;
        std::string notes = guide_notes(r.title_id, r.question);
        if (!notes.empty()) sys += "\nUse these notes from the player's game guide when they help:\n" + notes;
    } else {
        sys = "You are Ola, a friendly and helpful assistant that runs offline on the user's PS4 (jailbroken with GoldHEN). "
              "Help with questions about the PS4, games, homebrew and anything else. Explain technical things simply so anyone "
              "can follow. Keep answers under 150 words unless asked for detail. You can't change PS4 settings (Ola Pro can).";
        sys += STYLE;
        std::string notes = ps4_notes(r.question);
        if (!notes.empty()) sys += "\nFacts you can rely on (use them when they answer the question):\n" + notes;
    }
    if (!web_ctx.empty())
        sys += "\nYou just searched the internet for this question. Results, numbered [1], [2]... (answer from them when "
               "they answer the question and name the site you used, like 'according to ign.com'; if they don't answer it, "
               "say so):\n" + web_ctx;
    else if (web_failed)
        sys += "\nA web search was tried but the PS4 couldn't reach the internet, so answer from what you know.";
    std::string p = "<|im_start|>system\n" + sys + "<|im_end|>\n";
    size_t start = r.history.size() > 4 ? r.history.size() - 4 : 0;
    for (size_t i = start; i < r.history.size(); i++) {
        std::string t = r.history[i].text.substr(0, 600);
        p += std::string("<|im_start|>") + (r.history[i].user ? "user" : "assistant") + "\n" + t + "<|im_end|>\n";
    }
    p += "<|im_start|>user\n";
    if (with_image) p += std::string(mtmd_default_marker()) + "\n";
    p += r.question + "<|im_end|>\n<|im_start|>assistant\n<think>\n\n</think>\n\n";
    return p;
}

static double secs_now() { return (double)sceKernelGetProcessTime() / 1e6; }

// ---- web search -------------------------------------------------------------------------------------------
// Searches, reads the best page, and returns numbered results plus the page's most relevant paragraphs for the
// prompt. sources gets the sites to name under the answer.
static std::string web_context(const Request &r, std::string &sources, bool &failed)
{
    std::string q = r.question;
    if (r.mode == Mode::Game) {
        std::string g = game_name(r.title_id);
        q = (g.empty() ? std::string("PS4 game") : g) + " " + q;
    } else if (q.find("PS4") == std::string::npos && q.find("ps4") == std::string::npos &&
               (q.find("GoldHEN") != std::string::npos || q.find("jailbreak") != std::string::npos || q.find("homebrew") != std::string::npos))
        q += " PS4";
    std::string old_status;
    { std::lock_guard<std::mutex> l(mu); old_status = st_status; }
    set_status("Searching the web…");
    double t0 = secs_now();
    std::vector<web::Hit> hits;
    std::string why;
    bool ok = web::search(q, hits, why);
    if (g_log) { fprintf(g_log, "[ola] web search \"%s\": %d results in %.1f s %s\n", q.c_str(), (int)hits.size(), secs_now() - t0, why.c_str()); fflush(g_log); }
    if (!ok) { failed = true; set_status(old_status); return ""; }
    std::string ctx;
    std::vector<std::string> sites;
    for (size_t i = 0; i < hits.size() && i < 4; i++) {
        std::string site = web::site_of(hits[i].url);
        ctx += "[" + std::to_string(i + 1) + "] " + hits[i].title + " (" + site + ")\n";
        if (!hits[i].snippet.empty()) ctx += hits[i].snippet + "\n";
        if (i < 3 && std::find(sites.begin(), sites.end(), site) == sites.end()) sites.push_back(site);
    }
    // the most relevant paragraphs of the first page that can be read
    auto qw = words_of(r.question);
    for (size_t i = 0; i < hits.size() && i < 2 && !cancel_flag; i++) {
        set_status("Reading " + web::site_of(hits[i].url) + "…");
        std::string text;
        if (!web::page_text(hits[i].url, text, 80000)) continue;
        std::vector<std::pair<int, std::string>> paras;
        size_t p = 0;
        while (p < text.size()) {
            size_t e = text.find('\n', p);
            if (e == std::string::npos) e = text.size();
            std::string para = text.substr(p, e - p);
            p = e + 1;
            if (para.size() < 80) continue;   // menus, buttons, captions
            int s = 0;
            for (auto &w : words_of(para)) s += qw.count(w);
            if (s > 0) paras.push_back({ s, para.substr(0, 600) });
        }
        std::stable_sort(paras.begin(), paras.end(), [](const std::pair<int, std::string> &a, const std::pair<int, std::string> &b) { return a.first > b.first; });
        std::string from;
        for (size_t k = 0; k < paras.size() && k < 3 && from.size() < 1400; k++) from += paras[k].second + "\n";
        if (from.empty()) continue;
        ctx += "\nFrom [" + std::to_string(i + 1) + "] " + web::site_of(hits[i].url) + ":\n" + from;
        break;
    }
    if (g_log) { fprintf(g_log, "[ola] web context %d chars\n", (int)ctx.size()); fflush(g_log); }
    for (size_t i = 0; i < sites.size(); i++) sources += (i ? ", " : "") + sites[i];
    set_status(old_status);
    return ctx;
}

// ---- worker ---------------------------------------------------------------------------------------------
static bool load_models()
{
    std::string mp = find_gguf(false), vp = find_gguf(true);
    if (mp.empty()) { set_status("No AI model found"); return false; }
    set_status("Loading AI…");
#ifdef OLA_AUTOTEST
    ola_arena_init(2048, 32);     // shadPS4 gives 4.5 GiB fast memory but little normal memory
#else
    ola_arena_init(768, 32);
#endif

    llama_model_params p = llama_model_default_params();
    p.n_gpu_layers = 0;
    p.load_mode = LLAMA_LOAD_MODE_NONE;
    model = llama_model_load_from_file(mp.c_str(), p);
    if (!model) { set_status("AI model failed to load"); return false; }
    vocab = llama_model_get_vocab(model);

    llama_context_params cp = llama_context_default_params();
    cp.n_ctx = 4096;
    cp.n_batch = 256;
    cp.n_ubatch = 128;
    cp.n_threads = THREADS;
    cp.n_threads_batch = THREADS;
    lctx = llama_init_from_model(model, cp);
    if (!lctx) { set_status("AI context failed"); return false; }
    log_memory("after AI load");

    if (!vp.empty()) {
        set_status("Loading vision…");
        mtmd_context_params v = mtmd_context_params_default();
        v.use_gpu = false;
        v.n_threads = THREADS;
        v.print_timings = false;
        v.warmup = false;
        v.image_max_tokens = IMAGE_MAX_TOKENS;
        mctx = mtmd_init_from_file(vp.c_str(), model, v);
        log_memory("after vision load");
    }
    // friendly label from the model description, e.g. "qwen35 0.8B Q4_K - Medium" -> "0.8B"
    char desc[128];
    llama_model_desc(model, desc, sizeof(desc));
    std::string d = desc, size;
    size_t a = d.find(' ');
    if (a != std::string::npos) size = d.substr(a + 1, d.find(' ', a + 1) - a - 1);
    std::lock_guard<std::mutex> l(mu);
    st_vision = mctx != nullptr;
    st_ready = true;
    st_status = "Ready · " + (size.empty() ? std::string("AI") : size + " AI") + (mctx ? " + vision" : "");
    return true;
}

static void make_thumb(const mtmd_bitmap *bm)
{
    int sw = (int)mtmd_bitmap_get_nx(bm), sh = (int)mtmd_bitmap_get_ny(bm);
    const unsigned char *src = mtmd_bitmap_get_data(bm);
    if (sw <= 0 || sh <= 0 || !src) return;
    int tw = 640, th = std::max(1, sh * tw / sw);
    std::vector<uint8_t> t((size_t)tw * th * 3);
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++)
            memcpy(&t[((size_t)y * tw + x) * 3], src + ((size_t)(y * sh / th) * sw + (x * sw / tw)) * 3, 3);
    std::lock_guard<std::mutex> l(mu);
    thumb.swap(t); thumb_w = tw; thumb_h = th; thumb_ok = true;
}

static void run_job(const Request &r)
{
    double t_start = secs_now();
    if (g_log) { fprintf(g_log, "\n[ola] question (%s%s): %s\n", r.mode == Mode::Game ? "game" : "chat", r.image_path.empty() ? "" : " + screenshot", r.question.c_str()); fflush(g_log); }
    llama_memory_clear(llama_get_memory(lctx), true);
    bool want_image = !r.image_path.empty() && mctx;
    std::string web_ctx, sources;
    bool web_failed = false;
    if (r.web) web_ctx = web_context(r, sources, web_failed);
    if (cancel_flag) return;
    if (web_failed) emit("(I couldn't reach the internet, so this is from what I already know.)\n\n");
    std::string prompt = build_prompt(r, want_image, web_ctx, web_failed);
    llama_pos n_past = 0;

    if (want_image) {
        mtmd_helper_bitmap_wrapper bw = mtmd_helper_bitmap_init_from_file(mctx, r.image_path.c_str(), false, mtmd_helper_init_opt_default());
        if (!bw.bitmap) { emit("I couldn't open that screenshot."); return; }
        make_thumb(bw.bitmap);
        mtmd_input_text txt = { prompt.c_str(), prompt.size(), true, true };
        mtmd_input_chunks *chunks = mtmd_input_chunks_init();
        const mtmd_bitmap *bms[1] = { bw.bitmap };
        bool ok = mtmd_tokenize(mctx, chunks, &txt, bms, 1) == 0 &&
                  mtmd_helper_eval_chunks(mctx, lctx, chunks, 0, 0, 256, true, &n_past) == 0;
        mtmd_input_chunks_free(chunks);
        mtmd_bitmap_free(bw.bitmap);
        if (!ok) { emit("Something went wrong while I looked at the screenshot."); return; }
    } else {
        std::vector<llama_token> toks(prompt.size() + 16);
        int n = llama_tokenize(vocab, prompt.c_str(), (int32_t)prompt.size(), toks.data(), (int32_t)toks.size(), true, true);
        if (n < 0) { emit("That message was too long for me."); return; }
        for (int i = 0; i < n; i += 256) {
            if (cancel_flag) return;
            int k = std::min(256, n - i);
            if (llama_decode(lctx, llama_batch_get_one(toks.data() + i, k)) != 0) { emit("Something went wrong."); return; }
        }
        n_past = n;
    }

    double t_read = secs_now();
    if (g_log) { fprintf(g_log, "[ola] read the question%s in %.1f s (%d tokens)\n", want_image ? " and screenshot" : "", t_read - t_start, (int)n_past); fflush(g_log); }

    llama_sampler *smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(smpl, llama_sampler_init_penalties(llama_vocab_n_tokens(vocab), 64, 1.1f, 0.0f, 0.0f));
    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());
    int n_written = 0;
    std::string full;
    int max_new = r.mode == Mode::Game ? 160 : 300;
    std::string pending;   // holds partial UTF-8 sequences until complete
    for (int i = 0; i < max_new && !cancel_flag; i++) {
        llama_token t = llama_sampler_sample(smpl, lctx, -1);
        if (llama_vocab_is_eog(vocab, t)) break;
        char buf[256];
        int m = llama_token_to_piece(vocab, t, buf, sizeof(buf), 0, false);
        n_written++;
        if (m > 0) {
            full.append(buf, m);
            pending.append(buf, m);
            // emit only complete UTF-8 characters
            size_t cut = pending.size();
            for (size_t k = pending.size(); k > 0 && k + 4 > pending.size(); k--) {
                unsigned char c = (unsigned char)pending[k - 1];
                if ((c & 0xC0) == 0x80) continue;
                int need = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
                if (k - 1 + need > pending.size()) cut = k - 1;
                break;
            }
            emit(pending.substr(0, cut));
            pending.erase(0, cut);
        }
        if (llama_decode(lctx, llama_batch_get_one(&t, 1)) != 0) break;
    }
    llama_sampler_free(smpl);
    double t_end = secs_now();
    if (!sources.empty() && !cancel_flag && n_written > 0) emit("\n\nSources: " + sources);
    if (g_log) { fprintf(g_log, "[ola] wrote %d tokens in %.1f s (%.1f tokens/s)\n[ola] answer: %s\n", n_written, t_end - t_read, t_end > t_read ? n_written / (t_end - t_read) : 0.0, full.c_str()); fflush(g_log); }
    log_memory("after answer");
}

static void worker()
{
    g_log = fopen("/data/ola/ola_log.txt", "w");
    llama_log_set(log_cb, nullptr);
    mtmd_helper_log_set(log_cb, nullptr);
    llama_backend_init();
    if (!load_models()) return;
    for (;;) {
        Request r;
        {
            std::unique_lock<std::mutex> l(mu);
            cv.wait(l, [] { return st_has_job; });
            r = job;
            st_has_job = false;
        }
        cancel_flag = false;
        run_job(r);
        std::lock_guard<std::mutex> l(mu);
        st_busy = false;
        st_done = true;
    }
}

void Ai::start() { std::thread(worker).detach(); }
bool Ai::ready() { std::lock_guard<std::mutex> l(mu); return st_ready; }
bool Ai::has_vision() { std::lock_guard<std::mutex> l(mu); return st_vision; }
std::string Ai::status() { std::lock_guard<std::mutex> l(mu); return st_status; }
bool Ai::busy() { std::lock_guard<std::mutex> l(mu); return st_busy; }
void Ai::cancel() { cancel_flag = true; }

bool Ai::submit(const Request &r)
{
    std::lock_guard<std::mutex> l(mu);
    if (!st_ready || st_busy) return false;
    job = r;
    st_has_job = true;
    st_busy = true;
    st_done = false;
    out_buf.clear();
    thumb_ok = false;
    cv.notify_one();
    return true;
}

std::string Ai::take(bool &done)
{
    std::lock_guard<std::mutex> l(mu);
    std::string s;
    s.swap(out_buf);
    done = st_done;
    return s;
}

bool Ai::thumbnail(std::vector<uint8_t> &rgb, int &w, int &h)
{
    std::lock_guard<std::mutex> l(mu);
    if (!thumb_ok) return false;
    rgb = thumb; w = thumb_w; h = thumb_h;
    thumb_ok = false;   // hand it over once
    return true;
}
