// Ola Pro: what Ola adds to Garlic LLM's chat app (GPL-3.0, like Garlic LLM).
//  - the model files: found in /data/ola/models, joined from the .part files copied over FTP, or downloaded
//  - the PS4 tools Qwen3.5-9B can call (system info, games, files, fan, GoldHEN plugins and cheats, updates,
//    saves, the web), each change asked first on screen
//  - the tool loop: <tool_call> in a reply -> confirm -> run -> <tool_response> -> the model answers
// Included by main.c just before main() (see pro/patch_garlic.py), so it uses main.c's and settings.inc's helpers.

#include <dirent.h>
#include <errno.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <curl/curl.h>
#include <orbis/NetCtl.h>

#define OLA_DIR "/data/ola"
#define OLA_MODELS OLA_DIR "/models"
#define OLA_PART_SIZE 1992294400LL   // split -b 1900M (.github/workflows/qwen-models.yml)
#define OLA_MODELS_URL "https://github.com/puberty-ux/ola-llm-/releases/download/qwen-models/"
#define OLA_UA "Mozilla/5.0 (PlayStation 4 9.00) OlaPro/1.0"

static const char* ola_strcasestr(const char* h, const char* n) {
    size_t l = strlen(n);
    for (; *h; h++)
        if (!strncasecmp(h, n, l)) return h;
    return NULL;
}

// Sizes by seeking to the end (as Garlic's models.c): stat's st_size can't be trusted everywhere (shadPS4 returns
// blocks there). -1 if missing.
static long long ola_fsize(const char* p) {
    DIR* d = opendir(p);   // a folder: size 0
    if (d) {
        closedir(d);
        return 0;
    }
    int f = open(p, O_RDONLY);
    if (f < 0) return -1;
    long long n = (long long)lseek(f, 0, SEEK_END);
    close(f);
    return n;
}
static int ola_is_dir(const char* p) {
    DIR* d = opendir(p);
    if (!d) return 0;
    closedir(d);
    return 1;
}
static void ola_mkdirs(const char* path) {   // mkdir -p
    char p[512];
    snprintf(p, sizeof(p), "%s", path);
    for (char* s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0777);
            *s = '/';
        }
    mkdir(p, 0777);
}

// ---- free space (raw statfs, FreeBSD syscall 396; the same as Nova Vault) ------------------------------------------
typedef struct {
    uint32_t f_version, f_type;
    uint64_t f_flags, f_bsize, f_iosize, f_blocks, f_bfree;
    int64_t f_bavail;
    uint64_t f_files;
    int64_t f_ffree;
    uint8_t rest[512];
} OlaStatfs;
static int ola_statfs(const char* path, OlaStatfs* buf) {
    long result;
    int err;
    __asm__ volatile("movq $396, %%rax\nsyscall\n" : "=a"(result), "=@ccc"(err) : "D"(path), "S"(buf) : "rcx", "r11", "rdx", "memory");
    return err ? -1 : (int)result;
}
static long long ola_free_mb(const char* path, long long* total_mb) {
    OlaStatfs st;
    memset(&st, 0, sizeof(st));
    if (ola_statfs(path, &st) < 0 || !st.f_bsize || !st.f_blocks) return -1;
    if (total_mb) *total_mb = (long long)(st.f_blocks * st.f_bsize >> 20);
    return (long long)((uint64_t)(st.f_bavail > 0 ? st.f_bavail : 0) * st.f_bsize >> 20);
}

// ---- the network (libcurl + mbedTLS, as in Apollo / Nova Vault) ---------------------------------------------------
static int ola_net = -1;
static int ola_net_init(void) {
    if (ola_net >= 0) return ola_net;
    ola_net = 0;
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
    sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
    if (curl_global_init(CURL_GLOBAL_ALL) != CURLE_OK) {
        say("ola: curl_global_init failed");
        return 0;
    }
    sceNetCtlInit();
    ola_net = 1;
    return 1;
}

static void ola_curl_common(CURL* c, const char* url, long timeout) {
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, OLA_UA);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);   // (the console has no CA bundle for curl; as Apollo does)
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    if (timeout) curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout);
}

static size_t ola_sb_write(void* d, size_t s, size_t m, void* u) {
    Sb* b = (Sb*)u;
    size_t k = s * m;
    if (b->n < (4u << 20)) sb_add(b, (const char*)d, k);   // (pages over 4 MB are cut)
    return s * m;
}

// GET (post == NULL) or POST url into out; returns the HTTP status, or -1 when nothing came back.
static long ola_http(const char* url, const char* post, Sb* out) {
    if (!ola_net_init()) return -1;
    CURL* c = curl_easy_init();
    if (!c) return -1;
    ola_curl_common(c, url, 30);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, ola_sb_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, out);
    if (post) curl_easy_setopt(c, CURLOPT_POSTFIELDS, post);
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) say("ola: %s: %s", url, curl_easy_strerror(rc));
    return rc == CURLE_OK ? code : -1;
}

static void ola_urlenc(const char* s, char* out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (; *s && n + 4 < cap; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch)) out[n++] = (char)ch;
        else if (ch == ' ') out[n++] = '+';
        else out[n++] = '%', out[n++] = hex[ch >> 4], out[n++] = hex[ch & 15];
    }
    out[n] = 0;
}

// ---- model files ----------------------------------------------------------------------------------------------------
// Sizes from the qwen-models release (models.txt); 0 = not known yet (any size counts as complete).
typedef struct {
    const char* name;
    long long size;
    int needed;          // the chat cannot start without it
    const char* what;
} OlaModel;
static const OlaModel OLA_MODEL_FILES[] = {
    {"qwen3.5-9b-q4s.bin", 4641752088LL, 1, "Qwen3.5-9B"},
    {"qwen3.5-9b-mtp.bin", 212420608LL, 0, "speed-up head"},
    {"parakeet-v3-q4i.bin", 355340032LL, 0, "speech to text"},
    {"chatterbox-t3.bin", 308844544LL, 0, "text to speech"},
    {"chatterbox-s3gen-mf.bin", 99145088LL, 0, "text to speech"},
};
#define OLA_N_MODELS ((int)(sizeof(OLA_MODEL_FILES) / sizeof(OLA_MODEL_FILES[0])))

static int ola_size_ok(long long have, long long want) { return have > 0 && (want == 0 || have == want); }

static int ola_model_present(int i) {
    const OlaModel* m = &OLA_MODEL_FILES[i];
    char p[256];
    const char* dirs[] = {"/app0/models", OLA_MODELS, "/data"};   // (the last: a Garlic LLM install from source)
    for (int k = 0; k < 3; k++) {
        snprintf(p, sizeof(p), "%s/%s", dirs[k], m->name);
        if (ola_size_ok(ola_fsize(p), m->size)) return 1;
    }
    return 0;
}

static int ola_parts(long long size) { return size ? (int)((size + OLA_PART_SIZE - 1) / OLA_PART_SIZE) : 0; }

static void ola_progress(float frac, const char* line) {
    draw_loading(frac, line);
    present();
}

// The .part files copied over FTP into one file: part0 becomes the file, the others are added and deleted one by
// one (so only one part's size is needed in spare space). 1 = joined, 0 = no complete set of parts.
static int ola_join_parts(int i) {
    const OlaModel* m = &OLA_MODEL_FILES[i];
    int np = ola_parts(m->size);
    if (np <= 0) return 0;
    char fin[256], tmp[264], part[272];
    snprintf(fin, sizeof(fin), "%s/%s", OLA_MODELS, m->name);
    snprintf(tmp, sizeof(tmp), "%s.dl", fin);
    for (int k = 0; k < np; k++) {
        long long want = k < np - 1 ? OLA_PART_SIZE : m->size - (long long)(np - 1) * OLA_PART_SIZE;
        snprintf(part, sizeof(part), "%s.part%d", fin, k);
        if (ola_fsize(part) != want) return 0;
    }
    say("ola: joining %d parts of %s", np, m->name);
    snprintf(part, sizeof(part), "%s.part0", fin);
    unlink(tmp);
    if (rename(part, tmp)) return 0;
    static uint8_t buf[4 << 20];
    for (int k = 1; k < np; k++) {
        snprintf(part, sizeof(part), "%s.part%d", fin, k);
        FILE* in = fopen(part, "rb");
        FILE* out = fopen(tmp, "ab");
        if (!in || !out) {
            if (in) fclose(in);
            if (out) fclose(out);
            return 0;
        }
        size_t r;
        long long done = 0;
        double last = 0;
        while ((r = fread(buf, 1, sizeof(buf), in)) > 0) {
            if (fwrite(buf, 1, r, out) != r) {
                fclose(in), fclose(out);
                return 0;
            }
            done += (long long)r;
            if (now() - last > 0.3) {
                last = now();
                char line[200];
                snprintf(line, sizeof(line), "Putting %s together (part %d of %d)", m->what, k + 1, np);
                ola_progress((float)((double)(k * OLA_PART_SIZE + done) / (double)m->size), line);
            }
        }
        fclose(in);
        fclose(out);
        unlink(part);
    }
    return rename(tmp, fin) == 0;
}

