#include "prx/libc/include/Api.hpp"
#include "prx/libc/include/GuestArena.hpp"
#ifndef _WIN32
#include "prx/libc/include/GuestWriteWatch.hpp"
#endif
#include "prx/libc/include/LibcxxConditionForwards.hpp"
#include "prx/libkernel/include/Api.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct GuestUniqueLock {
    PthreadMutex* mutex;
    bool owns;
    std::uint8_t padding[7]{};
};
static_assert(sizeof(GuestUniqueLock) == 16);

std::atomic<int> forcedForwardError{22};

int APS5_VABI FailingCondOp(PthreadCond*) {
    return forcedForwardError.load(std::memory_order_acquire);
}

int APS5_VABI FailingCondTimedwait(PthreadCond*, PthreadMutex*, const KernelTimespec*) {
    return forcedForwardError.load(std::memory_order_acquire);
}

int APS5_VABI FailingCondWait(PthreadCond*, PthreadMutex*) {
    return forcedForwardError.load(std::memory_order_acquire);
}

struct LibcxxConditionForwardsGuard {
    const LibcxxConditionForwards_nid_no_patch* restore;
    explicit LibcxxConditionForwardsGuard(const LibcxxConditionForwards_nid_no_patch* fallback) : restore(fallback) {}
    ~LibcxxConditionForwardsGuard() { RegisterLibcxxConditionForwards_nid_no_patch(restore); }
    LibcxxConditionForwardsGuard(const LibcxxConditionForwardsGuard&) = delete;
    LibcxxConditionForwardsGuard& operator=(const LibcxxConditionForwardsGuard&) = delete;
};

