// Voice input for Ola (see voice.h). Microphone code follows Garlic LLM's (sceAudioIn, 16 kHz mono, the same
// open attempts); speech to text is whisper.cpp built on the same ggml as the chat model.

#include "voice.h"

#include <atomic>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <orbis/libkernel.h>

#include "whisper.h"

// libSceAudioIn is loaded when voice is first used (not linked), so Ola still starts if a mini app can't load it.
typedef int32_t (*ain_open_t)(int32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (*ain_input_t)(int32_t, void *);
static ain_open_t sceAudioInOpen = nullptr;
static ain_input_t sceAudioInInput = nullptr;

static bool audio_in_load()
{
    if (sceAudioInOpen && sceAudioInInput) return true;
    const char *paths[] = { "libSceAudioIn.sprx", "/system/common/lib/libSceAudioIn.sprx", "/system/priv/lib/libSceAudioIn.sprx" };
    for (auto p : paths) {
        int32_t h = sceKernelLoadStartModule(p, 0, nullptr, 0, nullptr, nullptr);
        if (h <= 0) continue;
        if (sceKernelDlsym(h, "sceAudioInOpen", (void **)&sceAudioInOpen) == 0 &&
            sceKernelDlsym(h, "sceAudioInInput", (void **)&sceAudioInInput) == 0)
            return true;
    }
    return false;
}

namespace voice {

static const int RATE = 16000, MAX_S = 30;
static std::mutex mu;
static std::vector<float> pcm;              // recorded audio, -1..1
static std::atomic<bool> rec_run{false}, busy{false}, have_result{false};
static std::atomic<float> lvl{0};
static std::string res_text, err;
static int mic = -1, mic_len = 256, mic_decim = 1;

static std::string model_path()
{
    const char *names[] = { "/data/ola/models/ggml-tiny-q5_1.bin", "/app0/models/ggml-tiny-q5_1.bin",
                            "/data/ola/models/ggml-base-q5_1.bin", "/app0/models/ggml-base-q5_1.bin" };
    struct stat st;
    for (auto n : names) if (stat(n, &st) == 0 && st.st_size > 0) return n;
    return "";
}

static void log_line(const char *fmt, ...)
{
    FILE *f = fopen("/data/ola/ola_log.txt", "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

bool available() { return !model_path().empty(); }

static void log_line(const char *fmt, ...);

static bool mic_open(int user_id)
{
    if (mic >= 0) return true;
    if (!audio_in_load()) { log_line("[ola] voice: libSceAudioIn could not be loaded"); return false; }
    static const struct { uint32_t type, len, freq; } tries[] = { {0, 256, 16000}, {1, 256, 16000}, {5, 256, 16000}, {1, 768, 48000} };
    for (auto &t : tries) {
        int h = sceAudioInOpen(user_id, t.type, 0, t.len, t.freq, 0);   // param 0: 16-bit mono
        log_line("[ola] sceAudioInOpen(type %u, %u Hz) -> 0x%08X", t.type, t.freq, (unsigned)h);
        if (h >= 0) { mic = h; mic_len = (int)t.len; mic_decim = (int)(t.freq / RATE); return true; }
    }
    return false;
}

static void rec_main()
{
    static int16_t chunk[768];
    while (rec_run) {
        int r = sceAudioInInput(mic, chunk);
        if (r < 0) { std::lock_guard<std::mutex> l(mu); err = "The microphone stopped working"; break; }
        int n = mic_len / mic_decim;
        double sum = 0;
        std::lock_guard<std::mutex> l(mu);
        for (int i = 0; i < n; i++) {
            int v = 0;
            for (int d = 0; d < mic_decim; d++) v += chunk[i * mic_decim + d];
            v /= mic_decim;
            if ((int)pcm.size() < RATE * MAX_S) pcm.push_back(v / 32768.0f);
            sum += (double)v * v;
        }
        float rms = (float)std::sqrt(sum / n) / 32768.0f;
        float db = rms > 0 ? 20.0f * std::log10(rms) : -100.0f;
        float v = (db + 55.0f) / 45.0f;   // -55 dB .. -10 dB -> 0 .. 1
        lvl = v < 0 ? 0 : v > 1 ? 1 : v;
        if ((int)pcm.size() >= RATE * MAX_S) break;
    }
}

static void transcribe_main(std::vector<float> audio)
{
    std::string text, e;
    double t0 = (double)sceKernelGetProcessTime() / 1e6;
    std::string path = model_path();
    whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = false;
    size_t flex0 = 0;
    sceKernelAvailableFlexibleMemorySize(&flex0);
    log_line("[ola] voice: system memory free before speech to text %llu MiB", (unsigned long long)(flex0 >> 20));
    whisper_context *ctx = nullptr;
    if (flex0 < (48u << 20)) e = "Not enough free memory for voice right now";
    else ctx = path.empty() ? nullptr : whisper_init_from_file_with_params(path.c_str(), cp);
    if (!ctx && e.empty()) e = "The speech model is missing (ggml-tiny-q5_1.bin)";
    else {
        whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        p.n_threads = 5;
        p.language = "auto";
        p.translate = false;
        p.no_context = true;
        p.no_timestamps = true;
        p.single_segment = false;
        p.print_progress = false;
        p.print_realtime = false;
        p.print_timestamps = false;
        p.print_special = false;
        p.suppress_blank = true;
        if (whisper_full(ctx, p, audio.data(), (int)audio.size()) != 0) e = "Speech recognition failed";
        else {
            int n = whisper_full_n_segments(ctx);
            for (int i = 0; i < n; i++) text += whisper_full_get_segment_text(ctx, i);
        }
        whisper_free(ctx);
    }
    // trim and drop Whisper's "nothing heard" markers like [BLANK_AUDIO] or (music)
    while (!text.empty() && (text[0] == ' ' || text[0] == '\n')) text.erase(0, 1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.pop_back();
    if (!text.empty() && (text[0] == '[' || text[0] == '(') && (text.back() == ']' || text.back() == ')') && text.size() < 40) text.clear();
    double t1 = (double)sceKernelGetProcessTime() / 1e6;
    size_t flex = 0;
    sceKernelAvailableFlexibleMemorySize(&flex);
    log_line("[ola] voice: system memory still free %llu MiB", (unsigned long long)(flex >> 20));
    log_line("[ola] voice: %.1f s of audio -> \"%s\" in %.1f s %s", audio.size() / (double)RATE, text.c_str(), t1 - t0, e.c_str());
    std::lock_guard<std::mutex> l(mu);
    res_text = text;
    err = e;
    have_result = true;
    busy = false;
}

bool start(int user_id)
{
    if (busy || rec_run) return false;
    {
        std::lock_guard<std::mutex> l(mu);
        err.clear();
        if (!available()) { err = "Voice needs the speech model: install Ola-full.pkg"; return false; }
    }
    if (!mic_open(user_id)) {
        std::lock_guard<std::mutex> l(mu);
        err = "No microphone: plug a headset into the controller";
        return false;
    }
    {
        std::lock_guard<std::mutex> l(mu);
        pcm.clear();
    }
    lvl = 0;
    have_result = false;
    rec_run = true;
    std::thread(rec_main).detach();
    return true;
}

void stop()
{
    if (!rec_run) return;
    rec_run = false;
    sceKernelUsleep(60000);   // the last chunk
    std::vector<float> audio;
    {
        std::lock_guard<std::mutex> l(mu);
        audio.swap(pcm);
    }
    if (audio.size() < RATE / 2) {   // under half a second: a tap, not speech
        std::lock_guard<std::mutex> l(mu);
        err = "Hold R2 while you speak";
        return;
    }
    audio.resize(audio.size() + RATE / 4, 0.0f);   // a little silence at the end helps Whisper finish the last word
    busy = true;
    std::thread(transcribe_main, std::move(audio)).detach();
}

bool test_wav(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    std::vector<uint8_t> d;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) d.insert(d.end(), buf, buf + n);
    fclose(f);
    if (d.size() < 44 || memcmp(d.data(), "RIFF", 4) || memcmp(d.data() + 8, "WAVE", 4)) return false;
    std::vector<float> audio;
    for (size_t o = 12; o + 8 <= d.size();) {
        uint32_t len;
        memcpy(&len, d.data() + o + 4, 4);
        if (!memcmp(d.data() + o, "data", 4)) {
            for (size_t i = o + 8; i + 1 < d.size() && i < o + 8 + len; i += 2) {
                int16_t v;
                memcpy(&v, d.data() + i, 2);
                audio.push_back(v / 32768.0f);
            }
            break;
        }
        o += 8 + len + (len & 1);
    }
    if (audio.empty()) return false;
    audio.resize(audio.size() + RATE / 4, 0.0f);
    have_result = false;
    busy = true;
    std::thread(transcribe_main, std::move(audio)).detach();
    return true;
}

bool recording() { return rec_run; }
bool transcribing() { return busy; }
float level() { return lvl; }
float seconds() { std::lock_guard<std::mutex> l(mu); return pcm.size() / (float)RATE; }

bool result(std::string &text)
{
    if (!have_result) return false;
    std::lock_guard<std::mutex> l(mu);
    have_result = false;
    text = res_text;
    return true;
}

std::string error() { std::lock_guard<std::mutex> l(mu); std::string e = err; err.clear(); return e; }

}  // namespace voice