typedef struct {
    long long base, total;   // bytes before this transfer, and of everything being downloaded
    double last;
    int cancel;
    const char* what;
} OlaDl;

static int ola_dl_progress(void* u, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un) {
    (void)dt, (void)ut, (void)un;
    OlaDl* d = (OlaDl*)u;
    double t = now();
    if (t - d->last < 0.25) return d->cancel;
    d->last = t;
    long long got = d->base + (long long)dn;
    char line[200];
    snprintf(line, sizeof(line), "Downloading %s · %.2f of %.2f GB · Circle stops (it resumes later)", d->what,
             got / 1073741824.0, d->total / 1073741824.0);
    ola_progress(d->total ? (float)((double)got / (double)d->total) : 0.0f, line);
    if (read_buttons() & ORBIS_PAD_BUTTON_CIRCLE) d->cancel = 1;
    return d->cancel;
}

// Downloads one model file (resuming a .dl file left by an earlier try). 0 ok, -1 failed (why), -2 stopped.
static int ola_download(int i, long long* done_all, long long total_all, char* why, size_t wcap) {
    const OlaModel* m = &OLA_MODEL_FILES[i];
    char fin[256], tmp[264], url[400];
    snprintf(fin, sizeof(fin), "%s/%s", OLA_MODELS, m->name);
    snprintf(tmp, sizeof(tmp), "%s.dl", fin);
    long long have = ola_fsize(tmp);
    if (have < 0) have = 0;
    if (m->size && have > m->size) unlink(tmp), have = 0;
    int fails = 0;
    while (!m->size || have < m->size) {
        int part = (int)(have / OLA_PART_SIZE);
        long long off = have % OLA_PART_SIZE;
        snprintf(url, sizeof(url), OLA_MODELS_URL "%s.part%d", m->name, part);
        FILE* f = fopen(tmp, "ab");
        if (!f) {
            snprintf(why, wcap, "Can't write %s (%s)", tmp, strerror(errno));
            return -1;
        }
        CURL* c = curl_easy_init();
        ola_curl_common(c, url, 0);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);   // (a stalled connection is retried)
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
        char range[48];
        if (off) {
            snprintf(range, sizeof(range), "%lld-", off);
            curl_easy_setopt(c, CURLOPT_RANGE, range);
        }
        OlaDl d = {*done_all + have, total_all, 0, 0, m->what};
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, ola_dl_progress);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, &d);
        CURLcode rc = curl_easy_perform(c);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        curl_easy_cleanup(c);
        fclose(f);
        long long now_have = ola_fsize(tmp);
        if (off && code == 200) {   // the server sent the part from its start: not what was asked; undo it
            truncate(tmp, have);
            now_have = have;
        }
        if (d.cancel) return -2;
        if (code == 404) {
            snprintf(why, wcap, "%s.part%d is not on the download page yet", m->name, part);
            return -1;
        }
        if (now_have > have) fails = 0;
        have = now_have < 0 ? 0 : now_have;
        if (!m->size && rc == CURLE_OK) break;
        if (rc != CURLE_OK || (code != 200 && code != 206)) {
            say("ola: download %s: %s (HTTP %ld), have %lld", url, curl_easy_strerror(rc), code, have);
            if (++fails >= 8) {
                snprintf(why, wcap, "The download keeps failing: %s (HTTP %ld). Check the PS4's internet connection.",
                         curl_easy_strerror(rc), code);
                return -1;
            }
            sceKernelUsleep(3000000);
        }
    }
    *done_all += have;
    if (rename(tmp, fin)) {
        snprintf(why, wcap, "Can't rename %s (%s)", tmp, strerror(errno));
        return -1;
    }
    return 0;
}

// Self-test (when /data/ola/selftest.txt exists; used by the emulator test in CI): runs the tools that only read,
// through the same parser the model's calls go through, and writes what they return to /data/ola/selftest_result.txt.
static void ola_exec(const ApiToolCall* c, Sb* r);
static void ola_describe(const ApiToolCall* c, char* out, size_t cap);
static const char* ola_system_prompt(void);
static void ola_selftest(void) {
    static const char* calls[] = {
        "<tool_call>\n<function=get_system_info>\n</function>\n</tool_call>",
        "<tool_call>\n<function=list_installed_games>\n</function>\n</tool_call>",
        "<tool_call>\n<function=list_folder>\n<parameter=path>\n/data\n</parameter>\n</function>\n</tool_call>",
        "<tool_call>\n<function=goldhen_plugins>\n</function>\n</tool_call>",
        "<tool_call>\n<function=web_search>\n<parameter=query>\nGoldHEN PS4 homebrew enabler\n</parameter>\n</function>\n</tool_call>",
        "<tool_call>\n<function=read_web_page>\n<parameter=url>\nhttps://en.wikipedia.org/wiki/PlayStation_4\n</parameter>\n</function>\n</tool_call>",
        "<tool_call>\n{\"name\": \"list_folder\", \"arguments\": {\"path\": \"/app0/assets\"}}\n</tool_call>",
    };
    FILE* out = fopen(OLA_DIR "/selftest_result.txt", "w");
    if (!out) return;
    for (size_t i = 0; i < sizeof(calls) / sizeof(calls[0]); i++) {
        ApiToolCall c[2];
        memset(c, 0, sizeof(c));
        int n = api_parse_tool_calls(NULL, NULL, calls[i], strlen(calls[i]), NULL, c, 1);
        double t0 = now();
        fprintf(out, "=== call %d: %s (%d parsed) args %.*s\n", (int)i, n > 0 ? c[0].name : "?", n,
                n > 0 ? (int)c[0].arguments.n : 0, n > 0 && c[0].arguments.p ? c[0].arguments.p : "");
        if (n > 0) {
            char what[300];
            ola_describe(&c[0], what, sizeof(what));
            Sb r;
            sb_init(&r);
            ola_exec(&c[0], &r);
            fprintf(out, "described: %s\n%.*s\n(%.1f s)\n\n", what, (int)r.n, r.p ? r.p : "", now() - t0);
            sb_free(&r);
        }
        fflush(out);
        api_free_tool_calls(c, n > 0 ? n : 0);
    }
    fprintf(out, "=== system prompt: %d bytes\n", (int)strlen(ola_system_prompt()));
    fclose(out);
    say("ola: self-test written");
}

