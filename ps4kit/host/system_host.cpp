#include "../src/pk.h"
#include "../src/system.h"

#include <cstdlib>

namespace pk {

bool jailbreak() { return true; }

std::string sys_path(const std::string &p) {
    const char *root = getenv("PK_ROOT");
    return root ? std::string(root) + p : p;
}

int launch_app(const std::string &title_id) {
    log("Starte %s (PC: nur Protokoll)", title_id.c_str());
    return 0;
}

}  // namespace pk
