// Ola LLM installer: a tiny PS4 app that does the plugin setup for you.
//
// Open it from the home screen and it:
//   1. copies mem_probe.prx into /data/GoldHEN/plugins/ (built into this app)
//   2. adds mem_probe to /data/GoldHEN/plugins.ini, keeping anything already in it
//   3. if a USB drive is plugged in and mem_probe has results, copies them to
//      <usb>/ola_results/ so you can send them from your phone
// Then it shows what it did as a notification and closes.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <orbis/libkernel.h>

#include "mem_probe_prx.h"   // generated at build time: mem_probe_prx[] / mem_probe_prx_len

#define GH_DIR      "/data/GoldHEN"
#define PLUGIN_DIR  GH_DIR "/plugins"
#define PLUGIN_PATH PLUGIN_DIR "/mem_probe.prx"
#define INI_PATH    GH_DIR "/plugins.ini"
#define RESULTS_DIR GH_DIR "/mem_probe"

int sceSystemServiceLoadExec(const char *path, const char *args[]);

// ---- GoldHEN jailbreak (lets this app reach /data/GoldHEN and the USB drive) ----------------------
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

static int goldhen_jailbreak(void)
{
    static uint8_t backup[512];                     // GoldHEN fills its jailbreak_backup struct here
    return (int)ola_syscall(500, 2 /* GOLDHEN_SDK_CMD_JAILBREAK */, backup);
}

// ---- helpers -------------------------------------------------------------------------------------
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

static int exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    int bad = fclose(f) != 0 || w != len;
    return bad ? -1 : 0;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t r = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[r] = 0;
    if (len) *len = r;
    return buf;
}

static int copy_file(const char *from, const char *to)
{
    size_t n = 0;
    char *buf = read_file(from, &n);
    if (!buf) return -1;
    int r = write_file(to, buf, n);
    free(buf);
    return r;
}

// ---- step 2: plugins.ini --------------------------------------------------------------------------
// Returns 0 = already there, 1 = added, -1 = failed.
static int add_to_ini(void)
{
    const char *line = PLUGIN_PATH;
    size_t len = 0;
    char *ini = read_file(INI_PATH, &len);

    if (ini && strstr(ini, "mem_probe.prx")) { free(ini); return 0; }

    size_t cap = len + 256;
    char *out = malloc(cap);
    if (!out) { free(ini); return -1; }
    out[0] = 0;

    char *def = ini ? strstr(ini, "[default]") : NULL;
    if (def) {
        // insert our line right after the "[default]" header line
        char *eol = strchr(def, '\n');
        size_t head = eol ? (size_t)(eol - ini) + 1 : len;
        memcpy(out, ini, head);
        out[head] = 0;
        if (!eol) strcat(out, "\n");
        strcat(out, line);
        strcat(out, "\n");
        if (eol) strcat(out, ini + head);
    } else {
        if (ini) {
            strcpy(out, ini);
            if (len && ini[len - 1] != '\n') strcat(out, "\n");
            strcat(out, "\n");
        }
        strcat(out, "[default]\n");
        strcat(out, line);
        strcat(out, "\n");
    }

    if (ini && !exists(INI_PATH ".bak")) copy_file(INI_PATH, INI_PATH ".bak");   // keep the original once
    int r = write_file(INI_PATH, out, strlen(out));
    free(out);
    free(ini);
    return r == 0 ? 1 : -1;
}

// ---- step 3: results to USB -------------------------------------------------------------------------
// Returns how many files were copied, or -1 if there is no USB drive.
static int export_results(char *usb_out, size_t usb_out_len)
{
    const char *usb = NULL;
    static const char *drives[] = { "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3" };
    for (int i = 0; i < 4; i++) if (is_dir(drives[i])) { usb = drives[i]; break; }
    if (!usb) return -1;

    DIR *d = opendir(RESULTS_DIR);
    if (!d) return 0;

    char dest[256];
    snprintf(dest, sizeof(dest), "%s/ola_results", usb);
    mkdir(dest, 0777);
    snprintf(usb_out, usb_out_len, "%s", dest);

    int copied = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char from[512], to[512];
        snprintf(from, sizeof(from), RESULTS_DIR "/%s", e->d_name);
        snprintf(to, sizeof(to), "%s/%s", dest, e->d_name);
        if (!is_dir(from) && copy_file(from, to) == 0) copied++;
    }
    closedir(d);
    sync();
    return copied;
}

// ---- main ---------------------------------------------------------------------------------------
int main(void)
{
    char msg[1024], usb_dir[256] = "";

    goldhen_jailbreak();

    if (!is_dir(GH_DIR)) {
        notify("Ola installer: GoldHEN folder not found.\nLoad GoldHEN first, then open this app again.");
        goto done;
    }

    mkdir(PLUGIN_DIR, 0777);
    int prx_ok = write_file(PLUGIN_PATH, mem_probe_prx, mem_probe_prx_len) == 0;
    int ini = add_to_ini();
    int results = export_results(usb_dir, sizeof(usb_dir));

    if (!prx_ok || ini < 0) {
        snprintf(msg, sizeof(msg), "Ola installer: setup FAILED\nplugin copy: %s\nplugins.ini: %s",
                 prx_ok ? "ok" : "failed", ini < 0 ? "failed" : "ok");
    } else {
        int n = snprintf(msg, sizeof(msg), "Ola installer: mem_probe 1.1 installed%s\n"
                         "Turn on GoldHEN > Plugins > Enable plugins, then start your game.",
                         ini == 1 ? " and added to plugins.ini" : "");
        if (results > 0)
            snprintf(msg + n, sizeof(msg) - n, "\nCopied %d result file(s) to %s", results, usb_dir);
        else if (results == 0)
            snprintf(msg + n, sizeof(msg) - n, "\nNo results yet to copy to USB.");
    }
    notify(msg);

done:
    sceKernelUsleep(4 * 1000 * 1000);    // give the notification time to appear
    sceSystemServiceLoadExec("exit", NULL);
    for (;;) sceKernelUsleep(1000 * 1000);
    return 0;
}