// Before the model loads: parts joined, missing files offered for download. Returns when the main model is there
// (or the user chose to go on without the voice files); exits the app if the user prefers to copy files first.
static void ola_models_prepare(void) {
    ola_mkdirs(OLA_MODELS);
    if (ola_fsize(OLA_DIR "/selftest.txt") >= 0) ola_selftest();
    for (int i = 0; i < OLA_N_MODELS; i++)
        if (!ola_model_present(i)) ola_join_parts(i);
    for (;;) {
        long long missing = 0, need_missing = 0, missing_full = 0;
        int n_missing = 0;
        for (int i = 0; i < OLA_N_MODELS; i++)
            if (!ola_model_present(i)) {
                char tmp[300];
                snprintf(tmp, sizeof(tmp), "%s/%s.dl", OLA_MODELS, OLA_MODEL_FILES[i].name);
                long long have = ola_fsize(tmp);
                long long left = OLA_MODEL_FILES[i].size - (have > 0 ? have : 0);
                missing += left;
                missing_full += OLA_MODEL_FILES[i].size;
                if (OLA_MODEL_FILES[i].needed) need_missing += left;
                n_missing++;
            }
        if (!n_missing) return;
        long long total_mb = 0, free_mb = ola_free_mb("/user", &total_mb);
        static char note[900];
        char free_line[64] = "";
        if (free_mb > 0) snprintf(free_line, sizeof(free_line), " Free space now: %.1f GB.", free_mb / 1024.0);
        snprintf(note, sizeof(note),
                 "Ola Pro runs Qwen3.5-9B on your PS4's graphics chip. Its files (%.1f GB still to get) go to "
                 "/data/ola/models.%s\n\n"
                 "Download: over Wi-Fi from this app's GitHub page. Circle pauses it; it carries on where it stopped "
                 "the next time.\n"
                 "Copy over FTP instead: put the .part files from the qwen-models release in /data/ola/models, then "
                 "start Ola Pro again; it joins them.",
                 missing / 1073741824.0, free_line);
        int can_skip = need_missing == 0;
        SetRow rows[3];
        int n = 0;
        rows[n++] = (SetRow){"Download now", "About 5.2 GB in all", NULL, SR_ACTION, 0};
        if (can_skip) rows[n++] = (SetRow){"Start without the voice files", "Chat works; talking needs them", NULL, SR_ACTION, 0};
        rows[n++] = (SetRow){"Exit", "To copy the files over FTP", NULL, SR_ACTION, 0};
        int focus = 0;
        int k = page_run("Ola Pro", "Get the AI files", rows, n, &focus, note);
        if (k == 0) {
            if (free_mb >= 0 && free_mb * 1048576LL < missing + (256LL << 20)) {
                toast_text = "Not enough free space: delete something first";
                toast_until = now() + 4;
                continue;
            }
            long long done = 0;
            static char why[300];
            why[0] = 0;
            int r = 0;
            for (int i = 0; i < OLA_N_MODELS && r == 0; i++)
                if (!ola_model_present(i)) r = ola_download(i, &done, missing_full, why, sizeof(why));
            if (r == -1) {
                say("ola: download failed: %s", why);
                toast_text = why;
                toast_until = now() + 6;
            }
            continue;
        }
        if (can_skip && k == 1) return;
        if (k == n - 1 || k < 0) {
            say("ola: exit to copy the model files");
            exit(0);
        }
    }
}

// ---- small readers ----------------------------------------------------------------------------------------------
// One string or integer of a param.sfo ("TITLE", "APP_VER", ...); 0 if found.
static int ola_sfo_get(const char* path, const char* key, char* out, size_t cap) {
    size_t n;
    uint8_t* d = read_all(path, &n);
    int r = -1;
    if (d && n >= 20 && !memcmp(d, "\0PSF", 4)) {
        uint32_t koff, doff, cnt;
        memcpy(&koff, d + 8, 4), memcpy(&doff, d + 12, 4), memcpy(&cnt, d + 16, 4);
        for (uint32_t i = 0; i < cnt && 20 + i * 16 + 16 <= n; i++) {
            const uint8_t* e = d + 20 + i * 16;
            uint16_t ko, fmt;
            uint32_t len, dof;
            memcpy(&ko, e, 2), memcpy(&fmt, e + 2, 2), memcpy(&len, e + 4, 4), memcpy(&dof, e + 12, 4);
            if (koff + ko >= n || strcmp((const char*)d + koff + ko, key)) continue;
            if (doff + dof + len > n) break;
            if (fmt == 0x0404) {
                uint32_t v;
                memcpy(&v, d + doff + dof, 4);
                snprintf(out, cap, "%u", v);
            } else {
                size_t l = len < cap - 1 ? len : cap - 1;
                memcpy(out, d + doff + dof, l);
                out[l] = 0;
            }
            r = 0;
            break;
        }
    }
    free(d);
    return r;
}

