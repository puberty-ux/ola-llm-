"""Turns a Garlic LLM checkout (GPL-3.0, github.com/leonardo-alegria/garlic-llm) into Ola Pro.

Run: python3 pro/patch_garlic.py <garlic checkout>

Every change is an exact text replacement that must match once (the checkout is pinned in pro/GARLIC_COMMIT), so a
different Garlic version fails loudly here instead of building something half patched. Ola's own code is
pro/src/ola_pro.inc, copied into chat/ and included by main.c.
"""

import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
G = Path(sys.argv[1]).resolve()
CHAT = G / "chat"


def patch(rel, pairs, count=1):
    p = G / rel
    s = p.read_text(encoding="utf-8")
    for old, new in pairs:
        n = s.count(old)
        if n != count and not (count == 0 and n >= 1):
            sys.exit(f"{rel}: expected {count or 'some'} of {old[:70]!r}, found {n}")
        s = s.replace(old, new)
    p.write_text(s, encoding="utf-8")
    print("patched", rel)


# ---- the app's name, title ID and libraries --------------------------------------------------------------------------
patch("build_chat.py", [
    ('TITLE, VERSION, TITLE_ID, SUFFIX = "Garlic LLM", "1.21", "PSAI00001", "01"',
     'TITLE, VERSION, TITLE_ID, SUFFIX = "Ola Pro", "1.00", "OLAL00011", "11"'),
    ('CONTENT_ID = f"IV0000-{TITLE_ID}_00-PS4LOCALAICHAT{SUFFIX}"',
     'CONTENT_ID = f"IV0000-{TITLE_ID}_00-OLAPROASSIST00{SUFFIX}"'),
    ('LIBS = ["-lc", "-lm", "-lkernel",',
     'LIBS = ["-lcurl", "-lmbedtls", "-lmbedx509", "-lmbedcrypto", "-lSceNetCtl", "-lc", "-lm", "-lkernel",'),
])

# ---- weights: also in /data/ola/models (Ola's downloads and FTP copies) ----------------------------------------------
patch("chat/engine.c", [
    ('''    int f = open(in_pkg, O_RDONLY);
    if (f >= 0) {
        close(f);
        strcpy(path, in_pkg);
    }
    say("weights: %s", path);''',
     '''    int f = open(in_pkg, O_RDONLY);
    if (f < 0) {   // (Ola Pro) the models folder Ola downloads to
        snprintf(in_pkg, sizeof(in_pkg), "/data/ola/models/%s", base ? base + 1 : path);
        f = open(in_pkg, O_RDONLY);
    }
    if (f >= 0) {
        close(f);
        strcpy(path, in_pkg);
    }
    say("weights: %s", path);'''),
])

