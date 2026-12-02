// Ola: an AI assistant that opens over your paused PS4 game.
//
//   Game Help  look at your newest Share screenshot and tell you what to do
//   Chat       ask anything about your PS4, games or homebrew
//   PS4        switch to Ola Pro (Qwen3.5-9B on the GPU: web research, PS4 tools, voice)
//
// Controls: L1/R1 switch tabs, X type, hold R2 to talk, Triangle quick questions, Square ask about your screenshot
// (Game Help) or turn web search on and off (Chat),
// Up/Down scroll, Circle stop/close, hold Circle 2 s to quit. PS button returns to your game and
// Ola stays loaded in the background, ready for the next question.

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>

#include <algorithm>
#include <unistd.h>
#include "gfx.h"
#include "ai.h"
#include "pro_switch.h"
#include "voice.h"

extern "C" {
int sceSystemServiceLoadExec(const char *path, const char *args[]);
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

static Gfx G;

// ---- theme -------------------------------------------------------------------------------------------
static const Color C_TEXT = rgba(0xF2F4FF), C_MUTED = rgba(0x9AA3C7), C_FAINT = rgba(0x6B7399);
static const Color C_CARD = rgba(0x1B2040, 235), C_CARD_EDGE = rgba(0x343B66), C_ACCENT1 = rgba(0x7C5CFF), C_ACCENT2 = rgba(0x3FA9FF);
static const Color C_GOOD = rgba(0x3FE0A0), C_WARN = rgba(0xFFC24A), C_BAD = rgba(0xFF6F6F);
static const int FONT = 32, SMALL = 26;

// ---- state ----------------------------------------------------------------------------------------------
struct Msg {
    bool user;
    std::string text;
    bool has_img = false, img_ready = false;
    std::vector<uint8_t> img;
    int iw = 0, ih = 0;
    bool streaming = false;
    std::string note;           // small label under the bubble, e.g. "Marvel's Spider-Man screenshot"
};

enum Tab { TAB_GAME = 0, TAB_CHAT = 1, TAB_PS4 = 2 };
static const char *TAB_NAMES[3] = { "Game Help", "Chat", "PS4" };
static std::vector<Msg> msgs[3];
static int scroll_px[3] = { 0, 0, 0 };
static int tab = TAB_GAME;
static int stream_tab = -1;

static bool kb_open = false, kb_shift = false;
static int kb_row = 1, kb_col = 0;
static std::string input;
static const char *KB_ROWS[4] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.?" };
static const char *KB_SPECIAL[4] = { "Shift", "Space", "Delete", "Send" };

static bool quick_open = false;
static int quick_sel = 0;
static const std::vector<std::string> QUICK_GAME = {
    "What should I do next?", "Where should I go?", "How do I beat this enemy?", "What is this item or menu?", "Explain this mission",
};
static const std::vector<std::string> QUICK_CHAT = {
    "What are GoldHEN plugins?", "How do I free up storage space?", "How do I keep my PS4 from updating?",
    "What's the difference between rest mode and turning off?", "Recommend a game like Spider-Man",
};

static bool pro_confirm = false;   // "Close your game and open Ola Pro?" is showing
static int g_user = 0;
static float voice_levels[48];
static int voice_nlev = 0;

// Web search before answering (Square on the Chat tab turns it on or off; remembered in /data/ola/settings.txt).
// In Game Help it is used for typed and spoken questions, not for the screenshot quick questions.
static bool web_on = true;
static void web_load()
{
    FILE *f = fopen("/data/ola/settings.txt", "r");
    if (!f) return;
    char line[64];
    while (fgets(line, sizeof(line), f)) if (!strncmp(line, "web=", 4)) web_on = line[4] == '1';
    fclose(f);
}
static void web_save()
{
    FILE *f = fopen("/data/ola/settings.txt", "w");
    if (f) { fprintf(f, "web=%d\n", web_on ? 1 : 0); fclose(f); }
}

static std::string toast;
static uint64_t toast_until = 0;
static uint64_t now_us() { return sceKernelGetProcessTime(); }
static void show_toast(const std::string &s) { toast = s; toast_until = now_us() + 3500000; }

// ---- sending ------------------------------------------------------------------------------------------
static void send(const std::string &question)
{
    if (question.empty()) return;
    if (tab == TAB_PS4) { show_toast("Press X to switch to Ola Pro"); return; }
    if (!g_ai.ready()) { show_toast("Ola is still loading — one moment"); return; }
    if (g_ai.busy()) { show_toast("Ola is still answering — press Circle to stop"); return; }

    Request r;
    r.mode = tab == TAB_GAME ? Mode::Game : Mode::Chat;
    r.question = question;
    r.web = web_on && !(tab == TAB_GAME && std::find(QUICK_GAME.begin(), QUICK_GAME.end(), question) != QUICK_GAME.end());
    for (auto &m : msgs[tab]) if (!m.streaming && !m.text.empty()) r.history.push_back({ m.user, m.text });

    Msg um;
    um.user = true;
    um.text = question;
    if (tab == TAB_GAME && g_ai.has_vision()) {
        Screenshot s = find_newest_screenshot();
        if (!s.path.empty()) {
            r.image_path = s.path;
            r.title_id = s.title_id;
            um.has_img = true;
            std::string g = game_name(s.title_id);
            long ago = (long)(time(nullptr) - s.mtime);
            char when[64] = "";
            if (s.mtime <= 0 || ago < 0 || ago > 365L * 86400) when[0] = 0;   // clock or file time unknown
            else if (ago < 120) snprintf(when, sizeof(when), " · just now");
            else if (ago < 7200) snprintf(when, sizeof(when), " · %ld min ago", ago / 60);
            else if (ago < 172800) snprintf(when, sizeof(when), " · %ld h ago", ago / 3600);
            else snprintf(when, sizeof(when), " · %ld days ago", ago / 86400);
            um.note = (g.empty() ? std::string("Screenshot") : g + " screenshot") + when;
        } else {
            show_toast("No screenshot yet — press SHARE in your game first");
        }
    }
    if (!g_ai.submit(r)) { show_toast("Ola couldn't start — try again"); return; }
    msgs[tab].push_back(um);
    Msg am;
    am.user = false;
    am.streaming = true;
    msgs[tab].push_back(am);
    stream_tab = tab;
    scroll_px[tab] = 0;
}

// ---- layout ---------------------------------------------------------------------------------------------
static const int CHAT_X = 220, CHAT_W = 1480, CHAT_TOP = 200, CHAT_BOT = 880;
static const int BUBBLE_MAX = 1040, PAD = 28;

struct Laid { std::vector<std::string> lines; int w, h; };

// Small models often write Markdown anyway; show it as clean text.
static std::string plain(const std::string &in)
{
    std::string out;
    size_t i = 0;
    bool line_start = true;
    while (i < in.size()) {
        if (line_start && in[i] == ' ') { i++; continue; }                               // indent before a bullet
        if (line_start) {
            size_t j = i;
            while (j < in.size() && in[j] == '#') j++;
            if (j > i && j < in.size() && in[j] == ' ') { i = j + 1; continue; }        // "# Heading"
            if ((in[i] == '*' || in[i] == '-') && i + 1 < in.size() && in[i + 1] == ' ') {
                out += "\xE2\x80\xA2 ";                                                // bullet
                i += 2;
                while (i < in.size() && in[i] == ' ') i++;
                line_start = false;
                continue;
            }
        }
        if (in.compare(i, 2, "**") == 0 || in.compare(i, 2, "__") == 0) { i += 2; continue; }
        if (in[i] == '`') { i++; continue; }
        line_start = in[i] == '\n';
        out += in[i++];
    }
    return out;
}

static Laid lay(const Msg &m)
{
    Laid L;
    std::string t = m.user ? m.text : plain(m.text);
    if (!m.user && t.empty()) t = " ";
    L.lines = G.wrap(t, FONT, BUBBLE_MAX - 2 * PAD);
    int tw = 0;
    for (auto &l : L.lines) tw = std::max(tw, G.text_width(l, FONT));
    L.w = std::max(tw + 2 * PAD, m.has_img ? 480 + 2 * PAD : 0);
    if (!m.user && m.streaming && m.text.empty()) L.w = 300;
    L.h = (int)L.lines.size() * G.line_height(FONT) + 2 * PAD - 8;
    if (m.has_img) L.h += 270 + 20;
    if (!m.note.empty()) L.h += 40;
    return L;
}

static void draw_thinking(int x, int y)
{
    uint64_t t = now_us() / 1000;
    for (int i = 0; i < 3; i++) {
        int phase = (int)((t / 180 + 3 - i) % 3);
        G.circle(x + i * 34, y, 9, phase == 0 ? C_TEXT : C_FAINT);
    }
}

static void draw_bubble(const Msg &m, const Laid &L, int y)
{
    int x = m.user ? CHAT_X + CHAT_W - L.w : CHAT_X + 76;
    int h = L.h - (m.note.empty() ? 0 : 40);
    if (m.user) G.round_rect_grad(x, y, L.w, h, 30, C_ACCENT1, C_ACCENT2);
    else {
        // Ola's avatar
        G.round_rect_grad(CHAT_X, y, 56, 56, 28, C_ACCENT1, C_ACCENT2);
        G.text(CHAT_X + 15, y + 6, "O", 34, C_TEXT, true);
        G.round_rect(x, y, L.w, h, 30, C_CARD);
        G.round_outline(x, y, L.w, h, 30, 2, C_CARD_EDGE);
    }
    int ty = y + PAD - 6;
    if (m.has_img) {
        if (m.img_ready) G.image_rgb(x + PAD, y + PAD, 480, 270, m.img.data(), m.iw, m.ih);
        else {
            G.round_rect(x + PAD, y + PAD, 480, 270, 16, rgba(0xFFFFFF, 30));
            G.text(x + PAD + 150, y + PAD + 115, "Screenshot", SMALL, rgba(0xFFFFFF, 200));
        }
        ty += 270 + 20;
    }
    if (!m.user && m.streaming && m.text.empty()) draw_thinking(x + PAD + 20, ty + 22);
    else for (auto &l : L.lines) { G.text(x + PAD, ty, l, FONT, C_TEXT); ty += G.line_height(FONT); }
    if (!m.note.empty()) {
        int nw = G.text_width(m.note, 22);
        G.text(m.user ? x + L.w - nw - 8 : x + 8, y + h + 8, m.note, 22, C_MUTED);
    }
}

static void draw_empty(int t)
{
    int x = 460, y = 300, w = 1000, h = 420;
    G.round_rect(x, y, w, h, 36, C_CARD);
    G.round_outline(x, y, w, h, 36, 2, C_CARD_EDGE);
    G.round_rect_grad(x + 440, y + 40, 120, 120, 60, C_ACCENT1, C_ACCENT2);
    G.text(x + 476, y + 60, "O", 70, C_TEXT, true);
    std::string title, body;
    if (t == TAB_GAME) {
        title = "Stuck in a game?";
        body = "Press SHARE in your game to take a screenshot, then press the PS button and open Ola. "
               "Press Square and I'll look at your screen and tell you what to do.";
    } else if (t == TAB_CHAT) {
        title = "Ask me anything";
        body = "Questions about your PS4, games, GoldHEN or homebrew. Press X to type, or Triangle for ideas.";
    }
    int tw = G.text_width(title, 44);
    G.text(x + (w - tw) / 2, y + 190, title, 44, C_TEXT, true);
    int yy = y + 265;
    for (auto &l : G.wrap(body, 30, w - 120)) {
        int lw = G.text_width(l, 30);
        G.text(x + (w - lw) / 2, yy, l, 30, C_MUTED);
        yy += G.line_height(30);
    }
}

static void draw_ps4_tab()
{
    int x = 300, y = 196, w = 1320;
    // the Ola Pro card
    G.round_rect(x, y, w, 300, 34, C_CARD);
    G.round_outline(x, y, w, 300, 34, 2, C_ACCENT1);
    G.round_rect_grad(x + 44, y + 44, 96, 96, 48, C_ACCENT1, C_ACCENT2);
    G.text(x + 72, y + 54, "O", 56, C_TEXT, true);
    int tx = G.text(x + 170, y + 40, "Ola Pro", 50, C_TEXT, true);
    const char *chip = "Qwen3.5-9B · GPU";
    G.round_rect(tx + 18, y + 54, G.text_width(chip, 24) + 40, 40, 20, rgba(0xFFFFFF, 26));
    G.text(tx + 38, y + 58, chip, 24, C_TEXT, true);
    G.text(x + 170, y + 108, "A much smarter Ola. It runs on the PS4's graphics chip, so your game has to close.", 28, C_MUTED);
    bool inst = pro_installed();
    const char *state = inst ? "Installed and ready" : pro_bundled() ? "Comes with this app: it installs itself the first time (about a minute)"
                                                               : "Not installed: install OlaPro.pkg with the Package Installer";
    G.circle(x + 184, y + 180, 9, inst ? C_GOOD : C_WARN);
    G.text(x + 206, y + 162, state, 28, C_TEXT);
    G.round_rect_grad(x + 170, y + 216, 470, 60, 30, C_ACCENT1, C_ACCENT2);
    G.button_icon(x + 206, y + 246, 18, 'x');
    G.text(x + 238, y + 228, "Switch to Ola Pro", 30, C_TEXT, true);
    auto note = G.wrap("Save your game first. Ola Pro downloads its AI files (5.2 GB) the first time.", 24, w - 720);
    for (size_t k = 0; k < note.size() && k < 2; k++) G.text(x + 670, y + 214 + (int)k * 32, note[k], 24, C_FAINT);

    struct Item { const char *title, *desc; Color dot; };
    Item items[] = {
        { "Web research", "Searches the internet and reads pages, then tells you where the answer came from.", C_ACCENT2 },
        { "PS4 tools", "System info, games, files, fan, GoldHEN plugins and cheats, update blocking, save backups.", C_GOOD },
        { "Asks first", "Nothing on your PS4 changes until you choose Allow on the screen.", C_WARN },
        { "Voice", "Hold Square to talk; L1 opens hands-free voice mode with spoken answers.", C_ACCENT1 },
    };
    int yy = y + 330;
    for (int i = 0; i < 4; i++) {
        int cx = x + (i % 2) * (w / 2 + 10), cw = w / 2 - 10;
        int cy = yy + (i / 2) * 150;
        G.round_rect(cx, cy, cw, 134, 26, C_CARD);
        G.round_outline(cx, cy, cw, 134, 26, 2, C_CARD_EDGE);
        G.circle(cx + 44, cy + 44, 12, items[i].dot);
        G.text(cx + 76, cy + 22, items[i].title, 32, C_TEXT, true);
        auto lines = G.wrap(items[i].desc, 24, cw - 110);
        for (size_t k = 0; k < lines.size() && k < 2; k++) G.text(cx + 76, cy + 70 + (int)k * 30, lines[k], 24, C_MUTED);
    }
}

static void draw_voice()
{
    bool rec = voice::recording();
    int w = 760, h = 250, x = (Gfx::W - w) / 2, y = 600;
    G.rect(0, 150, Gfx::W, 750, rgba(0x05060F, 120));
    G.round_rect(x, y, w, h, 36, rgba(0x10132A));
    G.round_outline(x, y, w, h, 36, 2, rec ? C_ACCENT2 : C_ACCENT1);
    G.round_rect_grad(x + 40, y + 40, 70, 70, 35, C_ACCENT1, C_ACCENT2);
    // a small microphone
    G.round_rect(x + 66, y + 54, 18, 30, 9, C_TEXT);
    G.rect(x + 74, y + 86, 2, 10, C_TEXT);
    G.rect(x + 64, y + 96, 22, 3, C_TEXT);
    if (rec) {
        char b[64];
        snprintf(b, sizeof(b), "Listening…  %.0f s", voice::seconds());
        G.text(x + 140, y + 44, b, 36, C_TEXT, true);
        G.text(x + 140, y + 92, "Release R2 to send", 26, C_MUTED);
        int n = 48, bw = 10, gap = 4, bx = x + 40, by = y + 210;
        for (int i = 0; i < n; i++) {
            float v = voice_levels[(voice_nlev + i) % n];
            int bh = 6 + (int)(v * 70);
            G.round_rect(bx + i * (bw + gap), by - bh, bw, bh, 4, i % 2 ? C_ACCENT2 : C_ACCENT1);
        }
    } else {
        G.text(x + 140, y + 44, "Understanding what you said…", 36, C_TEXT, true);
        G.text(x + 140, y + 92, "Speech to text runs on your PS4", 26, C_MUTED);
        int dots = (int)(now_us() / 300000) % 4;
        for (int i = 0; i < 3; i++) G.circle(x + 160 + i * 34, y + 180, 10, i < dots ? C_ACCENT2 : rgba(0xFFFFFF, 40));
    }
}

static void draw_pro_confirm()
{
    int w = 980, h = 330, x = (Gfx::W - w) / 2, y = 330;
    G.rect(0, 0, Gfx::W, Gfx::H, rgba(0x05060F, 170));
    G.round_rect(x, y, w, h, 36, rgba(0x10132A));
    G.round_outline(x, y, w, h, 36, 2, C_ACCENT1);
    G.text(x + 50, y + 40, "Close your game and open Ola Pro?", 40, C_TEXT, true);
    G.text(x + 50, y + 108, "Anything you haven't saved in the game is lost.", 28, C_MUTED);
    G.text(x + 50, y + 148, "To come back, open Ola Pro or your game from the home screen.", 28, C_MUTED);
    int hx = x + 50;
    G.round_rect_grad(hx, y + 222, 300, 64, 32, C_ACCENT1, C_ACCENT2);
    G.button_icon(hx + 40, y + 254, 18, 'x');
    G.text(hx + 72, y + 236, "Switch now", 30, C_TEXT, true);
    G.round_rect(hx + 330, y + 222, 240, 64, 32, rgba(0xFFFFFF, 26));
    G.button_icon(hx + 370, y + 254, 18, 'o');
    G.text(hx + 402, y + 236, "Cancel", 30, C_TEXT);
}

static void draw_header()
{
    G.round_rect_grad(70, 46, 84, 84, 42, C_ACCENT1, C_ACCENT2);
    G.text(95, 54, "O", 50, C_TEXT, true);
    G.text(176, 44, "Ola", 54, C_TEXT, true);
    G.text(178, 112, "Your PS4 AI assistant", 24, C_MUTED);

    // tabs
    int tx = 600, ty = 58;
    G.round_rect(tx - 12, ty - 10, 3 * 230 + 24, 76, 38, rgba(0xFFFFFF, 18));
    for (int i = 0; i < 3; i++) {
        int x = tx + i * 230;
        if (i == tab) G.round_rect_grad(x, ty, 220, 56, 28, C_ACCENT1, C_ACCENT2);
        int w = G.text_width(TAB_NAMES[i], 28);
        G.text(x + (220 - w) / 2, ty + 9, TAB_NAMES[i], 28, i == tab ? C_TEXT : C_MUTED, i == tab);
    }
    G.text(tx - 80, ty + 12, "L1", 24, C_FAINT, true);
    G.text(tx + 3 * 230 + 30, ty + 12, "R1", 24, C_FAINT, true);

    // status pill
    std::string st = g_ai.status();
    bool ready = g_ai.ready();
    bool bad = !ready && (st.find("No ") == 0 || st.find("fail") != std::string::npos);
    int sw = G.text_width(st, 24) + 70;
    int sx = 1850 - sw;
    G.round_rect(sx, 62, sw, 50, 25, rgba(0xFFFFFF, 20));
    G.circle(sx + 30, 87, 8, bad ? C_BAD : ready ? C_GOOD : C_WARN);
    G.text(sx + 50, 70, st, 24, C_TEXT);
}

static void draw_hint(int &x, int y, char kind, const char *label)
{
    if (kind) { G.button_icon(x + 18, y + 18, 18, kind); x += 46; }
    x = G.text(x, y + 2, label, 24, C_MUTED) + 36;
}

static void draw_pill_hint(int &x, int y, const char *key, const char *label)
{
    int kw = G.text_width(key, 20) + 24;
    G.round_rect(x, y + 4, kw, 30, 10, rgba(0xFFFFFF, 30));
    G.text(x + 12, y + 7, key, 20, C_TEXT, true);
    x = G.text(x + kw + 10, y + 2, label, 24, C_MUTED) + 36;
}

static void draw_input_bar()
{
    int x = CHAT_X, y = 910, w = CHAT_W, h = 84;
    G.round_rect(x, y, w, h, 42, rgba(0x141833, 240));
    G.round_outline(x, y, w, h, 42, 2, kb_open ? C_ACCENT2 : C_CARD_EDGE);
    std::string shown = input.empty() ? (tab == TAB_GAME ? "Ask about your game…" : "Ask Ola anything…") : input;
    // keep the end of long input visible
    while (G.text_width(shown, 30) > w - 200 && shown.size() > 1) shown.erase(0, 1);
    int ex = G.text(x + 40, y + 20, shown, 30, input.empty() ? C_FAINT : C_TEXT);
    if (kb_open && (now_us() / 500000) % 2 == 0) G.rect(ex + 3, y + 22, 3, 40, C_TEXT);
    G.round_rect_grad(x + w - 140, y + 12, 124, 60, 30, C_ACCENT1, C_ACCENT2);
    G.text(x + w - 112, y + 24, "Send", 28, C_TEXT, true);

    int hx = CHAT_X, hy = 1020;
    if (kb_open) {
        draw_hint(hx, hy, 'x', "Key");
        draw_hint(hx, hy, 's', "Delete");
        draw_hint(hx, hy, 't', "Space");
        draw_pill_hint(hx, hy, "L1", "Shift");
        draw_pill_hint(hx, hy, "R2", "Send");
        draw_hint(hx, hy, 'o', "Close");
    } else if (quick_open) {
        draw_hint(hx, hy, 'x', "Ask");
        draw_hint(hx, hy, 'o', "Close");
    } else {
        draw_hint(hx, hy, 'x', "Type");
        draw_pill_hint(hx, hy, "R2", "Hold to talk");
        draw_hint(hx, hy, 't', "Quick questions");
        if (tab == TAB_GAME) draw_hint(hx, hy, 's', "What should I do next?");
        else draw_hint(hx, hy, 's', web_on ? "Web search: on" : "Web search: off");
        draw_pill_hint(hx, hy, "L1 R1", "Switch");
        draw_hint(hx, hy, 'o', g_ai.busy() ? "Stop" : "Hold to quit");
    }
}

static void draw_keyboard()
{
    int kw = 112, kh = 84, gap = 12;
    int w = 10 * kw + 9 * gap + 80, h = 5 * (kh + gap) + 60;
    int x = (Gfx::W - w) / 2, y = 880 - h - 10;
    G.rect(0, 150, Gfx::W, 750, rgba(0x05060F, 150));
    G.round_rect(x, y, w, h, 36, rgba(0x10132A));
    G.round_outline(x, y, w, h, 36, 2, C_CARD_EDGE);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 10; c++) {
            int kx = x + 40 + c * (kw + gap), ky = y + 30 + r * (kh + gap);
            bool sel = kb_row == r && kb_col == c;
            if (sel) G.round_rect_grad(kx, ky, kw, kh, 18, C_ACCENT1, C_ACCENT2);
            else G.round_rect(kx, ky, kw, kh, 18, rgba(0xFFFFFF, 22));
            char ch[2] = { KB_ROWS[r][c], 0 };
            if (kb_shift && ch[0] >= 'a' && ch[0] <= 'z') ch[0] -= 32;
            int tw = G.text_width(ch, 36);
            G.text(kx + (kw - tw) / 2, ky + 16, ch, 36, C_TEXT, sel);
        }
    int widths[4] = { 2, 4, 2, 2 };
    int kx = x + 40, ky = y + 30 + 4 * (kh + gap);
    for (int i = 0; i < 4; i++) {
        int ww = widths[i] * kw + (widths[i] - 1) * gap;
        bool sel = kb_row == 4 && kb_col == i;
        bool on = i == 0 && kb_shift;
        if (sel || i == 3) G.round_rect_grad(kx, ky, ww, kh, 18, sel ? C_ACCENT1 : rgba(0x3A2F88), sel ? C_ACCENT2 : rgba(0x1F5A99));
        else G.round_rect(kx, ky, ww, kh, 18, on ? rgba(0x7C5CFF, 120) : rgba(0xFFFFFF, 22));
        int tw = G.text_width(KB_SPECIAL[i], 30);
        G.text(kx + (ww - tw) / 2, ky + 20, KB_SPECIAL[i], 30, C_TEXT, sel);
        kx += ww + gap;
    }
}