static int ola_title_id_ok(const char* s) {
    if (strlen(s) != 9) return 0;
    for (int i = 0; i < 4; i++)
        if (s[i] < 'A' || s[i] > 'Z') return 0;
    for (int i = 4; i < 9; i++)
        if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

static void ola_game_title(const char* tid, char* out, size_t cap) {
    char p[128];
    snprintf(p, sizeof(p), "/system_data/priv/appmeta/%s/param.sfo", tid);
    if (ola_sfo_get(p, "TITLE", out, cap)) snprintf(out, cap, "%s", tid);
}

// libkernel functions not in the OpenOrbis stubs, found at run time (as Nova Vault does)
static void* ola_kernel_sym(const char* name) {
    void* f = NULL;
    int h = sceKernelLoadStartModule("libkernel.sprx", 0, NULL, 0, NULL, NULL);
    if (h <= 0) h = 0x2001;
    if (sceKernelDlsym(h, name, &f) < 0) f = NULL;
    return f;
}

// Path rules for the tools: changes only in the user's own places.
static int ola_path_writable(const char* p) {
    if (strstr(p, "..")) return 0;
    return !strncmp(p, "/data/", 6) || !strncmp(p, "/mnt/usb", 8) || !strncmp(p, "/user/data/", 11);
}
static int ola_path_readable(const char* p) {
    if (strstr(p, "..")) return 0;
    return p[0] == '/' && strncmp(p, "/dev", 4) && strncmp(p, "/proc", 5);
}

// ---- the tools ------------------------------------------------------------------------------------------------------
typedef struct {
    const char* name;
    int changes;   // 1: the user is asked first
    const char* json;   // its description for the model (Qwen3.5's tools block)
} OlaTool;

static const OlaTool OLA_TOOLS[] = {
    {"get_system_info", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"get_system_info\", \"description\": \"Read the PS4's state: "
     "firmware, CPU and SoC temperature, fan threshold, free storage on the internal drive and USB, IP address, "
     "GoldHEN plugins, whether system updates are blocked.\", \"parameters\": {\"type\": \"object\", \"properties\": {}}}}"},
    {"list_installed_games", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"list_installed_games\", \"description\": \"List the games and "
     "apps installed on the PS4 with their title ID, name and version.\", \"parameters\": {\"type\": \"object\", "
     "\"properties\": {}}}}"},
    {"list_folder", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"list_folder\", \"description\": \"List the files and folders in "
     "a folder of the PS4 (for example /data, /data/GoldHEN, /mnt/usb0).\", \"parameters\": {\"type\": \"object\", "
     "\"properties\": {\"path\": {\"type\": \"string\"}}, \"required\": [\"path\"]}}}"},
    {"copy_files", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"copy_files\", \"description\": \"Copy a file or a whole folder. "
     "The destination must be in /data or on a USB drive (/mnt/usb0, /mnt/usb1).\", \"parameters\": {\"type\": "
     "\"object\", \"properties\": {\"from\": {\"type\": \"string\"}, \"to\": {\"type\": \"string\"}}, \"required\": "
     "[\"from\", \"to\"]}}}"},
    {"make_folder", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"make_folder\", \"description\": \"Create a folder in /data or on "
     "a USB drive.\", \"parameters\": {\"type\": \"object\", \"properties\": {\"path\": {\"type\": \"string\"}}, "
     "\"required\": [\"path\"]}}}"},
    {"delete_files", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"delete_files\", \"description\": \"Delete a file or folder in "
     "/data or on a USB drive.\", \"parameters\": {\"type\": \"object\", \"properties\": {\"path\": {\"type\": "
     "\"string\"}}, \"required\": [\"path\"]}}}"},
    {"launch_app", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"launch_app\", \"description\": \"Start an installed game or app "
     "by its title ID (Ola Pro closes).\", \"parameters\": {\"type\": \"object\", \"properties\": {\"title_id\": "
     "{\"type\": \"string\", \"description\": \"like CUSA11993\"}}, \"required\": [\"title_id\"]}}}"},
    {"set_fan_threshold", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"set_fan_threshold\", \"description\": \"Set the temperature at "
     "which the fan speeds up, 45 to 79 C (79 is the factory setting; lower is cooler but louder). It resets when the "
     "PS4 is unplugged.\", \"parameters\": {\"type\": \"object\", \"properties\": {\"celsius\": {\"type\": "
     "\"integer\"}}, \"required\": [\"celsius\"]}}}"},
    {"goldhen_plugins", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"goldhen_plugins\", \"description\": \"Show the GoldHEN plugin "
     "files and plugins.ini.\", \"parameters\": {\"type\": \"object\", \"properties\": {}}}}"},
    {"set_plugin", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"set_plugin\", \"description\": \"Turn a GoldHEN plugin (.prx "
     "in /data/GoldHEN/plugins) on or off in plugins.ini, for every game or one game.\", \"parameters\": {\"type\": "
     "\"object\", \"properties\": {\"file\": {\"type\": \"string\", \"description\": \"like game_patch.prx\"}, "
     "\"enabled\": {\"type\": \"boolean\"}, \"title_id\": {\"type\": \"string\", \"description\": \"one game only; "
     "leave out for all games\"}}, \"required\": [\"file\", \"enabled\"]}}}"},
    {"list_cheats", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"list_cheats\", \"description\": \"List the GoldHEN cheat files "
     "on the PS4 for a game.\", \"parameters\": {\"type\": \"object\", \"properties\": {\"title_id\": {\"type\": "
     "\"string\"}}, \"required\": [\"title_id\"]}}}"},
    {"download_cheats", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"download_cheats\", \"description\": \"Download a game's cheat "
     "files from the GoldHEN cheat repository. Cheats are then turned on in the game from the GoldHEN menu. Only for "
     "offline play.\", \"parameters\": {\"type\": \"object\", \"properties\": {\"title_id\": {\"type\": \"string\"}}, "
     "\"required\": [\"title_id\"]}}}"},
    {"block_system_updates", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"block_system_updates\", \"description\": \"Stop (or allow "
     "again) the PS4 from downloading system software updates, by deleting a downloaded update file and putting a "
     "folder in its place.\", \"parameters\": {\"type\": \"object\", \"properties\": {\"block\": {\"type\": "
     "\"boolean\"}}, \"required\": [\"block\"]}}}"},
    {"backup_saves", 1,
     "{\"type\": \"function\", \"function\": {\"name\": \"backup_saves\", \"description\": \"Copy a game's save data to a "
     "USB drive (or to /data/ola/backups without one) as a backup.\", \"parameters\": {\"type\": \"object\", "
     "\"properties\": {\"title_id\": {\"type\": \"string\"}}, \"required\": [\"title_id\"]}}}"},
    {"web_search", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"web_search\", \"description\": \"Search the internet. Use it for "
     "news, prices, game walkthroughs and anything that may have changed.\", \"parameters\": {\"type\": \"object\", "
     "\"properties\": {\"query\": {\"type\": \"string\"}}, \"required\": [\"query\"]}}}"},
    {"read_web_page", 0,
     "{\"type\": \"function\", \"function\": {\"name\": \"read_web_page\", \"description\": \"Read the text of a web page "
     "(for example a result from web_search).\", \"parameters\": {\"type\": \"object\", \"properties\": {\"url\": "
     "{\"type\": \"string\"}}, \"required\": [\"url\"]}}}"},
};
#define OLA_N_TOOLS ((int)(sizeof(OLA_TOOLS) / sizeof(OLA_TOOLS[0])))

static const OlaTool* ola_tool(const char* name) {
    for (int i = 0; i < OLA_N_TOOLS; i++)
        if (!strcmp(OLA_TOOLS[i].name, name)) return &OLA_TOOLS[i];
    return NULL;
}

// The arguments of a call (a JSON object; values may come as strings)
typedef struct {
    JNode* pool;
    int root;
} OlaArgs;
static void ola_args_open(OlaArgs* a, const ApiToolCall* c) {
    a->pool = c->arguments.p && c->arguments.n ? json_parse_grow(c->arguments.p, c->arguments.n, 64, &a->root) : NULL;
    if (a->pool && a->pool[a->root].type != J_OBJ) free(a->pool), a->pool = NULL;
}
static void ola_args_close(OlaArgs* a) { free(a->pool); }
static int ola_arg_str(const OlaArgs* a, const char* key, char* out, size_t cap) {
    out[0] = 0;
    if (!a->pool) return 0;
    int v = json_get(a->pool, a->root, key);
    if (v < 0) return 0;
    Sb s;
    sb_init(&s);
    if (a->pool[v].type == J_STR) json_str_sb(a->pool, v, &s);
    else if (a->pool[v].type == J_NUM || a->pool[v].type == J_BOOL) json_write(a->pool, v, &s);
    if (s.p) snprintf(out, cap, "%.*s", (int)s.n, s.p);
    sb_free(&s);
    // trim
    size_t l = strlen(out);
    while (l && (out[l - 1] == ' ' || out[l - 1] == '\n' || out[l - 1] == '\r')) out[--l] = 0;
    size_t b = 0;
    while (out[b] == ' ' || out[b] == '\n') b++;
    if (b) memmove(out, out + b, strlen(out + b) + 1);
    return out[0] != 0;
}
static int ola_arg_bool(const OlaArgs* a, const char* key, int def) {
    char v[16];
    if (!ola_arg_str(a, key, v, sizeof(v))) return def;
    return !strcmp(v, "true") || !strcmp(v, "1") || !strcmp(v, "yes") || !strcmp(v, "on");
}

static void sbf(Sb* s, const char* fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    sb_str(s, tmp);
}

// -- system info
static int ola_updates_blocked(void) { return ola_is_dir("/update/PS4UPDATE.PUP"); }

static void ola_t_system_info(Sb* r) {
    struct {
        size_t size;
        char text[0x1C];
        uint32_t version;
    } sw = {sizeof(sw), "", 0};
    int (*swv)(void*) = (int (*)(void*))ola_kernel_sym("sceKernelGetSystemSwVersion");
    if (swv && swv(&sw) == 0) sbf(r, "Firmware: %s\n", sw.text);
    int (*cpu)(int*) = (int (*)(int*))ola_kernel_sym("sceKernelGetCpuTemperature");
    int (*soc)(int, int*) = (int (*)(int, int*))ola_kernel_sym("sceKernelGetSocSensorTemperature");
    int t = 0;
    if (cpu && cpu(&t) == 0) sbf(r, "CPU temperature: %d C\n", t);
    if (soc && soc(0, &t) == 0) sbf(r, "SoC temperature: %d C\n", t);
    size_t fs = 0;
    char fan[16] = "";
    uint8_t* f = read_all(OLA_DIR "/fan.txt", &fs);
    if (f && fs < sizeof(fan)) memcpy(fan, f, fs), fan[fs] = 0;
    free(f);
    sbf(r, "Fan threshold: %s\n", fan[0] ? fan : "factory (79 C), or set by another app");
    long long tot = 0, fr = ola_free_mb("/user", &tot);
    if (fr >= 0) sbf(r, "Internal storage: %.1f GB free of %.1f GB\n", fr / 1024.0, tot / 1024.0);
    for (int u = 0; u < 4; u++) {
        char p[32];
        snprintf(p, sizeof(p), "/mnt/usb%d", u);
        fr = ola_is_dir(p) ? ola_free_mb(p, &tot) : -1;
        if (fr >= 0 && tot > 0) sbf(r, "USB drive %s: %.1f GB free of %.1f GB\n", p, fr / 1024.0, tot / 1024.0);
    }
    OrbisNetCtlInfo info;
    memset(&info, 0, sizeof(info));
    ola_net_init();
    if (sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_IP_ADDRESS, &info) >= 0 && info.ip_address[0])
        sbf(r, "IP address: %s\n", info.ip_address);
    else sb_str(r, "IP address: not connected\n");
    sbf(r, "GoldHEN: %s\n", ola_is_dir("/data/GoldHEN") ? "installed (/data/GoldHEN)" : "folder /data/GoldHEN not found");
    sbf(r, "System updates: %s\n", ola_updates_blocked() ? "blocked (folder in place of the update file)" : "not blocked by Ola");
    if (ola_fsize("/update/PS4UPDATE.PUP") > 0) sb_str(r, "Warning: a system update file is downloaded and waiting. Do not install it.\n");
}

// -- games
static void ola_t_games(Sb* r) {
    DIR* d = opendir("/user/app");
    if (!d) {
        sb_str(r, "Can't read /user/app");
        return;
    }
    struct dirent* e;
    int n = 0;
    while ((e = readdir(d)) && n < 80) {
        if (!ola_title_id_ok(e->d_name)) continue;
        char title[128], ver[16] = "", p[128];
        ola_game_title(e->d_name, title, sizeof(title));
        snprintf(p, sizeof(p), "/system_data/priv/appmeta/%s/param.sfo", e->d_name);
        ola_sfo_get(p, "APP_VER", ver, sizeof(ver));
        snprintf(p, sizeof(p), "/user/patch/%s", e->d_name);
        sbf(r, "%s  %s  v%s%s\n", e->d_name, title, ver[0] ? ver : "?", ola_is_dir(p) ? " (update installed)" : "");
        n++;
    }
    closedir(d);
    if (!n) sb_str(r, "No games found in /user/app");
}

