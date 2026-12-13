// Hintergrundarbeit: kleiner Thread-Pool auf pthreads (auf PS4 und PC gleich).
// Ergebnisse gibt man per post_main() an den Hauptthread zurück; der ruft
// jeden Frame run_main() auf (GL-Aufrufe nur dort!).
#pragma once

#include <deque>
#include <functional>
#include <pthread.h>
#include <vector>

namespace jobs {

class Mutex {
public:
    Mutex() { pthread_mutex_init(&m_, nullptr); }
    ~Mutex() { pthread_mutex_destroy(&m_); }
    void lock() { pthread_mutex_lock(&m_); }
    void unlock() { pthread_mutex_unlock(&m_); }
    pthread_mutex_t *native() { return &m_; }

private:
    pthread_mutex_t m_;
};

class Lock {
public:
    explicit Lock(Mutex &m) : m_(m) { m_.lock(); }
    ~Lock() { m_.unlock(); }

private:
    Mutex &m_;
};

class Cond {
public:
    Cond() { pthread_cond_init(&c_, nullptr); }
    ~Cond() { pthread_cond_destroy(&c_); }
    void wait(Mutex &m) { pthread_cond_wait(&c_, m.native()); }
    void signal() { pthread_cond_signal(&c_); }
    void broadcast() { pthread_cond_broadcast(&c_); }

private:
    pthread_cond_t c_;
};

// Startet einen Thread mit eigenem Stack (PS4: HTTP/TLS braucht >= 512 KB).
bool spawn(void *(*fn)(void *), void *arg, size_t stack = 1024 * 1024);

class Pool {
public:
    // stack: Stackgröße je Arbeiter
    Pool(int threads, size_t stack = 1024 * 1024);
    // Aufgabe anhängen. front = vor allen wartenden (z. B. sichtbare Bilder).
    void post(std::function<void()> fn, bool front = false);
    // Alle wartenden (noch nicht gestarteten) Aufgaben verwerfen.
    void clear();
    size_t pending();

private:
    static void *entry(void *self);
    Mutex m_;
    Cond c_;
    std::deque<std::function<void()>> q_;
};

// Hauptthread-Warteschlange
void post_main(std::function<void()> fn);
void run_main(int max = 64);

}  // namespace jobs