class ProtectedPages {
public:
    explicit ProtectedPages(std::size_t count) : pageCount(count) {
#ifdef _WIN32
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        pageSize = info.dwPageSize;
        base = static_cast<unsigned char*>(VirtualAlloc(nullptr, pageSize * pageCount, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        Require(base != nullptr, "VirtualAlloc failed");
#else
        const long size = sysconf(_SC_PAGESIZE);
        Require(size > 0, "sysconf(_SC_PAGESIZE) failed");
        pageSize = static_cast<std::size_t>(size);
        void* mapped = mmap(nullptr, pageSize * pageCount, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(mapped != MAP_FAILED, "mmap failed");
        base = static_cast<unsigned char*>(mapped);
#endif
    }

    ~ProtectedPages() {
#ifdef _WIN32
        if (base) VirtualFree(base, 0, MEM_RELEASE);
#else
        if (base) munmap(base, pageSize * pageCount);
#endif
    }

    unsigned char* Page(std::size_t index) { return base + index * pageSize; }
    std::size_t PageSize() const { return pageSize; }

    void ProtectReadOnly(std::size_t index) {
#ifdef _WIN32
        DWORD previous = 0;
        Require(VirtualProtect(Page(index), pageSize, PAGE_READONLY, &previous) != 0, "VirtualProtect failed");
#else
        Require(mprotect(Page(index), pageSize, PROT_READ) == 0, "mprotect failed");
#endif
    }

private:
    unsigned char* base = nullptr;
    std::size_t pageSize = 0;
    std::size_t pageCount = 0;
};

std::uintptr_t g_hostWriteAddr = 0;
std::size_t g_hostWriteBytes = 0;
std::size_t g_hostWriteHits = 0;

void HostWriteHook(std::uintptr_t address, std::size_t bytes) {
    if (address == g_hostWriteAddr && bytes == g_hostWriteBytes) ++g_hostWriteHits;
    errno = EIO;
}

void TestHostWriteGuards() {
    auto expectRejected = [](auto&& fn, const char* label) {
        g_hostWriteHits = 0;
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(&HostWriteHook);
        errno = EINVAL;
        bool threw = false;
        try {
            fn();
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(nullptr);
        Require(threw, label);
        Require(errno == EINVAL, "rejected condition op modified errno");
        Require(g_hostWriteHits == 1, "rejected condition op did not open HostWrite before GuestWritable");
    };

    {
        ProtectedPages pages(1);
        auto* roCond = reinterpret_cast<PthreadCond*>(pages.Page(0));
        *roCond = nullptr;
        pages.ProtectReadOnly(0);

        g_hostWriteAddr = reinterpret_cast<std::uintptr_t>(roCond);
        g_hostWriteBytes = sizeof(PthreadCond);
        expectRejected([&] { _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(roCond); }, "read-only notify_one not rejected");
        expectRejected([&] { _ZNSt3__118condition_variable10notify_allEv_nid_postfix(roCond); }, "read-only notify_all not rejected");
        expectRejected([&] { _ZNSt3__118condition_variableD1Ev_nid_postfix(roCond); }, "read-only cond destructor not rejected");
        Require(*roCond == nullptr, "read-only condition mutated");
    }

    {
        ProtectedPages pages(2);
        auto* rwCond = reinterpret_cast<PthreadCond*>(pages.Page(0));
        *rwCond = nullptr;
        auto* roMutex = reinterpret_cast<PthreadMutex*>(pages.Page(1));
        *roMutex = nullptr;
        pages.ProtectReadOnly(1);
        auto* rwLock = reinterpret_cast<GuestUniqueLock*>(pages.Page(0) + 64);
        rwLock->mutex = roMutex;
        rwLock->owns = true;

        g_hostWriteAddr = reinterpret_cast<std::uintptr_t>(roMutex);
        g_hostWriteBytes = sizeof(PthreadMutex);
        expectRejected([&] { _ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE_nid_postfix(rwCond, rwLock); },
                       "wait with read-only mutex not rejected");
        expectRejected([&] {
            _ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE_nid_postfix(
                rwCond, rwLock, -1);
        }, "timed_wait with read-only mutex not rejected");
    }

    {
        ProtectedPages pages(1);
        auto* rwCond = reinterpret_cast<PthreadCond*>(pages.Page(0));
        auto* rwMutex = reinterpret_cast<PthreadMutex*>(pages.Page(0) + 64);
        auto* rwLock = reinterpret_cast<GuestUniqueLock*>(pages.Page(0) + 128);
        *rwCond = nullptr;
        *rwMutex = nullptr;
        Require(pthread_mutex_init_nid_postfix(rwMutex, nullptr) == 0, "mapped mutex init failed");
        rwLock->mutex = rwMutex;
        rwLock->owns = true;

        g_hostWriteAddr = reinterpret_cast<std::uintptr_t>(rwCond);
        g_hostWriteBytes = sizeof(PthreadCond);
        g_hostWriteHits = 0;
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(&HostWriteHook);
        errno = EINVAL;
        _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(rwCond);
        Require(errno == EINVAL && g_hostWriteHits >= 1, "writable notify_one HostWrite/errno check failed");
        g_hostWriteHits = 0;
        errno = EINVAL;
        _ZNSt3__118condition_variable10notify_allEv_nid_postfix(rwCond);
        Require(errno == EINVAL && g_hostWriteHits >= 1, "writable notify_all HostWrite/errno check failed");
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(nullptr);

        Require(pthread_mutex_lock_nid_postfix(rwMutex) == 0, "mapped mutex lock failed");
        g_hostWriteAddr = reinterpret_cast<std::uintptr_t>(rwMutex);
        g_hostWriteBytes = sizeof(PthreadMutex);
        g_hostWriteHits = 0;
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(&HostWriteHook);
        errno = EINVAL;
        _ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE_nid_postfix(
            rwCond, rwLock, -1);
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(nullptr);
        Require(errno == EINVAL && g_hostWriteHits >= 1, "writable timed_wait HostWrite/errno check failed");
        Require(pthread_mutex_unlock_nid_postfix(rwMutex) == 0, "mapped mutex unlock failed");
        _ZNSt3__118condition_variableD1Ev_nid_postfix(rwCond);

#ifndef _WIN32
        if (GuestWriteWatch::GuestWriteWatchAvailable_nid_postfix()) {
            GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(pages.Page(0), pages.PageSize());
            if (GuestWriteWatch::GuestWriteWatchCovers_nid_postfix(reinterpret_cast<std::uintptr_t>(pages.Page(0)), pages.PageSize())) {
                *rwCond = nullptr;
                const auto ignore = [](void*, std::uintptr_t, std::uintptr_t) {};
                GuestWriteWatch::GuestWriteWatchCollect_nid_postfix(reinterpret_cast<std::uintptr_t>(pages.Page(0)), pages.PageSize(), ignore, nullptr);
                GuestWriteWatch::GuestWriteWatchCollect_nid_postfix(reinterpret_cast<std::uintptr_t>(pages.Page(0)), pages.PageSize(), ignore, nullptr);
                errno = EINVAL;
                _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(rwCond);
                Require(errno == EINVAL, "write-watched notify_one modified errno");
                _ZNSt3__118condition_variableD1Ev_nid_postfix(rwCond);
            }
            GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(pages.Page(0), pages.PageSize());
        }
#endif
        Require(pthread_mutex_destroy_nid_postfix(rwMutex) == 0, "mapped mutex destroy failed");
    }
}

}

int main() {
    static_assert(sizeof(PthreadCond) == sizeof(std::uint64_t));
    PthreadMutex mutex = nullptr;
    PthreadCond condition = nullptr;
    Require(pthread_mutex_init_nid_postfix(&mutex, nullptr) == 0, "pthread mutex init failed");
    GuestUniqueLock lock{&mutex, true};

    std::atomic<int> waiting{0};
    bool ready = false;
    auto waiter = [&] {
        Require(pthread_mutex_lock_nid_postfix(&mutex) == 0, "waiter lock failed");
        ++waiting;
        while (!ready) _ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE_nid_postfix(&condition, &lock);
        Require(pthread_mutex_unlock_nid_postfix(&mutex) == 0, "waiter unlock failed");
    };
    std::thread first(waiter);
    std::thread second(waiter);
    while (waiting.load() != 2) std::this_thread::yield();
    Require(pthread_mutex_lock_nid_postfix(&mutex) == 0, "main lock failed");
    ready = true;
    _ZNSt3__118condition_variable10notify_allEv_nid_postfix(&condition);
    Require(pthread_mutex_unlock_nid_postfix(&mutex) == 0, "main unlock failed");
    first.join();
    second.join();
    Require(condition != nullptr, "condition was not initialized lazily");

    ready = false;
    std::thread third(waiter);
    while (waiting.load() != 3) std::this_thread::yield();
    Require(pthread_mutex_lock_nid_postfix(&mutex) == 0, "signal lock failed");
    ready = true;
    _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(&condition);
    Require(pthread_mutex_unlock_nid_postfix(&mutex) == 0, "signal unlock failed");
    third.join();
    Require(pthread_mutex_lock_nid_postfix(&mutex) == 0, "timed lock failed");
    const auto past = std::chrono::duration_cast<std::chrono::nanoseconds>(
        (std::chrono::system_clock::now() - std::chrono::seconds(1)).time_since_epoch()).count();
    _ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE_nid_postfix(&condition, &lock, past);
    for (const auto beforeEpoch : {std::int64_t{-1}, std::numeric_limits<std::int64_t>::min()})
        _ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE_nid_postfix(&condition, &lock, beforeEpoch);
    Require(pthread_mutex_unlock_nid_postfix(&mutex) == 0, "timed wait did not retain mutex ownership");

    lock.owns = false;
    bool rejected = false;
    try {
        _ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE_nid_postfix(&condition, &lock);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    Require(rejected, "wait accepted a unique_lock without ownership");

    _ZNSt3__118condition_variableD1Ev_nid_postfix(&condition);
    Require(pthread_cond_signal_nid_postfix(&condition) == 22, "destructor did not destroy condition handle");

    bool destroyedOperationsThrew = false;
    try {
        _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(&condition);
        _ZNSt3__118condition_variable10notify_allEv_nid_postfix(&condition);
        _ZNSt3__118condition_variableD1Ev_nid_postfix(&condition);
    } catch (...) {
        destroyedOperationsThrew = true;
    }
    Require(!destroyedOperationsThrew, "noexcept condition_variable operations threw on a destroyed handle");

    PthreadCond uninitialized = nullptr;
    PthreadCond unused = nullptr;
    bool defaultInitializedThrew = false;
    try {
        _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(&uninitialized);
        _ZNSt3__118condition_variable10notify_allEv_nid_postfix(&uninitialized);
        _ZNSt3__118condition_variableD1Ev_nid_postfix(&uninitialized);
        _ZNSt3__118condition_variableD1Ev_nid_postfix(&unused);
    } catch (...) {
        defaultInitializedThrew = true;
    }
    Require(!defaultInitializedThrew, "noexcept condition_variable operations threw on a default-initialized handle");

    static const LibcxxConditionForwards_nid_no_patch libkernelForwards{
        pthread_cond_destroy_nid_postfix,
        pthread_cond_broadcast_nid_postfix,
        pthread_cond_signal_nid_postfix,
        pthread_cond_timedwait_nid_postfix,
        pthread_cond_wait_nid_postfix,
    };
    static const LibcxxConditionForwards_nid_no_patch failingForwards{
        FailingCondOp,
        FailingCondOp,
        FailingCondOp,
        FailingCondTimedwait,
        FailingCondWait,
    };
    {
        LibcxxConditionForwardsGuard forwardsGuard(&libkernelForwards);
        RegisterLibcxxConditionForwards_nid_no_patch(&failingForwards);
        PthreadCond mocked = nullptr;
        for (const int code : {22, 16}) {
            forcedForwardError.store(code, std::memory_order_release);
            bool noexceptThrew = false;
            try {
                _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(&mocked);
                _ZNSt3__118condition_variable10notify_allEv_nid_postfix(&mocked);
                _ZNSt3__118condition_variableD1Ev_nid_postfix(&mocked);
            } catch (...) {
                noexceptThrew = true;
            }
            Require(!noexceptThrew, "noexcept condition_variable methods threw on failing libkernel forwards");

            Require(pthread_mutex_lock_nid_postfix(&mutex) == 0, "failing forward lock failed");
            lock.owns = true;
            int waitError = 0;
            try {
                _ZNSt3__118condition_variable4waitERNS_11unique_lockINS_5mutexEEE_nid_postfix(&mocked, &lock);
            } catch (const std::system_error& error) {
                waitError = error.code().value();
            }
            Require(waitError == code, "wait did not propagate failing forward error as system_error");

            int timedWaitError = 0;
            try {
                _ZNSt3__118condition_variable15__do_timed_waitERNS_11unique_lockINS_5mutexEEENS_6chrono10time_pointINS5_12system_clockENS5_8durationIxNS_5ratioILl1ELl1000000000EEEEEEE_nid_postfix(&mocked, &lock, past);
            } catch (const std::system_error& error) {
                timedWaitError = error.code().value();
            }
            Require(timedWaitError == code, "__do_timed_wait did not propagate failing forward error as system_error");
            Require(pthread_mutex_unlock_nid_postfix(&mutex) == 0, "failing forward unlock failed");
        }
        bool notifyOneRejected = false;
        try {
            _ZNSt3__118condition_variable10notify_oneEv_nid_postfix(nullptr);
        } catch (const std::invalid_argument&) {
            notifyOneRejected = true;
        }
        Require(notifyOneRejected, "notify_one accepted a null condition variable pointer");

        bool notifyAllRejected = false;
        try {
            _ZNSt3__118condition_variable10notify_allEv_nid_postfix(nullptr);
        } catch (const std::invalid_argument&) {
            notifyAllRejected = true;
        }
        Require(notifyAllRejected, "notify_all accepted a null condition variable pointer");

        bool destroyRejected = false;
        try {
            _ZNSt3__118condition_variableD1Ev_nid_postfix(nullptr);
        } catch (const std::invalid_argument&) {
            destroyRejected = true;
        }
        Require(destroyRejected, "destructor accepted a null condition variable pointer");
    }

    Require(pthread_mutex_destroy_nid_postfix(&mutex) == 0, "pthread mutex destroy failed");
    TestHostWriteGuards();
    return 0;
}
