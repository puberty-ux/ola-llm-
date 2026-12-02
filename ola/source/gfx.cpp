#include "gfx.h"

#include <cstdlib>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/GnmDriver.h>
#include <cstdio>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/stb_truetype.h"

static const size_t FB_BYTES = (size_t)Gfx::W * Gfx::H * 4;

static std::string hexcode(int v) { char b[16]; snprintf(b, sizeof(b), "0x%08X", (unsigned)v); return b; }

bool Gfx::init(const char *font_path)
{
    err_.clear();
    if (!font_) {
        FILE *ff = fopen(font_path, "rb");
        if (!ff) { err_ = std::string("font file not found: ") + font_path; return false; }
        fseek(ff, 0, SEEK_END);
        long fsz = ftell(ff);
        fseek(ff, 0, SEEK_SET);
        font_data_.resize(fsz > 0 ? (size_t)fsz : 0);
        size_t got = fsz > 0 ? fread(font_data_.data(), 1, (size_t)fsz, ff) : 0;
        fclose(ff);
        if (got != font_data_.size() || got == 0) { err_ = "font file could not be read (" + std::to_string(fsz) + " bytes)"; return false; }
        stbtt_fontinfo *fi = new stbtt_fontinfo;
        if (!stbtt_InitFont(fi, font_data_.data(), stbtt_GetFontOffsetForIndex(font_data_.data(), 0))) { err_ = "font file is damaged"; return false; }
        font_ = fi;
    }

    int rc;
    if (video_ < 0) {
        video_ = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
        if (video_ < 0) { err_ = "sceVideoOutOpen " + hexcode(video_); video_ = -1; return false; }
    }
    if (!flip_queue_) {
        OrbisKernelEqueue q;
        if ((rc = sceKernelCreateEqueue(&q, "ola flip queue")) < 0) { err_ = "sceKernelCreateEqueue " + hexcode(rc); return false; }
        flip_queue_ = (void *)q;
        sceVideoOutAddFlipEvent(q, video_, 0);
    }

    // Two framebuffers in GPU-visible write-combined memory, like Payload Guest (prot 0x33, type 3).
    if (!fb_[0]) {
        const size_t align = 0x200000;
        size_t total = (FB_BYTES * 2 + align - 1) / align * align;
        off_t phys = 0;
        if ((rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), total, align, 3, &phys)) < 0) {
            err_ = "sceKernelAllocateDirectMemory " + hexcode(rc) + " (pool " + std::to_string(sceKernelGetDirectMemorySize() >> 20) + " MiB)";
            return false;
        }
        void *mem = nullptr;
        if ((rc = sceKernelMapDirectMemory(&mem, total, 0x33, 0, phys, align)) < 0) {
            err_ = "sceKernelMapDirectMemory " + hexcode(rc);
            sceKernelReleaseDirectMemory(phys, total);
            return false;
        }
        fb_[0] = mem;
        fb_[1] = (uint8_t *)mem + FB_BYTES;
    }

    if (!registered_) {
        OrbisVideoOutBufferAttribute attr;
        sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, W, H, W);
        if ((rc = sceVideoOutRegisterBuffers(video_, 0, fb_, 2, &attr)) < 0) { err_ = "sceVideoOutRegisterBuffers " + hexcode(rc); return false; }
        registered_ = true;
        sceVideoOutSetFlipRate(video_, 0);
        last_flip_[0] = last_flip_[1] = -2;
    }

    if (!back_) back_ = (uint32_t *)malloc(FB_BYTES);
    if (!bg_) bg_ = (uint32_t *)malloc(FB_BYTES);
    if (!back_ || !bg_) { err_ = "not enough memory for the screen buffers"; return false; }
    build_background();
    return true;
}

// ---- background ---------------------------------------------------------------------------------
static inline uint32_t pack(int r, int g, int b) { return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b; }