// -- files
static void ola_t_list(Sb* r, const char* path) {
    if (!ola_path_readable(path)) {
        sb_str(r, "That path can't be read.");
        return;
    }
    DIR* d = opendir(path);
    if (!d) {
        sbf(r, "Can't open %s: %s", path, strerror(errno));
        return;
    }
    struct dirent* e;
    int n = 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n++ >= 100) {
            sb_str(r, "(more not shown)\n");
            break;
        }
        char p[600];
        snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
        if (ola_is_dir(p)) sbf(r, "[folder] %s\n", e->d_name);
        else {
            long long s = ola_fsize(p);
            if (s >= 1 << 20) sbf(r, "%s  (%.1f MB)\n", e->d_name, s / 1048576.0);
            else sbf(r, "%s  (%lld bytes)\n", e->d_name, s);
        }
    }
    closedir(d);
    if (!n) sb_str(r, "(empty)");
}

static long long ola_copied;
static double ola_copy_shown;
static int ola_copy_one(const char* from, const char* to) {
    if (ola_is_dir(from)) {
        mkdir(to, 0777);
        DIR* d = opendir(from);
        if (!d) return -1;
        struct dirent* e;
        int rc = 0;
        while ((e = readdir(d)) && rc == 0) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char a[600], b[600];
            snprintf(a, sizeof(a), "%s/%s", from, e->d_name);
            snprintf(b, sizeof(b), "%s/%s", to, e->d_name);
            rc = ola_copy_one(a, b);
        }
        closedir(d);
        return rc;
    }
    FILE* in = fopen(from, "rb");
    if (!in) return -1;
    FILE* out = fopen(to, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    static uint8_t buf[1 << 20];
    size_t n;
    int rc = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            rc = -1;
            break;
        }
        ola_copied += (long long)n;
        if (now() - ola_copy_shown > 0.3) {
            ola_copy_shown = now();
            char line[160];
            snprintf(line, sizeof(line), "Copying · %.1f MB", ola_copied / 1048576.0);
            ola_progress(0.5f, line);
        }
    }
    fclose(in);
    fclose(out);
    return rc;
}
static void ola_t_copy(Sb* r, const char* from, const char* to) {
    if (!ola_path_readable(from) || !ola_path_writable(to)) {
        sb_str(r, "Not allowed: the destination must be in /data or on a USB drive.");
        return;
    }
    if (ola_fsize(from) < 0) {
        sbf(r, "%s does not exist.", from);
        return;
    }
    char dest[600];
    snprintf(dest, sizeof(dest), "%s", to);
    if (ola_is_dir(to)) {   // into a folder: keep the name
        const char* base = strrchr(from, '/');
        snprintf(dest, sizeof(dest), "%s/%s", to, base ? base + 1 : from);
    }
    ola_copied = 0;
    int rc = ola_copy_one(from, dest);
    if (rc) sbf(r, "Copy failed after %.1f MB: %s", ola_copied / 1048576.0, strerror(errno));
    else sbf(r, "Copied %s to %s (%.1f MB).", from, dest, ola_copied / 1048576.0);
}
static int ola_rm(const char* p) {
    if (ola_is_dir(p)) {
        DIR* d = opendir(p);
        if (!d) return -1;
        struct dirent* e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char c[600];
            snprintf(c, sizeof(c), "%s/%s", p, e->d_name);
            ola_rm(c);
        }
        closedir(d);
        return rmdir(p);
    }
    return unlink(p);
}
static void ola_t_delete(Sb* r, const char* p) {
    if (!ola_path_writable(p) || !strcmp(p, "/data/") || !strcmp(p, "/data/GoldHEN") || !strcmp(p, "/data/GoldHEN/")) {
        sb_str(r, "Not allowed: only files and folders inside /data or on a USB drive can be deleted.");
        return;
    }
    if (ola_fsize(p) < 0) {
        sbf(r, "%s does not exist.", p);
        return;
    }
    sbf(r, ola_rm(p) == 0 ? "Deleted %s." : "Could not delete all of %s.", p);
}

// -- apps
static void ola_t_launch(Sb* r, const char* tid) {
    if (!ola_title_id_ok(tid)) {
        sb_str(r, "That is not a title ID (like CUSA11993).");
        return;
    }
    LncAppParam p;
    memset(&p, 0, sizeof(p));
    p.size = sizeof(p);
    p.user_id = user_id;
    p.LaunchAppCheck_flag = LaunchApp_SkipSystemUpdate;
    int rc = sceSystemServiceLaunchApp(tid, NULL, &p);
    if (rc < 0) sbf(r, "The PS4 refused to start %s (error 0x%08X). Is it installed?", tid, (unsigned)rc);
    else sbf(r, "Starting %s.", tid);
}

// -- fan (/dev/icc_fan, as Nova Vault and the fan threshold payloads)
static void ola_t_fan(Sb* r, int c) {
    if (c < 45) c = 45;
    if (c > 79) c = 79;   // never above the factory setting
    int fd = open("/dev/icc_fan", O_RDONLY, 0);
    if (fd < 0) {
        sb_str(r, "This PS4 doesn't allow fan control from apps (/dev/icc_fan missing).");
        return;
    }
    uint8_t data[0x20];
    memset(data, 0, sizeof(data));
    data[5] = (uint8_t)c;
    int ret = ioctl(fd, 0xC01C8F07, data);
    close(fd);
    if (ret < 0) {
        sbf(r, "The fan threshold could not be set (%s).", strerror(errno));
        return;
    }
    FILE* f = fopen(OLA_DIR "/fan.txt", "w");
    if (f) fprintf(f, "%d C", c), fclose(f);
    sbf(r, "Fan threshold set to %d C. It goes back to the factory 79 C when the PS4 is unplugged.", c);
}

// -- GoldHEN plugins
#define PLUGINS_INI "/data/GoldHEN/plugins.ini"
static void ola_t_plugins(Sb* r) {
    sb_str(r, "Plugin files in /data/GoldHEN/plugins:\n");
    DIR* d = opendir("/data/GoldHEN/plugins");
    int n = 0;
    if (d) {
        struct dirent* e;
        while ((e = readdir(d)))
            if (strstr(e->d_name, ".prx")) sbf(r, "  %s\n", e->d_name), n++;
        closedir(d);
    }
    if (!n) sb_str(r, "  (none)\n");
    size_t s;
    char* ini = (char*)read_all(PLUGINS_INI, &s);
    if (ini) {
        sb_str(r, "plugins.ini:\n");
        sb_add(r, ini, s > 3000 ? 3000 : s);
        free(ini);
    } else sb_str(r, "plugins.ini: not there yet\n");
}
static void ola_t_set_plugin(Sb* r, const char* file, int on, const char* tid) {
    if (strchr(file, '/') || !strstr(file, ".prx")) {
        sb_str(r, "Give the plugin's file name, like game_patch.prx.");
        return;
    }
    char line[256], section[32];
    snprintf(line, sizeof(line), "/data/GoldHEN/plugins/%s", file);
    if (on && ola_fsize(line) < 0) {
        sbf(r, "%s is not in /data/GoldHEN/plugins.", file);
        return;
    }
    snprintf(section, sizeof(section), "[%s]", tid && tid[0] ? tid : "default");
    size_t s = 0;
    char* ini = (char*)read_all(PLUGINS_INI, &s);
    if (ini) {   // a backup first
        FILE* b = fopen(PLUGINS_INI ".bak", "wb");
        if (b) fwrite(ini, 1, s, b), fclose(b);
    }
    Sb out;
    sb_init(&out);
    int in_sec = 0, done = 0, found_sec = 0;
    char* text = ini ? (char*)realloc(ini, s + 1) : NULL;
    if (text) text[s] = 0;
    for (char* l = text; l && *l;) {
        char* e = strchr(l, '\n');
        size_t len = e ? (size_t)(e - l) : strlen(l);
        char cur[300];
        snprintf(cur, sizeof(cur), "%.*s", (int)(len < 299 ? len : 299), l);
        if (len && cur[len - 1] == '\r') cur[len - 1] = 0;
        if (cur[0] == '[') {
            if (in_sec && on && !done) sbf(&out, "%s\n", line), done = 1;
            in_sec = !strcmp(cur, section);
            found_sec |= in_sec;
        }
        int is_line = in_sec && (!strcmp(cur, line) || (cur[0] == ';' && !strcmp(cur + 1, line)));
        if (is_line) {
            if (on && !done) sbf(&out, "%s\n", line), done = 1;
        } else sbf(&out, "%s\n", cur);
        l = e ? e + 1 : l + len;
    }
    if (on && !done) {
        if (!found_sec) sbf(&out, "%s\n", section);
        else if (!in_sec) sbf(&out, "%s\n", section);   // (a second header of the same section is fine for GoldHEN)
        sbf(&out, "%s\n", line);
    }
    free(text);
    FILE* f = fopen(PLUGINS_INI, "wb");
    if (!f) {
        sb_str(r, "Can't write plugins.ini.");
        sb_free(&out);
        return;
    }
    if (out.p) fwrite(out.p, 1, out.n, f);
    fclose(f);
    sb_free(&out);
    sbf(r, "%s %s for %s in plugins.ini (backup: plugins.ini.bak). Restart the game for it to take effect; plugins "
           "must be enabled in Settings > GoldHEN > Plugins.", file, on ? "turned on" : "turned off",
        tid && tid[0] ? tid : "all games");
}