static void draw_quick()
{
    const auto &list = tab == TAB_GAME ? QUICK_GAME : QUICK_CHAT;
    int w = 900, rowh = 76, h = (int)list.size() * rowh + 110;
    int x = (Gfx::W - w) / 2, y = 880 - h - 10;
    G.rect(0, 150, Gfx::W, 750, rgba(0x05060F, 150));
    G.round_rect(x, y, w, h, 36, rgba(0x10132A));
    G.round_outline(x, y, w, h, 36, 2, C_CARD_EDGE);
    G.text(x + 40, y + 26, tab == TAB_GAME ? "Ask about your screenshot" : "Quick questions", 30, C_MUTED, true);
    for (size_t i = 0; i < list.size(); i++) {
        int ry = y + 84 + (int)i * rowh;
        if ((int)i == quick_sel) G.round_rect_grad(x + 24, ry, w - 48, rowh - 10, 22, C_ACCENT1, C_ACCENT2);
        G.text(x + 52, ry + 14, list[i], 30, C_TEXT, (int)i == quick_sel);
    }
}

static void draw()
{
    G.begin_frame();
    draw_header();

    if (tab == TAB_PS4) draw_ps4_tab();
    else if (msgs[tab].empty()) draw_empty(tab);
    else {
        // lay out from the bottom up
        G.clip(0, CHAT_TOP, Gfx::W, CHAT_BOT - CHAT_TOP);
        int y = CHAT_BOT - 10 + scroll_px[tab];
        for (int i = (int)msgs[tab].size() - 1; i >= 0 && y > CHAT_TOP; i--) {
            Laid L = lay(msgs[tab][i]);
            y -= L.h;
            if (y < CHAT_BOT) draw_bubble(msgs[tab][i], L, y);
            y -= 34;
        }
        G.no_clip();
    }

    if (tab != TAB_PS4) draw_input_bar();
    else {
        int hx = CHAT_X, hy = 1020;
        draw_hint(hx, hy, 'x', "Switch to Ola Pro");
        draw_pill_hint(hx, hy, "L1 R1", "Switch tab");
        draw_hint(hx, hy, 'o', "Hold to quit");
    }
    if (pro_confirm) draw_pro_confirm();
    if (voice::recording() || voice::transcribing()) draw_voice();
    if (kb_open) draw_keyboard();
    if (quick_open) draw_quick();

    if (!toast.empty() && now_us() < toast_until) {
        int tw = G.text_width(toast, 28) + 80;
        G.round_rect((Gfx::W - tw) / 2, 150, tw, 64, 32, rgba(0x2A2F55, 245));
        G.text((Gfx::W - tw) / 2 + 40, 162, toast, 28, C_TEXT);
    }
    G.end_frame();
}