void Gfx::build_background()
{
    // deep navy vertical gradient with two soft glows (purple top-right, teal bottom-left)
    const float top[3] = { 11, 14, 28 }, bot[3] = { 18, 22, 43 };
    const float g1x = W * 0.85f, g1y = H * 0.05f, g1r = 900;   // purple glow
    const float g2x = W * 0.05f, g2y = H * 1.00f, g2r = 800;   // teal glow
    for (int y = 0; y < H; y++) {
        float t = (float)y / H;
        float br = top[0] + (bot[0] - top[0]) * t, bg = top[1] + (bot[1] - top[1]) * t, bb = top[2] + (bot[2] - top[2]) * t;
        uint32_t *row = bg_ + (size_t)y * W;
        for (int x = 0; x < W; x++) {
            float r = br, g = bg, b = bb;
            float d1 = sqrtf((x - g1x) * (x - g1x) + (y - g1y) * (y - g1y)) / g1r;
            if (d1 < 1) { float k = (1 - d1) * (1 - d1) * 0.22f; r += (108 - r) * k; g += (92 - g) * k; b += (231 - b) * k; }
            float d2 = sqrtf((x - g2x) * (x - g2x) + (y - g2y) * (y - g2y)) / g2r;
            if (d2 < 1) { float k = (1 - d2) * (1 - d2) * 0.14f; r += (0 - r) * k; g += (206 - g) * k; b += (201 - b) * k; }
            row[x] = pack((int)r, (int)g, (int)b);
        }
    }
}

void Gfx::begin_frame() { memcpy(back_, bg_, FB_BYTES); }

void Gfx::end_frame()
{
    OrbisKernelEqueue q = (OrbisKernelEqueue)flip_queue_;
    // wait until the buffer we're about to overwrite is no longer on screen
    for (;;) {
        OrbisVideoOutFlipStatus st;
        sceVideoOutGetFlipStatus(video_, &st);
        if ((int64_t)st.flipArg >= last_flip_[cur_] + 1) break;
        OrbisKernelEvent ev;
        int n;
        if (sceKernelWaitEqueue(q, &ev, 1, &n, 0) != 0) break;
    }
    memcpy(fb_[cur_], back_, FB_BYTES);
    sceGnmFlushGarlic();
    flip_count_++;
    sceVideoOutSubmitFlip(video_, cur_, ORBIS_VIDEO_OUT_FLIP_VSYNC, flip_count_);
    last_flip_[cur_] = flip_count_;
    cur_ ^= 1;
}

// ---- shapes ---------------------------------------------------------------------------------------
inline void Gfx::blend(uint32_t *p, Color c, int a)
{
    if (a <= 0) return;
    if (a >= 255) { *p = pack(c.r, c.g, c.b); return; }
    uint32_t d = *p;
    int dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
    *p = pack(dr + ((c.r - dr) * a) / 255, dg + ((c.g - dg) * a) / 255, db + ((c.b - db) * a) / 255);
}

void Gfx::rect(int x, int y, int w, int h, Color c)
{
    int x0 = std::max(cx0_, x), y0 = std::max(cy0_, y), x1 = std::min(cx1_, x + w), y1 = std::min(cy1_, y + h);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = back_ + (size_t)yy * W;
        for (int xx = x0; xx < x1; xx++) blend(&row[xx], c, c.a);
    }
}

// coverage of pixel (px,py) inside a rounded rectangle, 0..255 (anti-aliased corners)
static inline int rr_cover(int px, int py, int x, int y, int w, int h, int r)
{
    float cx = -1, cy = -1;
    if (px < x + r) cx = x + r; else if (px >= x + w - r) cx = x + w - r - 1;
    if (py < y + r) cy = y + r; else if (py >= y + h - r) cy = y + h - r - 1;
    if (cx < 0 || cy < 0) return 255;
    float dx = px - cx, dy = py - cy;
    float d = sqrtf(dx * dx + dy * dy);
    float cov = r - d + 0.5f;
    if (cov >= 1) return 255;
    if (cov <= 0) return 0;
    return (int)(cov * 255);
}

void Gfx::round_rect(int x, int y, int w, int h, int r, Color c)
{
    r = std::min(r, std::min(w, h) / 2);
    int x0 = std::max(cx0_, x), y0 = std::max(cy0_, y), x1 = std::min(cx1_, x + w), y1 = std::min(cy1_, y + h);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = back_ + (size_t)yy * W;
        bool edge_row = yy < y + r || yy >= y + h - r;
        for (int xx = x0; xx < x1; xx++) {
            int cov = (edge_row && (xx < x + r || xx >= x + w - r)) ? rr_cover(xx, yy, x, y, w, h, r) : 255;
            blend(&row[xx], c, cov * c.a / 255);
        }
    }
}

