// Ola graphics: a small software renderer for a 1920x1080 PS4 screen.
// Draws into a normal-memory back buffer (fast to blend), then copies the finished frame
// into a VideoOut framebuffer (write-combined memory: fast to write, slow to read).
// Screen setup follows Payload Guest (a working PS4 mini app) and the OpenOrbis samples.
// Text uses stb_truetype (built in), so it works the same on the console, in shadPS4 and on a PC.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>

struct Color { uint8_t r, g, b, a; };
static inline Color rgba(uint32_t hex, uint8_t a = 255) { return { (uint8_t)(hex >> 16), (uint8_t)(hex >> 8), (uint8_t)hex, a }; }

class Gfx {
public:
    static const int W = 1920, H = 1080;

    bool init(const char *font_path);       // false if the screen or font failed (error() says which step)
    const std::string &error() const { return err_; }
    void begin_frame();                     // copies the cached background into the back buffer
    void end_frame();                       // waits for the free framebuffer, copies, flips

    // shapes (alpha blended)
    void rect(int x, int y, int w, int h, Color c);
    void round_rect(int x, int y, int w, int h, int r, Color c);
    void round_rect_grad(int x, int y, int w, int h, int r, Color left, Color right);
    void round_outline(int x, int y, int w, int h, int r, int t, Color c);
    void circle(int cx, int cy, int r, Color c);
    // PlayStation face-button icon: kind 'x' cross, 'o' circle, 's' square, 't' triangle
    void button_icon(int cx, int cy, int r, char kind);
    void image_rgb(int x, int y, int w, int h, const uint8_t *rgb, int sw, int sh);  // scaled to w x h

    // text: UTF-8, size in pixels. Returns the x after the last glyph.
    int text(int x, int y, const std::string &s, int size, Color c, bool bold = false);
    int text_width(const std::string &s, int size);
    // Word-wraps to max_w; returns lines. Long words are split.
    std::vector<std::string> wrap(const std::string &s, int size, int max_w);
    int line_height(int size) const { return size * 135 / 100; }

    // clipping rectangle for everything drawn after it (reset with no_clip)
    void clip(int x, int y, int w, int h) { cx0_ = std::max(0, x); cy0_ = std::max(0, y); cx1_ = std::min(W, x + w); cy1_ = std::min(H, y + h); }
    void no_clip() { cx0_ = 0; cy0_ = 0; cx1_ = W; cy1_ = H; }

    // background built once (gradient + glow)
    void build_background();

private:
    struct Glyph { int w = 0, h = 0, left = 0, top = 0, adv = 0; std::vector<uint8_t> bmp; };
    const Glyph &glyph(uint32_t cp, int size);
    void blend(uint32_t *p, Color c, int a);

    int cx0_ = 0, cy0_ = 0, cx1_ = W, cy1_ = H;
    uint32_t *back_ = nullptr, *bg_ = nullptr;
    void *fb_[2] = { nullptr, nullptr };
    int video_ = -1, cur_ = 0;
    bool registered_ = false;
    int64_t flip_count_ = 0;
    int64_t last_flip_[2] = { -1, -1 };
    void *flip_queue_ = nullptr;
    std::string err_;
    std::vector<uint8_t> font_data_;
    void *font_ = nullptr;          // stbtt_fontinfo
    std::unordered_map<uint64_t, Glyph> cache_;
};