// ---- input --------------------------------------------------------------------------------------------
static int pad_handle = -1;
static uint32_t prev_buttons = 0;
static uint64_t repeat_at = 0, circle_since = 0;

static uint32_t read_buttons()
{
    if (pad_handle < 0) return 0;
    OrbisPadData d;
    if (scePadReadState(pad_handle, &d) != 0 || !d.connected) return 0;
    uint32_t b = d.buttons;
    // left stick acts as the D-pad
    if (d.leftStick.x < 50) b |= ORBIS_PAD_BUTTON_LEFT;
    if (d.leftStick.x > 205) b |= ORBIS_PAD_BUTTON_RIGHT;
    if (d.leftStick.y < 50) b |= ORBIS_PAD_BUTTON_UP;
    if (d.leftStick.y > 205) b |= ORBIS_PAD_BUTTON_DOWN;
    if (d.rightStick.y < 60) b |= 0x40000000;   // right stick up = scroll up
    if (d.rightStick.y > 195) b |= 0x80000000;  // right stick down = scroll down
    return b;
}

static void kb_press()
{
    if (kb_row < 4) {
        char ch = KB_ROWS[kb_row][kb_col];
        if (kb_shift && ch >= 'a' && ch <= 'z') { ch -= 32; kb_shift = false; }
        input += ch;
    } else if (kb_col == 0) kb_shift = !kb_shift;
    else if (kb_col == 1) input += ' ';
    else if (kb_col == 2) { if (!input.empty()) input.pop_back(); }
    else { std::string q = input; input.clear(); kb_open = false; send(q); }
}

