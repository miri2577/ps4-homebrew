// GoldHEN-Systemaufruf 500 (wie im GoldHEN Plugin SDK, MIT).
#include "../src/pk.h"
#include "../src/system.h"

#include <orbis/libkernel.h>

#include <cstdint>
#include <cstring>

extern "C" int pk_goldhen_syscall(uint64_t cmd, void *data);

__asm__(
    ".att_syntax prefix\n"
    ".globl pk_goldhen_syscall\n"
    "pk_goldhen_syscall:\n"
    "  movq %rsi, %rdx\n"
    "  movq %rdi, %rsi\n"
    "  movq $500, %rdi\n"
    "  movq $0, %rax\n"
    "  movq %rcx, %r10\n"
    "  syscall\n"
    "  jb 1f\n"
    "  retq\n"
    "1:\n"
    "  movq $-1, %rax\n"
    "  retq\n");

namespace pk {

namespace {
struct JailbreakBackup {
    uint32_t cr_uid, cr_ruid, cr_rgid, cr_groups;
    uint64_t cr_paid;
    uint64_t cr_caps[2];
    void *cr_prison, *fd_cdir, *fd_jdir, *fd_rdir;
};
bool g_done = false;
}  // namespace

bool jailbreak() {
    if (g_done) return true;
    static JailbreakBackup jb;
    memset(&jb, 0, sizeof jb);
    int rc = pk_goldhen_syscall(2 /* GOLDHEN_SDK_CMD_JAILBREAK */, &jb);
    log("GoldHEN-Jailbreak: %d", rc);
    g_done = rc == 0;
    return g_done;
}

std::string sys_path(const std::string &p) { return p; }

int launch_app(const std::string &title_id) {
    struct LncAppParam {
        uint32_t size;
        uint32_t user_id;
        uint32_t app_opt;
        uint64_t crash_report;
        uint32_t check_flag;
    };
    typedef int (*fn_launch)(const char *, const char **, LncAppParam *);
    typedef int (*fn_user)(int32_t *);
    static fn_launch launch = nullptr;
    static fn_user get_user = nullptr;
    if (!launch) {
        int hs = (int)sceKernelLoadStartModule("/system/common/lib/libSceSystemService.sprx", 0, nullptr, 0, nullptr, nullptr);
        int hu = (int)sceKernelLoadStartModule("/system/common/lib/libSceUserService.sprx", 0, nullptr, 0, nullptr, nullptr);
        if (hs >= 0) sceKernelDlsym(hs, "sceSystemServiceLaunchApp", (void **)&launch);
        if (!launch) {
            int hl = (int)sceKernelLoadStartModule("/system/common/lib/libSceLncUtil.sprx", 0, nullptr, 0, nullptr, nullptr);
            if (hl >= 0) sceKernelDlsym(hl, "sceLncUtilLaunchApp", (void **)&launch);
        }
        if (hu >= 0) sceKernelDlsym(hu, "sceUserServiceGetInitialUser", (void **)&get_user);
        log("Starten: Module %d/%d, LaunchApp %p", hs, hu, (void *)launch);
    }
    if (!launch) return -1;
    int32_t user = -1;
    if (get_user) get_user(&user);
    LncAppParam p;
    memset(&p, 0, sizeof p);
    p.size = sizeof p;
    p.user_id = (uint32_t)user;
    int rc = launch(title_id.c_str(), nullptr, &p);
    log("Starte %s (Benutzer 0x%X): 0x%08X", title_id.c_str(), (unsigned)user, (unsigned)rc);
    return rc;
}

}  // namespace pk