# ---- main.c: Ola's prompt, the tool loop, the model files, the log --------------------------------------------------
patch("chat/main.c", [
    ('#include "ui.h"\n', '#include "ui.h"\n#include <sys/stat.h>\n'),
    ('#define LOG_NAME "/data/ps4ai_log"', '#define LOG_NAME "/data/ola/ola_pro_log"'),
    ('#define SYSTEM_PROMPT_TEXT tr(S_SYSTEM_PROMPT)',
     '''// (Ola Pro) pro/src/ola_pro.inc
static const char* ola_system_prompt(void);
static int api_encode_text(uint32_t* ids, int n, int max, const char* text);
static int ola_tool_token(uint32_t token, const uint8_t* bytes, int nb);
static void ola_turn_ended(void);
static void ola_user_turn(void);
static int ola_tool_turn;
static char ola_tool_note[400];
#define SYSTEM_PROMPT_TEXT ola_system_prompt()'''),
    ('static uint32_t sys_ids[2560];', 'static uint32_t sys_ids[8192];'),
    ('sys_n = system_ids(sys_ids, 2560);', 'sys_n = system_ids(sys_ids, 8192);'),
    # the instructions hold the tools block: its tags are Qwen's special tokens
    ('    n = encode_into(ids, n, max - 8, text);\n', '    n = api_encode_text(ids, n, max - 8, text);\n'),
    ('''static void start_turn(const char* user_text) {
''', '''static void start_turn(const char* user_text) {
    ola_user_turn();
'''),
    ('    n = encode_into(ids, n, max - 8, user_text);\n',
     '''    if (ola_tool_turn) {   // (Ola Pro) a tool's result, as Qwen3.5's template writes it
        if (n < max) ids[n++] = IM_START + 21;   // <tool_response>
        n = encode_into(ids, n, max, "\\n");
        n = encode_into(ids, n, max - 16, user_text);
        n = encode_into(ids, n, max, "\\n");
        if (n < max) ids[n++] = IM_START + 22;   // </tool_response>
    } else
        n = encode_into(ids, n, max - 8, user_text);
'''),
    ('''    Msg* m = msg_new(MSG_USER);
    msg_append(m, user_text, strlen(user_text));''',
     '''    Msg* m = msg_new(ola_tool_turn ? MSG_NOTE : MSG_USER);
    const char* shown = ola_tool_turn ? ola_tool_note : user_text;
    msg_append(m, shown, strlen(shown));'''),
    ('''    Msg* m = &msgs[n_msgs - 1];
    for (int i = 0; i < nb; i++) {   // only complete UTF-8''',
     '''    if (ola_tool_token(token, bytes, nb)) return;   // (Ola Pro) a tool call: kept apart, not shown
    Msg* m = &msgs[n_msgs - 1];
    for (int i = 0; i < nb; i++) {   // only complete UTF-8'''),
    ('    if (think_turn) think_finish();\n}', '    if (think_turn) think_finish();\n    ola_turn_ended();\n}'),
    ('int main(void) {\n', '#include "ola_pro.inc"   // (Ola Pro)\n\nint main(void) {\n'),
    ('    __libc.threads_minus_1 = 1;\n', '    __libc.threads_minus_1 = 1;\n    mkdir("/data/ola", 0777);\n'),
    ('    say("video and fonts ready");\n', '    say("video and fonts ready");\n    ola_models_prepare();\n'),
    ('        uint32_t buttons = read_buttons();\n',
     '''        if (!generating && ola_pending) {   // (Ola Pro) a tool call: confirm, run, answer
            ola_run_pending();
            prev = read_buttons();
            continue;
        }
        uint32_t buttons = read_buttons();
'''),
])

# ---- settings of its own, Ola's violet by default --------------------------------------------------------------------
patch("chat/settings.inc", [
    ('#define SETTINGS_FILE "/data/garlic_settings.txt"', '#define SETTINGS_FILE "/data/ola/ola_pro_settings.txt"'),
    ('#define PROMPT_FILE "/data/garlic_prompt.txt"', '#define PROMPT_FILE "/data/ola/ola_pro_prompt.txt"'),
    ('static int set_theme;', 'static int set_theme = 2;   // (Ola Pro) violet'),
])

# ---- the name on screen -----------------------------------------------------------------------------------------------
for rel in ("chat/ui.c", "chat/ui_settings.inc", "chat/ui_voice.inc"):
    patch(rel, [('"Garlic"', '"Ola"'), ('"LLM"', '"Pro"')], count=0)
patch("chat/main.c", [('s.title = L"Garlic LLM";', 's.title = L"Ola Pro";')])
patch("chat/ui.c", [('"Qwen3.5  ·  Parakeet  ·  Nemotron  ·  Chatterbox"',
                     '"Based on Garlic LLM by Leonardo Alegría  ·  Qwen3.5  ·  Parakeet  ·  Chatterbox"')])
for rel in ("chat/ui_strings.inc", "chat/settings.inc"):
    patch(rel, [("Garlic LLM", "Ola Pro")], count=0)
    patch(rel, [("Garlic", "Ola")], count=0)

# ---- Ola's files --------------------------------------------------------------------------------------------------
shutil.copy(HERE / "src" / "ola_pro.inc", CHAT / "ola_pro.inc")
shutil.copy(HERE.parent / "ola" / "assets" / "knowledge" / "ps4.txt", CHAT / "assets" / "ola_ps4.txt")
for f in ("icon0.png", "pic1.png"):
    shutil.copy(HERE / "brand" / f, CHAT / "sce_sys" / f)
shutil.copy(HERE / "brand" / "logo.bin", CHAT / "assets" / "logo.bin")
print("Ola Pro sources ready in", G)