static bool handle_input()
{
    uint32_t b = read_buttons();
    uint32_t pressed = b & ~prev_buttons;
    uint64_t t = now_us();
    const uint32_t DIRS = ORBIS_PAD_BUTTON_UP | ORBIS_PAD_BUTTON_DOWN | ORBIS_PAD_BUTTON_LEFT | ORBIS_PAD_BUTTON_RIGHT | 0xC0000000;
    if (b & DIRS & prev_buttons) { if (t >= repeat_at) { pressed |= b & DIRS; repeat_at = t + 90000; } }
    else if (pressed & DIRS) repeat_at = t + 380000;
    prev_buttons = b;
    bool changed = pressed != 0;

    // hold Circle for 2 s to quit (only when nothing is open)
    if ((b & ORBIS_PAD_BUTTON_CIRCLE) && !kb_open && !quick_open && !pro_confirm && !g_ai.busy()) {
        if (!circle_since) circle_since = t;
        else if (t - circle_since > 2000000) sceSystemServiceLoadExec("exit", nullptr);
    } else circle_since = 0;

    if (kb_open) {
        if (pressed & ORBIS_PAD_BUTTON_UP) kb_row = (kb_row + 4) % 5;
        if (pressed & ORBIS_PAD_BUTTON_DOWN) kb_row = (kb_row + 1) % 5;
        int cols = kb_row == 4 ? 4 : 10;
        if (kb_col >= cols) kb_col = cols - 1;
        if (pressed & ORBIS_PAD_BUTTON_LEFT) kb_col = (kb_col + cols - 1) % cols;
        if (pressed & ORBIS_PAD_BUTTON_RIGHT) kb_col = (kb_col + 1) % cols;
        if (pressed & ORBIS_PAD_BUTTON_CROSS) kb_press();
        if (pressed & ORBIS_PAD_BUTTON_SQUARE) { if (!input.empty()) input.pop_back(); }
        if (pressed & ORBIS_PAD_BUTTON_TRIANGLE) input += ' ';
        if (pressed & ORBIS_PAD_BUTTON_L1) kb_shift = !kb_shift;
        if (pressed & (ORBIS_PAD_BUTTON_R2 | ORBIS_PAD_BUTTON_OPTIONS)) { std::string q = input; input.clear(); kb_open = false; send(q); }
        if (pressed & ORBIS_PAD_BUTTON_CIRCLE) kb_open = false;
        return changed;
    }
    if (quick_open) {
        const auto &list = tab == TAB_GAME ? QUICK_GAME : QUICK_CHAT;
        if (pressed & ORBIS_PAD_BUTTON_UP) quick_sel = (quick_sel + (int)list.size() - 1) % (int)list.size();
        if (pressed & ORBIS_PAD_BUTTON_DOWN) quick_sel = (quick_sel + 1) % (int)list.size();
        if (pressed & ORBIS_PAD_BUTTON_CROSS) { quick_open = false; send(list[quick_sel]); }
        if (pressed & (ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_TRIANGLE)) quick_open = false;
        return changed;
    }

    // voice: hold R2 to talk (not on the PS4 tab)
    if (voice::recording()) {
        if (!(b & ORBIS_PAD_BUTTON_R2)) {
            voice::stop();
            std::string e = voice::error();
            if (!e.empty()) show_toast(e);
        }
        return true;
    }
    if ((pressed & ORBIS_PAD_BUTTON_R2) && tab != TAB_PS4 && !pro_confirm && !voice::transcribing()) {
        if (g_ai.busy()) show_toast("Ola is still answering — press Circle to stop");
        else if (!voice::start(g_user)) show_toast(voice::error());
        else { voice_nlev = 0; for (float &v : voice_levels) v = 0; }
        return true;
    }
    if (pro_confirm) {
        if (pressed & ORBIS_PAD_BUTTON_CIRCLE) { pro_confirm = false; prev_buttons = b; return true; }
        if (pressed & ORBIS_PAD_BUTTON_CROSS) {
            pro_confirm = false;
            std::string msg;
            if (!pro_installed()) {
                show_toast("Installing Ola Pro… (about a minute)");
                draw();
                int r = pro_install(msg);
                if (r != 0) { show_toast(msg); prev_buttons = read_buttons(); return true; }
            }
            show_toast("Opening Ola Pro…");
            draw();
            if (pro_launch(msg) < 0) show_toast(msg);
            prev_buttons = read_buttons();
            return true;
        }
        prev_buttons = b;
        return changed;
    }
    if (pressed & ORBIS_PAD_BUTTON_L1) tab = (tab + 2) % 3;
    if (pressed & ORBIS_PAD_BUTTON_R1) tab = (tab + 1) % 3;
    if (pressed & ORBIS_PAD_BUTTON_CROSS) { if (tab == TAB_PS4) pro_confirm = true; else { kb_open = true; kb_row = 1; kb_col = 0; } }
    if (pressed & ORBIS_PAD_BUTTON_TRIANGLE) { if (tab != TAB_PS4) { quick_open = true; quick_sel = 0; } }
    if ((pressed & ORBIS_PAD_BUTTON_SQUARE) && tab == TAB_GAME) send(QUICK_GAME[0]);
    else if ((pressed & ORBIS_PAD_BUTTON_SQUARE) && tab == TAB_CHAT) {
        web_on = !web_on;
        web_save();
        show_toast(web_on ? "Web search on: Ola looks things up before answering" : "Web search off: answers from what Ola knows");
    }
    if ((pressed & ORBIS_PAD_BUTTON_CIRCLE) && g_ai.busy()) g_ai.cancel();
    if (pressed & (ORBIS_PAD_BUTTON_UP | 0x40000000)) scroll_px[tab] += 120;
    if (pressed & (ORBIS_PAD_BUTTON_DOWN | 0x80000000)) scroll_px[tab] = std::max(0, scroll_px[tab] - 120);
    if ((pressed & ORBIS_PAD_BUTTON_OPTIONS) && !g_ai.busy()) { msgs[tab].clear(); scroll_px[tab] = 0; show_toast("Chat cleared"); }
    return changed;
}

