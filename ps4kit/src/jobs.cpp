#include "jobs.h"

namespace jobs {

namespace {
Mutex g_main_m;
std::deque<std::function<void()>> g_main_q;
}  // namespace

bool spawn(void *(*fn)(void *), void *arg, size_t stack) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    int rc = pthread_create(&t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return rc == 0;
}

Pool::Pool(int threads, size_t stack) {
    for (int i = 0; i < threads; i++) spawn(entry, this, stack);
}

void Pool::post(std::function<void()> fn, bool front) {
    Lock l(m_);
    if (front) q_.push_front(std::move(fn));
    else q_.push_back(std::move(fn));
    c_.signal();
}

void Pool::clear() {
    Lock l(m_);
    q_.clear();
}

size_t Pool::pending() {
    Lock l(m_);
    return q_.size();
}

void *Pool::entry(void *self) {
    Pool *p = (Pool *)self;
    for (;;) {
        std::function<void()> fn;
        {
            Lock l(p->m_);
            while (p->q_.empty()) p->c_.wait(p->m_);
            fn = std::move(p->q_.front());
            p->q_.pop_front();
        }
        fn();
    }
    return nullptr;
}

void post_main(std::function<void()> fn) {
    Lock l(g_main_m);
    g_main_q.push_back(std::move(fn));
}

void run_main(int max) {
    for (int i = 0; i < max; i++) {
        std::function<void()> fn;
        {
            Lock l(g_main_m);
            if (g_main_q.empty()) return;
            fn = std::move(g_main_q.front());
            g_main_q.pop_front();
        }
        fn();
    }
}

}  // namespace jobs