// -- cheats (GoldHEN cheat repository, as Nova Vault)
#define CHEATS_URL "https://goldhen.github.io/GoldHEN_Cheat_Repository/"
static void ola_t_list_cheats(Sb* r, const char* tid) {
    const char* dirs[] = {"/data/GoldHEN/cheats/json", "/data/GoldHEN/cheats/shn", "/data/GoldHEN/cheats/mc4"};
    int n = 0;
    for (int k = 0; k < 3; k++) {
        DIR* d = opendir(dirs[k]);
        if (!d) continue;
        struct dirent* e;
        while ((e = readdir(d)))
            if (!strncmp(e->d_name, tid, 9)) sbf(r, "%s/%s\n", dirs[k], e->d_name), n++;
        closedir(d);
    }
    if (!n) sbf(r, "No cheat files for %s on the PS4.", tid);
}
static void ola_t_download_cheats(Sb* r, const char* tid) {
    if (!ola_title_id_ok(tid)) {
        sb_str(r, "That is not a title ID.");
        return;
    }
    Sb idx;
    sb_init(&idx);
    long code = ola_http(CHEATS_URL "json.txt", NULL, &idx);
    if (code != 200 || !idx.p) {
        sbf(r, "Couldn't reach the cheat repository (HTTP %ld). Is the PS4 online?", code);
        sb_free(&idx);
        return;
    }
    sb_add(&idx, "", 1);
    ola_mkdirs("/data/GoldHEN/cheats/json");
    int got = 0;
    for (char* l = idx.p; *l;) {
        char* e = strchr(l, '\n');
        size_t len = e ? (size_t)(e - l) : strlen(l);
        if (len > 9 && len < 120 && !strncmp(l, tid, 9)) {
            char name[128], url[300], path[300];
            snprintf(name, sizeof(name), "%.*s", (int)len, l);
            char* sp = strpbrk(name, " \r\t");
            if (sp) *sp = 0;
            snprintf(url, sizeof(url), CHEATS_URL "json/%s", name);
            snprintf(path, sizeof(path), "/data/GoldHEN/cheats/json/%s", name);
            Sb f;
            sb_init(&f);
            if (ola_http(url, NULL, &f) == 200 && f.p) {
                FILE* o = fopen(path, "wb");
                if (o) fwrite(f.p, 1, f.n, o), fclose(o), got++;
                sbf(r, "Saved %s\n", path);
            }
            sb_free(&f);
        }
        l = e ? e + 1 : l + len;
    }
    sb_free(&idx);
    if (!got) sbf(r, "The GoldHEN cheat repository has no cheats for %s.", tid);
    else sb_str(r, "GoldHEN loads the file that matches the game's installed version. Cheats are turned on from GoldHEN's "
                   "cheat menu while the game runs (Settings > GoldHEN > Cheats must be enabled). Use them offline only.");
}

// -- system updates
static void ola_t_updates(Sb* r, int block) {
    mkdir("/update", 0777);
    const char* p[2] = {"/update/PS4UPDATE.PUP", "/update/PS4UPDATE.PUP.net.temp"};
    for (int k = 0; k < 2; k++) {
        if (block) {
            if (!ola_is_dir(p[k])) {
                if (ola_fsize(p[k]) >= 0) unlink(p[k]);
                mkdir(p[k], 0777);
            }
        } else if (ola_is_dir(p[k])) rmdir(p[k]);
    }
    if (block)
        sbf(r, ola_updates_blocked() ? "System updates are blocked: any downloaded update was deleted and a folder now "
                                       "sits where the update file would go. Keep the update-blocking DNS too."
                                     : "Could not block updates (no access to /update).");
    else sb_str(r, "The block was removed. The PS4 can download updates again; never install one on a jailbroken PS4.");
}

// -- saves
static void ola_t_backup_saves(Sb* r, const char* tid) {
    if (!ola_title_id_ok(tid)) {
        sb_str(r, "That is not a title ID.");
        return;
    }
    char from[128];
    snprintf(from, sizeof(from), "/user/home/%08x/savedata/%s", (unsigned)user_id, tid);
    if (!ola_is_dir(from)) {
        sbf(r, "No saves for %s for this user (looked in %s).", tid, from);
        return;
    }
    time_t t = time(NULL);
    struct tm* tm = localtime(&t);
    char stamp[32], to[200];
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M", tm);
    const char* base = ola_is_dir("/mnt/usb0") ? "/mnt/usb0/PS4/OLA_BACKUP" : OLA_DIR "/backups";
    snprintf(to, sizeof(to), "%s/%s_%s", base, tid, stamp);
    ola_mkdirs(to);
    ola_copied = 0;
    if (ola_copy_one(from, to)) sbf(r, "The backup failed: %s", strerror(errno));
    else sbf(r, "Saves of %s backed up to %s (%.1f MB). They are this console's encrypted saves: to restore, copy the "
                "folder back to %s on this same PS4 and user (or use Apollo Save Tool / Nova Vault).",
             tid, to, ola_copied / 1048576.0, from);
}

// -- the web
static void ola_html_text(const char* s, size_t n, Sb* out, size_t max) {   // tags out, entities decoded, spaces joined
    int space = 1;
    for (size_t i = 0; i < n && out->n < max; i++) {
        char c = s[i];
        if (c == '<') {
            const char* skip = NULL;
            if (!strncasecmp(s + i, "<script", 7)) skip = "</script>";
            else if (!strncasecmp(s + i, "<style", 6)) skip = "</style>";
            else if (!strncasecmp(s + i, "<noscript", 9)) skip = "</noscript>";
            if (skip) {
                const char* e = ola_strcasestr(s + i, skip);
                i = e ? (size_t)(e - s) + strlen(skip) - 1 : n;
                continue;
            }
            int block = !strncasecmp(s + i, "<p", 2) || !strncasecmp(s + i, "<br", 3) || !strncasecmp(s + i, "<li", 3) ||
                        !strncasecmp(s + i, "<h", 2) || !strncasecmp(s + i, "<div", 4) || !strncasecmp(s + i, "<tr", 3);
            while (i < n && s[i] != '>') i++;
            if (block && !space) sb_add(out, "\n", 1), space = 1;
            continue;
        }
        if (c == '&') {
            static const struct {
                const char *e, *t;
            } ents[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&#x27;", "'"}, {"&nbsp;", " "}};
            int hit = 0;
            for (size_t k = 0; k < sizeof(ents) / sizeof(ents[0]); k++)
                if (!strncmp(s + i, ents[k].e, strlen(ents[k].e))) {
                    sb_str(out, ents[k].t);
                    i += strlen(ents[k].e) - 1;
                    hit = 1;
                    break;
                }
            if (hit) {
                space = 0;
                continue;
            }
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!space) sb_add(out, " ", 1), space = 1;
            continue;
        }
        sb_add(out, &c, 1);
        space = 0;
    }
}

static void ola_url_decode(const char* s, size_t n, char* out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        if (s[i] == '%' && i + 2 < n) {
            char h[3] = {s[i + 1], s[i + 2], 0};
            out[o++] = (char)strtol(h, NULL, 16);
            i += 2;
        } else if (s[i] == '&') break;
        else out[o++] = s[i] == '+' ? ' ' : s[i];
    }
    out[o] = 0;
}

