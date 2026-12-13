// GoldHEN-Systemaufruf 500 (wie im GoldHEN Plugin SDK, MIT).
#include "../src/pk.h"
#include "../src/system.h"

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

}  // namespace pk