void Gfx::round_rect_grad(int x, int y, int w, int h, int r, Color a, Color b)
{
    r = std::min(r, std::min(w, h) / 2);
    int x0 = std::max(cx0_, x), y0 = std::max(cy0_, y), x1 = std::min(cx1_, x + w), y1 = std::min(cy1_, y + h);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = back_ + (size_t)yy * W;
        bool edge_row = yy < y + r || yy >= y + h - r;
        for (int xx = x0; xx < x1; xx++) {
            int t = w > 1 ? (xx - x) * 255 / (w - 1) : 0;
            Color c = { (uint8_t)(a.r + (b.r - a.r) * t / 255), (uint8_t)(a.g + (b.g - a.g) * t / 255),
                        (uint8_t)(a.b + (b.b - a.b) * t / 255), (uint8_t)(a.a + (b.a - a.a) * t / 255) };
            int cov = (edge_row && (xx < x + r || xx >= x + w - r)) ? rr_cover(xx, yy, x, y, w, h, r) : 255;
            blend(&row[xx], c, cov * c.a / 255);
        }
    }
}

void Gfx::round_outline(int x, int y, int w, int h, int r, int t, Color c)
{
    r = std::min(r, std::min(w, h) / 2);
    int x0 = std::max(cx0_, x), y0 = std::max(cy0_, y), x1 = std::min(cx1_, x + w), y1 = std::min(cy1_, y + h);
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = back_ + (size_t)yy * W;
        for (int xx = x0; xx < x1; xx++) {
            int outer = rr_cover(xx, yy, x, y, w, h, r);
            int inner = (xx >= x + t && xx < x + w - t && yy >= y + t && yy < y + h - t)
                            ? rr_cover(xx, yy, x + t, y + t, w - 2 * t, h - 2 * t, std::max(0, r - t)) : 0;
            int cov = outer - inner;
            if (cov > 0) blend(&row[xx], c, cov * c.a / 255);
        }
    }
}

void Gfx::image_rgb(int x, int y, int w, int h, const uint8_t *rgb, int sw, int sh)
{
    if (!rgb || sw <= 0 || sh <= 0) return;
    for (int yy = 0; yy < h; yy++) {
        int py = y + yy;
        if (py < cy0_ || py >= cy1_) continue;
        const uint8_t *srow = rgb + (size_t)(yy * sh / h) * sw * 3;
        uint32_t *row = back_ + (size_t)py * W;
        for (int xx = 0; xx < w; xx++) {
            int px = x + xx;
            if (px < cx0_ || px >= cx1_) continue;
            const uint8_t *s = srow + (size_t)(xx * sw / w) * 3;
            row[px] = pack(s[0], s[1], s[2]);
        }
    }
}

// ---- text -------------------------------------------------------------------------------------------
static uint32_t next_cp(const std::string &s, size_t &i)
{
    unsigned char c = (unsigned char)s[i];
    uint32_t cp;
    int n;
    if (c < 0x80) { cp = c; n = 1; }
    else if ((c >> 5) == 6) { cp = c & 0x1F; n = 2; }
    else if ((c >> 4) == 14) { cp = c & 0x0F; n = 3; }
    else if ((c >> 3) == 30) { cp = c & 0x07; n = 4; }
    else { i++; return 0xFFFD; }
    if (i + n > s.size()) { i = s.size(); return 0xFFFD; }
    for (int k = 1; k < n; k++) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
    i += n;
    return cp;
}

const Gfx::Glyph &Gfx::glyph(uint32_t cp, int size)
{
    uint64_t key = ((uint64_t)size << 32) | cp;
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
    Glyph g;
    stbtt_fontinfo *fi = (stbtt_fontinfo *)font_;
    float scale = stbtt_ScaleForMappingEmToPixels(fi, (float)size);   // same as FreeType's pixel size
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(fi, (int)cp, &adv, &lsb);
    g.adv = (int)(adv * scale + 0.5f);
    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(fi, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
    g.w = x1 - x0; g.h = y1 - y0;
    g.left = x0; g.top = -y0;
    if (g.w > 0 && g.h > 0) {
        g.bmp.resize((size_t)g.w * g.h);
        stbtt_MakeCodepointBitmap(fi, g.bmp.data(), g.w, g.h, g.w, scale, scale, (int)cp);
    } else { g.w = g.h = 0; }
    return cache_.emplace(key, std::move(g)).first->second;
}

int Gfx::text(int x, int y, const std::string &s, int size, Color c, bool bold)
{
    int base = y + size * 106 / 100;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = next_cp(s, i);
        if (cp == '\n') continue;
        const Glyph &g = glyph(cp, size);
        for (int pass = 0; pass < (bold ? 2 : 1); pass++) {
            int gx = x + g.left + pass, gy = base - g.top;
            for (int r = 0; r < g.h; r++) {
                int py = gy + r;
                if (py < cy0_ || py >= cy1_) continue;
                uint32_t *row = back_ + (size_t)py * W;
                const uint8_t *src = &g.bmp[(size_t)r * g.w];
                for (int k = 0; k < g.w; k++) {
                    int px = gx + k;
                    if (px < cx0_ || px >= cx1_ || !src[k]) continue;
                    blend(&row[px], c, src[k] * c.a / 255);
                }
            }
        }
        x += g.adv + (bold ? 1 : 0);
    }
    return x;
}