static int ola_search_ddg(const char* q, Sb* r) {
    char enc[600], body[700];
    ola_urlenc(q, enc, sizeof(enc));
    snprintf(body, sizeof(body), "q=%s", enc);
    Sb page;
    sb_init(&page);
    long code = ola_http("https://lite.duckduckgo.com/lite/", body, &page);
    int n = 0;
    if (code == 200 && page.p) {
        sb_add(&page, "", 1);
        const char* p = page.p;
        while (n < 6 && (p = strstr(p, "result-link"))) {
            const char* tag = p;   // the <a ...> this class belongs to
            while (tag > page.p && *tag != '<') tag--;
            const char* tag_end = strchr(p, '>');
            const char* a_end = tag_end ? strstr(tag_end, "</a>") : NULL;
            const char* href = strstr(tag, "href=");
            if (!tag_end || !a_end) break;
            if (!href || href > tag_end) {
                p = tag_end;
                continue;
            }
            href += 5;
            char q0 = *href == '"' || *href == '\'' ? *href++ : 0;
            const char* hend = q0 ? strchr(href, q0) : tag_end;
            char url[600] = "";
            const char* ud = hend ? strstr(href, "uddg=") : NULL;
            if (ud && ud < hend) ola_url_decode(ud + 5, (size_t)(hend - ud - 5), url, sizeof(url));
            else if (hend) snprintf(url, sizeof(url), "%.*s", (int)(hend - href), href);
            Sb title;
            sb_init(&title);
            ola_html_text(tag_end + 1, (size_t)(a_end - tag_end - 1), &title, 300);
            Sb snip;
            sb_init(&snip);
            const char* sn = strstr(a_end, "result-snippet");
            const char* next = strstr(a_end, "result-link");
            if (sn && (!next || sn < next)) {
                const char* s0 = strchr(sn, '>');
                const char* s1 = s0 ? strstr(s0, "</td>") : NULL;
                if (s0 && s1) ola_html_text(s0 + 1, (size_t)(s1 - s0 - 1), &snip, 400);
            }
            sbf(r, "%d. %.*s\n   %s\n", n + 1, (int)title.n, title.p ? title.p : "", url);
            if (snip.n) sbf(r, "   %.*s\n", (int)snip.n, snip.p);
            sb_free(&title);
            sb_free(&snip);
            n++;
            p = a_end;
        }
    }
    sb_free(&page);
    return n;
}

static int ola_search_wiki(const char* q, Sb* r) {
    char enc[600], url[800];
    ola_urlenc(q, enc, sizeof(enc));
    snprintf(url, sizeof(url), "https://en.wikipedia.org/w/rest.php/v1/search/page?q=%s&limit=5", enc);
    Sb page;
    sb_init(&page);
    int n = 0;
    if (ola_http(url, NULL, &page) == 200 && page.p) {
        int root;
        JNode* pool = json_parse_grow(page.p, page.n, 512, &root);
        int pages = pool ? json_get(pool, root, "pages") : -1;
        if (pages >= 0 && pool[pages].type == J_ARR)
            for (int c = pool[pages].first; c >= 0 && n < 5; c = pool[c].next) {
                Sb t, k, ex, exs;
                sb_init(&t), sb_init(&k), sb_init(&ex), sb_init(&exs);
                int a = json_get(pool, c, "title"), b = json_get(pool, c, "key"), e = json_get(pool, c, "excerpt");
                if (a >= 0) json_str_sb(pool, a, &t);
                if (b >= 0) json_str_sb(pool, b, &k);
                if (e >= 0) json_str_sb(pool, e, &ex);
                if (ex.p) ola_html_text(ex.p, ex.n, &exs, 400);
                sbf(r, "%d. %.*s (Wikipedia)\n   https://en.wikipedia.org/wiki/%.*s\n   %.*s\n", n + 1, (int)t.n,
                    t.p ? t.p : "", (int)k.n, k.p ? k.p : "", (int)exs.n, exs.p ? exs.p : "");
                sb_free(&t), sb_free(&k), sb_free(&ex), sb_free(&exs);
                n++;
            }
        free(pool);
    }
    sb_free(&page);
    return n;
}

static void ola_t_search(Sb* r, const char* q) {
    if (!q[0]) {
        sb_str(r, "No search words given.");
        return;
    }
    int n = ola_search_ddg(q, r);
    if (n < 2) n += ola_search_wiki(q, r);
    if (!n) sb_str(r, "The search found nothing, or the PS4 is not online (the DNS may block search sites).");
}

static void ola_t_read_page(Sb* r, const char* url) {
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {
        sb_str(r, "Give a full web address starting with https://");
        return;
    }
    Sb page;
    sb_init(&page);
    long code = ola_http(url, NULL, &page);
    if (code != 200 || !page.p) sbf(r, "Couldn't read the page (HTTP %ld).", code);
    else {
        Sb text;
        sb_init(&text);
        ola_html_text(page.p, page.n, &text, 4000);
        sbf(r, "Text of %s:\n", url);
        if (text.p) sb_add(r, text.p, text.n);
        if (text.n >= 4000) sb_str(r, "\n(cut)");
        sb_free(&text);
    }
    sb_free(&page);
}

// What a call is about to do, in words for the confirmation page and the chat.
static void ola_describe(const ApiToolCall* c, char* out, size_t cap) {
    OlaArgs a;
    ola_args_open(&a, c);
    char s1[300], s2[300];
    const char* n = c->name;
    if (!strcmp(n, "copy_files")) {
        ola_arg_str(&a, "from", s1, sizeof(s1)), ola_arg_str(&a, "to", s2, sizeof(s2));
        snprintf(out, cap, "Copy %s to %s", s1, s2);
    } else if (!strcmp(n, "make_folder")) ola_arg_str(&a, "path", s1, sizeof(s1)), snprintf(out, cap, "Create the folder %s", s1);
    else if (!strcmp(n, "delete_files")) ola_arg_str(&a, "path", s1, sizeof(s1)), snprintf(out, cap, "Delete %s", s1);
    else if (!strcmp(n, "launch_app")) {
        ola_arg_str(&a, "title_id", s1, sizeof(s1));
        ola_game_title(s1, s2, sizeof(s2));
        snprintf(out, cap, "Close Ola Pro and start %s (%s)", s2, s1);
    } else if (!strcmp(n, "set_fan_threshold")) ola_arg_str(&a, "celsius", s1, sizeof(s1)), snprintf(out, cap, "Set the fan threshold to %s C", s1);
    else if (!strcmp(n, "set_plugin")) {
        ola_arg_str(&a, "file", s1, sizeof(s1)), ola_arg_str(&a, "title_id", s2, sizeof(s2));
        snprintf(out, cap, "Turn the plugin %s %s for %s", s1, ola_arg_bool(&a, "enabled", 1) ? "on" : "off", s2[0] ? s2 : "all games");
    } else if (!strcmp(n, "download_cheats")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), snprintf(out, cap, "Download the GoldHEN cheats for %s", s1);
    else if (!strcmp(n, "block_system_updates"))
        snprintf(out, cap, ola_arg_bool(&a, "block", 1) ? "Block system updates (delete a downloaded update)" : "Allow system updates to download again");
    else if (!strcmp(n, "backup_saves")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), snprintf(out, cap, "Back up the saves of %s", s1);
    else if (!strcmp(n, "web_search")) ola_arg_str(&a, "query", s1, sizeof(s1)), snprintf(out, cap, "Searching the web: %s", s1);
    else if (!strcmp(n, "read_web_page")) ola_arg_str(&a, "url", s1, sizeof(s1)), snprintf(out, cap, "Reading %s", s1);
    else if (!strcmp(n, "list_folder")) ola_arg_str(&a, "path", s1, sizeof(s1)), snprintf(out, cap, "Looking in %s", s1);
    else if (!strcmp(n, "get_system_info")) snprintf(out, cap, "Checking the PS4's state");
    else if (!strcmp(n, "list_installed_games")) snprintf(out, cap, "Looking at the installed games");
    else if (!strcmp(n, "goldhen_plugins")) snprintf(out, cap, "Looking at the GoldHEN plugins");
    else if (!strcmp(n, "list_cheats")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), snprintf(out, cap, "Looking for cheats of %s", s1);
    else snprintf(out, cap, "%s", n);
    ola_args_close(&a);
}