// ---- main ---------------------------------------------------------------------------------------------
// Startup steps are written to /data/ola/startup.txt as they happen, so if Ola closes on its own the last line
// shows where. (Before the jailbreak only the app's own folders can be written, so the first line comes after it.)
static void step(const char *what)
{
    FILE *f = fopen("/data/ola/startup.txt", "a");
    if (!f) return;
    fprintf(f, "%s\n", what);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

int main()
{
    // The screen is opened before GoldHEN's jailbreak: with the jailbreak's changed process rights the PS4 may
    // refuse a mini app its screen. If it still fails, it is tried again after the jailbreak.
    bool screen = G.init("/app0/assets/fonts/NotoSans-Regular.ttf");
    std::string err1 = screen ? "" : G.error();

    static uint8_t jb_backup[512];
    ola_syscall(500, 2 /* GoldHEN jailbreak: lets Ola read screenshots and /data */, jb_backup);
    mkdir("/data/ola", 0777);
    {
        FILE *f = fopen("/data/ola/startup.txt", "w");
        if (f) {
            fprintf(f, "Ola 0.11 starting\n1 screen before jailbreak: %s\n", screen ? "ok" : err1.c_str());
            fclose(f);
        }
    }
    mkdir("/data/ola/models", 0777);
    mkdir("/data/ola/guides", 0777);

    if (!screen) {
        screen = G.init("/app0/assets/fonts/NotoSans-Regular.ttf");
        step(screen ? "2 screen after jailbreak: ok" : ("2 screen after jailbreak: " + G.error()).c_str());
    }
    if (!screen) {
        FILE *f = fopen("/data/ola/ola_error.txt", "w");
        if (f) { fprintf(f, "Screen setup failed\nbefore jailbreak: %s\nafter jailbreak: %s\n", err1.c_str(), G.error().c_str()); fclose(f); }
        sceSystemServiceLoadExec("exit", nullptr);
        return 0;
    }

    OrbisUserServiceInitializeParams up;
    up.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
    step("3 screen ready, opening the controller");
    sceUserServiceInitialize(&up);
    scePadInit();
    int user = 0;
    if (sceUserServiceGetInitialUser(&user) == 0) pad_handle = scePadOpen(user, 0, 0, nullptr);
    g_user = user;
    web_load();

    step("4 controller ready, starting the AI");
    g_ai.start();
    step("5 AI thread started, drawing");

    uint64_t last_draw = 0;
    std::string last_status;
    for (;;) {
        bool dirty = handle_input();

        // stream new text into the answer bubble
        if (stream_tab >= 0) {
            bool done = false;
            std::string add = g_ai.take(done);
            Msg *am = nullptr, *um = nullptr;
            auto &v = msgs[stream_tab];
            if (v.size() >= 2) { am = &v[v.size() - 1]; um = &v[v.size() - 2]; }
            if (am && !add.empty()) { am->text += add; dirty = true; }
            if (um && um->has_img && !um->img_ready) {
                if (g_ai.thumbnail(um->img, um->iw, um->ih)) { um->img_ready = true; dirty = true; }
            }
            if (done) {
                if (am) { am->streaming = false; if (am->text.empty()) am->text = "(stopped)"; }
                stream_tab = -1;
                dirty = true;
            }
        }
#ifdef OLA_AUTOTEST
        // Emulator test (shadPS4 in CI): ask a chat question, then a screenshot question, unattended.
        {
            static int step = 0;
            if (step == 0 && g_ai.ready()) { tab = TAB_CHAT; send("What are GoldHEN plugins?"); step = 1; dirty = true; }
            else if (step == 1 && stream_tab < 0) { tab = TAB_GAME; send("What should I do next?"); step = 2; dirty = true; }
            else if (step == 2 && stream_tab < 0) {   // voice: a spoken question from a WAV file
                if (voice::test_wav("/app0/test/voice.wav")) { tab = TAB_CHAT; step = 4; } else step = 5;
            }
            else if (step == 4 && !voice::transcribing() && stream_tab < 0) step = 5;   // (its answer streams first)
            else if (step == 5 && stream_tab < 0) {
                FILE *f = fopen("/data/ola/autotest_done.txt", "w");
                if (f) { fputs("done\n", f); fclose(f); }
                step = 6;
            }
        }
#endif
        std::string st = g_ai.status();
        if (st != last_status) { last_status = st; dirty = true; }
        if (voice::recording()) { voice_levels[voice_nlev++ % 48] = voice::level(); dirty = true; }
        {
            std::string spoken;
            if (voice::result(spoken)) {
                std::string e = voice::error();
                if (!e.empty()) show_toast(e);
                else if (spoken.empty()) show_toast("I didn't catch that — hold R2 and try again");
                else send(spoken);
                dirty = true;
            }
        }

        uint64_t t = now_us();
        bool animating = stream_tab >= 0 || kb_open || voice::recording() || voice::transcribing() ||
                         (!toast.empty() && t < toast_until + 100000);
        // while the AI writes, redraw ~8 times a second so the AI keeps most of the CPU
        uint64_t min_gap = stream_tab >= 0 ? 120000 : 33000;
        static bool pending = false;
        pending = pending || dirty;
        if ((pending && t - last_draw > min_gap) || (animating && t - last_draw > 120000) || t - last_draw > 1000000) {
            pending = false;
            draw();
            last_draw = t;
            static bool first = true;
            if (first) { first = false; step("6 first screen drawn"); }
        } else {
            sceKernelUsleep(16000);
        }
    }
}
