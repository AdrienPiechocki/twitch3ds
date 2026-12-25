// Threads et verrous : libctru sur 3DS, bibliothèque standard sur PC.
#pragma once
#include <functional>

#ifdef __3DS__
#include <3ds.h>
struct Mutex {
    LightLock l;
    Mutex() { LightLock_Init(&l); }
    void lock() { LightLock_Lock(&l); }
    void unlock() { LightLock_Unlock(&l); }
};
class Worker {
public:
    // urgent : passe avant les décodeurs (réseau, qui attend surtout les données).
    bool start(std::function<void()> fn, bool urgent = false) {
        fn_ = std::move(fn);
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        // Priorité inférieure à l'interface : l'écran reste fluide pendant un chargement.
        t_ = threadCreate(entry, this, 192 * 1024, urgent ? prio : prio + 1, -2, false);
        return t_ != nullptr;
    }
    void join() {
        if (!t_) return;
        threadJoin(t_, U64_MAX);
        threadFree(t_);
        t_ = nullptr;
    }
private:
    static void entry(void* p) { static_cast<Worker*>(p)->fn_(); }
    std::function<void()> fn_;
    Thread t_ = nullptr;
};
#else
#include <mutex>
#include <thread>
using Mutex = std::mutex;
class Worker {
public:
    bool start(std::function<void()> fn, bool = false) { t_ = std::thread(std::move(fn)); return true; }
    void join() { if (t_.joinable()) t_.join(); }
private:
    std::thread t_;
};
#endif

struct Lock {
    Mutex& m;
    explicit Lock(Mutex& mm) : m(mm) { m.lock(); }
    ~Lock() { m.unlock(); }
};