static void ola_exec(const ApiToolCall* c, Sb* r) {
    OlaArgs a;
    ola_args_open(&a, c);
    char s1[600], s2[600];
    const char* n = c->name;
    if (!strcmp(n, "get_system_info")) ola_t_system_info(r);
    else if (!strcmp(n, "list_installed_games")) ola_t_games(r);
    else if (!strcmp(n, "list_folder")) ola_arg_str(&a, "path", s1, sizeof(s1)), ola_t_list(r, s1[0] ? s1 : "/data");
    else if (!strcmp(n, "copy_files")) ola_arg_str(&a, "from", s1, sizeof(s1)), ola_arg_str(&a, "to", s2, sizeof(s2)), ola_t_copy(r, s1, s2);
    else if (!strcmp(n, "make_folder")) {
        ola_arg_str(&a, "path", s1, sizeof(s1));
        if (!ola_path_writable(s1)) sb_str(r, "Not allowed: folders can be made in /data or on a USB drive.");
        else ola_mkdirs(s1), sbf(r, ola_is_dir(s1) ? "Created %s." : "Could not create %s.", s1);
    } else if (!strcmp(n, "delete_files")) ola_arg_str(&a, "path", s1, sizeof(s1)), ola_t_delete(r, s1);
    else if (!strcmp(n, "launch_app")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), ola_t_launch(r, s1);
    else if (!strcmp(n, "set_fan_threshold")) ola_arg_str(&a, "celsius", s1, sizeof(s1)), ola_t_fan(r, atoi(s1));
    else if (!strcmp(n, "goldhen_plugins")) ola_t_plugins(r);
    else if (!strcmp(n, "set_plugin")) {
        ola_arg_str(&a, "file", s1, sizeof(s1)), ola_arg_str(&a, "title_id", s2, sizeof(s2));
        ola_t_set_plugin(r, s1, ola_arg_bool(&a, "enabled", 1), s2);
    } else if (!strcmp(n, "list_cheats")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), ola_t_list_cheats(r, s1);
    else if (!strcmp(n, "download_cheats")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), ola_t_download_cheats(r, s1);
    else if (!strcmp(n, "block_system_updates")) ola_t_updates(r, ola_arg_bool(&a, "block", 1));
    else if (!strcmp(n, "backup_saves")) ola_arg_str(&a, "title_id", s1, sizeof(s1)), ola_t_backup_saves(r, s1);
    else if (!strcmp(n, "web_search")) ola_arg_str(&a, "query", s1, sizeof(s1)), ola_t_search(r, s1);
    else if (!strcmp(n, "read_web_page")) ola_arg_str(&a, "url", s1, sizeof(s1)), ola_t_read_page(r, s1);
    else sbf(r, "There is no tool called %s.", n);
    ola_args_close(&a);
    if (r->n > 6000) r->n = 6000, sb_str(r, "\n(cut)");
}

// ---- the system prompt ----------------------------------------------------------------------------------------------
static const char* ola_system_prompt(void) {
    static Sb p;
    if (p.p) return p.p;
    sb_init(&p);
    sb_str(&p, "# Tools\n\nYou have access to the following functions:\n\n<tools>");
    for (int i = 0; i < OLA_N_TOOLS; i++) sb_str(&p, "\n"), sb_str(&p, OLA_TOOLS[i].json);
    sb_str(&p,
           "\n</tools>\n\n"
           "If you choose to call a function ONLY reply in the following format with NO suffix:\n\n"
           "<tool_call>\n<function=example_function_name>\n<parameter=example_parameter_1>\nvalue_1\n</parameter>\n"
           "</function>\n</tool_call>\n\n"
           "<IMPORTANT>\nReminder:\n"
           "- Function calls MUST follow the specified format: an inner <function=...></function> block must be nested "
           "within <tool_call></tool_call> XML tags\n"
           "- Required parameters MUST be specified\n"
           "- You may provide optional reasoning for your function call in natural language BEFORE the function call, "
           "but NOT after\n"
           "- If there is no function call available, answer the question like normal with your current knowledge and "
           "do not tell the user about function calls\n</IMPORTANT>\n\n"
           "You are Ola Pro, a friendly AI assistant running on the user's own PS4 Slim (firmware 9.00, jailbroken with "
           "GoldHEN, no PSN account) on its graphics chip. Answer in the user's language, clearly and briefly. Write "
           "plain sentences: no Markdown tables, no # headings. The user has a DualShock 4 controller, no mouse or "
           "keyboard.\n"
           "Use the tools to look at or change the PS4 when the user asks for it. The app asks the user to confirm "
           "every change on screen, so call the tool directly instead of asking in text. Use web_search for news, "
           "prices, guides and anything recent, then answer from the results and say where it came from.\n"
           "Only state facts you are sure about; if you are not sure, say so. Never help to install a system update, "
           "to go online with cheats, or to pirate games. You cannot change the DNS or other network settings "
           "yourself: explain the steps (Settings > Network > Set Up Internet Connection > Custom > DNS Settings: "
           "Manual).");
    size_t n;
    char* facts = (char*)read_all(ASSETS "/ola_ps4.txt", &n);
    if (facts) {
        sb_str(&p, "\n\nFacts about this PS4 setup:\n");
        sb_add(&p, facts, n);
        free(facts);
    }
    sb_add(&p, "", 1);
    p.n--;
    return p.p;
}

// ---- the tool loop ------------------------------------------------------------------------------------------------
static int ola_in_call;      // the reply has reached <tool_call>: what follows is the call, not shown
static Sb ola_call;          // the call's text
static int ola_pending;      // a call waits for the main loop
static int ola_chain;        // calls in a row since the user's last message
static int ola_tool_turn;    // start_turn: the text is a tool response
static char ola_tool_note[400];

// reply_token: 1 if the token belongs to a tool call (kept apart, not shown)
static int ola_tool_token(uint32_t token, const uint8_t* bytes, int nb) {
    if (token == IM_START + 13) {   // <tool_call>
        ola_in_call = 1;
        sb_free(&ola_call);
        sb_init(&ola_call);
        sb_str(&ola_call, "<tool_call>");
        return 1;
    }
    if (!ola_in_call) return 0;
    if (token == IM_START + 14) sb_str(&ola_call, "</tool_call>");
    else sb_add(&ola_call, (const char*)bytes, (size_t)nb);
    return 1;
}

// finish_turn: a call in the reply waits for the main loop
static void ola_turn_ended(void) {
    if (ola_in_call) ola_pending = 1;
    ola_in_call = 0;
}

// start_turn (a message from the user): the chain of calls starts again
static void ola_user_turn(void) {
    if (!ola_tool_turn) ola_chain = 0;
}

static int ola_confirm(const char* what) {
    SetRow rows[3] = {{what, "Ola Pro wants to do this on your PS4", NULL, SR_INFO, 0},
                      {"Allow", NULL, NULL, SR_ACTION, 0},
                      {"Don't allow", NULL, NULL, SR_ACTION, 0}};
    int focus = 2;   // (the safe answer is in focus)
    int k = page_run("Ola Pro", "Allow this?", rows, 3, &focus, "Nothing changes unless you choose Allow.");
    set_exit = 0;
    return k == 1;
}

static void ola_run_pending(void) {
    ola_pending = 0;
    ApiToolCall calls[2];
    memset(calls, 0, sizeof(calls));
    int nc = api_parse_tool_calls(NULL, NULL, ola_call.p, ola_call.n, NULL, calls, 1);
    Sb res;
    sb_init(&res);
    char what[400] = "";
    if (nc <= 0) {
        say("ola: unreadable tool call: %.300s", ola_call.p ? ola_call.p : "");
        sb_str(&res, "The tool call could not be read. Use the exact format.");
        snprintf(what, sizeof(what), "(a tool call Ola Pro couldn't read)");
    } else {
        const OlaTool* t = ola_tool(calls[0].name);
        ola_describe(&calls[0], what, sizeof(what));
        say("ola: tool %s (%s): %.300s", calls[0].name, t ? (t->changes ? "asks first" : "reads") : "unknown",
            calls[0].arguments.p ? calls[0].arguments.p : "");
        if (++ola_chain > 6) sb_str(&res, "Too many tool calls in a row; answer the user now with what you have.");
        else if (!t) sbf(&res, "There is no tool called %s.", calls[0].name);
        else if (t->changes && !ola_confirm(what)) sb_str(&res, "The user chose not to allow this. Don't try it again unless asked.");
        else {
            if (!t->changes) {   // a read: show what is happening while it runs
                ola_progress(0.5f, what);
            }
            ola_exec(&calls[0], &res);
        }
        say("ola: result: %.400s", res.p ? res.p : "");
    }
    api_free_tool_calls(calls, nc > 0 ? nc : 0);
    // the reply's bubble: its text before the call, or what the call does
    Msg* m = &msgs[n_msgs - 1];
    if (m->who == MSG_AI && m->len == 0) msg_append(m, what, strlen(what));
    snprintf(ola_tool_note, sizeof(ola_tool_note), "%s", what);
    sb_add(&res, "", 1);
    ola_tool_turn = 1;
    start_turn(res.p ? res.p : "");
    ola_tool_turn = 0;
    sb_free(&res);
}
