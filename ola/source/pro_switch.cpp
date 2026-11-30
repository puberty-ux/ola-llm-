// Switching from Ola (the mini app over your game) to Ola Pro (Qwen3.5-9B, a full app).
//
// Ola's package carries OlaPro.pkg. The first switch copies it to /data/pkg and installs it the way Nova Vault
// does (sceAppInstUtil with ShellCore's ID, via libjbc); if that fails, the PKG is left in /data/pkg for GoldHEN's
// Package Installer. Then the running game is closed and Ola Pro is started.

#include "pro_switch.h"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <orbis/libkernel.h>
#include <orbis/SystemService.h>

extern "C" {
#include <libjbc.h>
}

static const char *PRO_ID = "OLAL00011";
static const char *PRO_PKG_IN_APP = "/app0/pro/OlaPro.pkg";
static const char *PRO_PKG_DATA = "/data/pkg/OlaPro.pkg";

static bool exists(const char *p) { struct stat st; return stat(p, &st) == 0; }

bool pro_installed() { return exists("/user/app/OLAL00011") || exists("/system_data/priv/appmeta/OLAL00011/param.sfo"); }
bool pro_bundled() { return exists(PRO_PKG_IN_APP); }

static bool copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (!in) return false;
    FILE *out = fopen(to, "wb");
    if (!out) { fclose(in); return false; }
    static char buf[1 << 20];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    fclose(in);
    fclose(out);
    return ok;
}

typedef int32_t (*inst_init_t)(void);
typedef int32_t (*inst_pkg_t)(const char *, void *);

static int install_pkg(const char *path)
{
    int32_t h = sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx", 0, nullptr, 0, nullptr, nullptr);
    inst_init_t p_init = nullptr;
    inst_pkg_t p_install = nullptr;
    if (h <= 0 || sceKernelDlsym(h, "sceAppInstUtilInitialize", (void **)&p_init) < 0 ||
        sceKernelDlsym(h, "sceAppInstUtilAppInstallPkg", (void **)&p_install) < 0)
        return -1;
    jbc_cred cred, old;
    jbc_get_cred(&old);
    cred = old;
    cred.sceProcType = 0x3800000000000010ULL;   // the installer only answers ShellCore's ID
    cred.sonyCred = cred.sonyCred | 0x4000000000000000ULL;
    jbc_set_cred(&cred);
    if (p_init) p_init();
    int ret = p_install(path, nullptr);
    jbc_set_cred(&old);
    return ret;
}

int pro_install(std::string &msg)
{
    if (!pro_bundled()) { msg = "This Ola package doesn't include Ola Pro. Install OlaPro.pkg yourself."; return -1; }
    mkdir("/data/pkg", 0777);
    if (!copy_file(PRO_PKG_IN_APP, PRO_PKG_DATA)) { msg = "Couldn't copy Ola Pro to /data/pkg (is the disk full?)"; return -1; }
    int ret = install_pkg(PRO_PKG_DATA);
    FILE *log = fopen("/data/ola/ola_log.txt", "a");
    if (log) { fprintf(log, "[ola] install Ola Pro: 0x%08X\n", (unsigned)ret); fclose(log); }
    if (ret != 0) {
        msg = "Install it once from Settings > Debug Settings > Package Installer: OlaPro.pkg is in /data/pkg";
        return -1;
    }
    for (int i = 0; i < 120 && !pro_installed(); i++) sceKernelUsleep(500000);   // the installer works in the background
    if (!pro_installed()) { msg = "Ola Pro is installing - check Notifications, then try again"; return 1; }
    unlink(PRO_PKG_DATA);
    msg = "Ola Pro installed";
    return 0;
}

static int launch_once(LncAppParam *p)
{
    int ret = sceSystemServiceLaunchApp(PRO_ID, nullptr, p);
    if (ret < 0) {   // (as Itemzflow does)
        typedef int32_t (*lnc_t)(const char *, const char **, LncAppParam *);
        int32_t h = sceKernelLoadStartModule("/system/common/lib/libSceLncUtil.sprx", 0, nullptr, 0, nullptr, nullptr);
        lnc_t lnc = nullptr;
        if (h > 0 && sceKernelDlsym(h, "sceLncUtilLaunchApp", (void **)&lnc) == 0 && lnc) {
            int r2 = lnc(PRO_ID, nullptr, p);
            if (r2 >= 0) ret = r2;
        }
    }
    return ret;
}

int pro_launch(std::string &msg)
{
    LncAppParam p;
    memset(&p, 0, sizeof(p));
    p.size = sizeof(p);
    p.LaunchAppCheck_flag = LaunchApp_SkipSystemUpdate;
    // First ask the system to start Ola Pro (it closes the running game itself). Only if it refuses, close the game
    // here and ask again: closing the game may close this mini app with it, so that comes last.
    int ret = launch_once(&p);
    int game = -1;
    FILE *log = fopen("/data/ola/ola_log.txt", "a");
    if (log) { fprintf(log, "[ola] launch Ola Pro: 0x%08X\n", (unsigned)ret); fclose(log); }
    if (ret < 0) {
        game = sceSystemServiceGetAppIdOfBigApp();
        if (game > 0) {
            sceSystemServiceKillApp((uint32_t)game, -1, 0, 0);
            sceKernelUsleep(1500000);
            ret = launch_once(&p);
            log = fopen("/data/ola/ola_log.txt", "a");
            if (log) { fprintf(log, "[ola] closed game app %d, launch again: 0x%08X\n", game, (unsigned)ret); fclose(log); }
        }
    }
    if (ret < 0) {
        char b[160];
        snprintf(b, sizeof(b), "The PS4 didn't start Ola Pro (0x%08X). Open it from the home screen.", (unsigned)ret);
        msg = b;
        return -1;
    }
    msg = "Opening Ola Pro…";
    return 0;
}
