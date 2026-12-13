#include "../src/system.h"

#include <cstdlib>

namespace pk {

bool jailbreak() { return true; }

std::string sys_path(const std::string &p) {
    const char *root = getenv("PK_ROOT");
    return root ? std::string(root) + p : p;
}

}  // namespace pk
