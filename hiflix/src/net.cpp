#include "net.h"

#include <pthread.h>

namespace net {

namespace {
pthread_key_t g_key;
pthread_once_t g_once = PTHREAD_ONCE_INIT;
void make_key() {
    pthread_key_create(&g_key, [](void *p) { delete (http::Client *)p; });
}
}  // namespace

http::Client &client() {
    pthread_once(&g_once, make_key);
    auto *c = (http::Client *)pthread_getspecific(g_key);
    if (!c) {
        c = new http::Client();
        pthread_setspecific(g_key, c);
    }
    return *c;
}

jobs::Pool &pool() {
    static jobs::Pool *p = new jobs::Pool(2, 1024 * 1024);
    return *p;
}

jobs::Pool &images() {
    static jobs::Pool *p = new jobs::Pool(3, 1024 * 1024);
    return *p;
}

}  // namespace net