int Gfx::text_width(const std::string &s, int size)
{
    int w = 0;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = next_cp(s, i);
        if (cp == '\n') continue;
        w += glyph(cp, size).adv;
    }
    return w;
}

std::vector<std::string> Gfx::wrap(const std::string &s, int size, int max_w)
{
    std::vector<std::string> lines;
    std::string line;
    size_t i = 0;
    auto flush = [&]() { lines.push_back(line); line.clear(); };
    while (i <= s.size()) {
        if (i == s.size()) { if (!line.empty() || lines.empty()) flush(); break; }
        if (s[i] == '\n') { flush(); i++; continue; }
        size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\n') j++;
        std::string word = s.substr(i, j - i);
        std::string cand = line.empty() ? word : line + " " + word;
        if (text_width(cand, size) <= max_w) line = cand;
        else if (line.empty()) {
            // a single word longer than the line: split it
            std::string part;
            size_t k = 0;
            while (k < word.size()) {
                size_t k0 = k;
                next_cp(word, k);
                std::string ch = word.substr(k0, k - k0);
                if (text_width(part + ch, size) > max_w && !part.empty()) { lines.push_back(part); part.clear(); }
                part += ch;
            }
            line = part;
        } else { flush(); line = word; }
        i = (j < s.size() && s[j] == ' ') ? j + 1 : j;
    }
    return lines;
}

// ---- circles and PlayStation button icons (signed-distance shapes, anti-aliased) ------------------
static inline float seg_dist(float px, float py, float ax, float ay, float bx, float by)
{
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float t = (vx * wx + vy * wy) / (vx * vx + vy * vy);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float dx = wx - t * vx, dy = wy - t * vy;
    return sqrtf(dx * dx + dy * dy);
}

void Gfx::circle(int cx, int cy, int r, Color c)
{
    for (int y = cy - r - 1; y <= cy + r + 1; y++) {
        if (y < cy0_ || y >= cy1_) continue;
        uint32_t *row = back_ + (size_t)y * W;
        for (int x = cx - r - 1; x <= cx + r + 1; x++) {
            if (x < cx0_ || x >= cx1_) continue;
            float d = sqrtf((float)(x - cx) * (x - cx) + (float)(y - cy) * (y - cy));
            float cov = r - d + 0.5f;
            if (cov <= 0) continue;
            blend(&row[x], c, (int)((cov >= 1 ? 1 : cov) * c.a));
        }
    }
}

void Gfx::button_icon(int cx, int cy, int r, char kind)
{
    circle(cx, cy, r, rgba(0x2A2F4A));
    Color col = kind == 'x' ? rgba(0x7CB2E8) : kind == 'o' ? rgba(0xFF6F6F) : kind == 's' ? rgba(0xE8A0D0) : rgba(0x3FE0B0);
    float t = r * 0.17f;
    for (int y = cy - r; y <= cy + r; y++) {
        if (y < cy0_ || y >= cy1_) continue;
        uint32_t *row = back_ + (size_t)y * W;
        for (int x = cx - r; x <= cx + r; x++) {
            if (x < cx0_ || x >= cx1_) continue;
            float px = x - cx, py = y - cy, d;
            if (kind == 'x') {
                float a = r * 0.40f;
                d = std::min(seg_dist(px, py, -a, -a, a, a), seg_dist(px, py, -a, a, a, -a));
            } else if (kind == 'o') {
                d = fabsf(sqrtf(px * px + py * py) - r * 0.42f);
            } else if (kind == 's') {
                float a = r * 0.38f;
                d = fabsf(std::max(fabsf(px), fabsf(py)) - a);
            } else {
                float a = r * 0.48f;
                float ax = 0, ay = -a, bx = -a * 0.87f, by = a * 0.5f, ex = a * 0.87f, ey = a * 0.5f;
                d = std::min(seg_dist(px, py, ax, ay, bx, by), std::min(seg_dist(px, py, bx, by, ex, ey), seg_dist(px, py, ex, ey, ax, ay)));
            }
            float cov = t / 2 - d + 0.5f;
            if (cov <= 0) continue;
            blend(&row[x], col, (int)((cov >= 1 ? 1 : cov) * 255));
        }
    }
}
