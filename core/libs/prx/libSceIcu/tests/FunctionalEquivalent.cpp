#include "prx/libSceIcu/libSceIcu.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include "uresimp.h"
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

static_assert(std::is_same_v<
    decltype(&ures_getFunctionalEquivalent_nid_postfix),
    std::int32_t (APS5_VABI*)(char*, std::int32_t, const char*, const char*, const char*, const char*, std::int8_t*, std::int8_t, std::int32_t*)>);

namespace {

void Require(bool condition) {
    if (!condition) std::abort();
}

std::size_t PageSize() {
#ifdef _WIN32
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize ? static_cast<std::size_t>(info.dwPageSize) : 4096u;
#else
    const long size = sysconf(_SC_PAGESIZE);
    return size > 0 ? static_cast<std::size_t>(size) : 4096u;
#endif
}

struct MappedPage {
    void* base = nullptr;
    std::size_t size = PageSize();

    MappedPage() {
#ifdef _WIN32
        base = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        Require(base != nullptr);
#else
        base = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(base != MAP_FAILED);
#endif
    }

    ~MappedPage() {
        if (!base) return;
#ifdef _WIN32
        VirtualFree(base, 0, MEM_RELEASE);
#else
        munmap(base, size);
#endif
    }

    void ProtectReadOnly() {
#ifdef _WIN32
        DWORD oldProtect = 0;
        Require(VirtualProtect(base, size, PAGE_READONLY, &oldProtect) != 0);
#else
        Require(mprotect(base, size, PROT_READ) == 0);
#endif
    }

    template <typename T>
    T* At(std::size_t offset) const {
        return reinterpret_cast<T*>(static_cast<unsigned char*>(base) + offset);
    }
};

struct HookRecord {
    std::uintptr_t address = 0;
    std::size_t bytes = 0;
};

std::vector<HookRecord> g_hostWriteRecords;

void ClobberErrnoHostWriteHook(std::uintptr_t address, std::size_t bytes) {
    g_hostWriteRecords.push_back({address, bytes});
    errno = EIO;
}

struct ScopedHostWriteHook {
    ScopedHostWriteHook() {
        g_hostWriteRecords.clear();
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(&ClobberErrnoHostWriteHook);
    }
    ~ScopedHostWriteHook() {
        GuestArena::GuestArenaSetHostWriteHook_nid_no_patch(nullptr);
    }
};

bool HasRecord(const void* address, std::size_t bytes) {
    const auto target = reinterpret_cast<std::uintptr_t>(address);
    for (const auto& record : g_hostWriteRecords) {
        if (record.address == target && record.bytes == bytes) return true;
    }
    return false;
}

void TestHostWriteGuards() {
    MappedPage writablePage;
    auto* status = writablePage.At<std::int32_t>(0);
    auto* available = writablePage.At<std::int8_t>(16);
    auto* buffer = writablePage.At<char>(64);

    {
        const ScopedHostWriteHook hook;
        *status = 0;
        *available = -1;
        std::memset(buffer, 0, 64);
        errno = EBUSY;
        const auto len = ures_getFunctionalEquivalent_nid_postfix(
            buffer, 64, nullptr, "calendar", "calendar", "en_US@calendar=gregorian", available, 0, status);
        Require(errno == EBUSY);
        Require(len >= 0);
        Require(HasRecord(status, sizeof(*status)));
        Require(HasRecord(buffer, 64));
        Require(HasRecord(available, sizeof(*available)));

        g_hostWriteRecords.clear();
        *status = 0;
        errno = EBUSY;
        Require(ures_getFunctionalEquivalent_nid_postfix(
            nullptr, 8, nullptr, "calendar", "calendar", "en_US", available, 0, status) == 0);
        Require(errno == EBUSY);
        Require(*status == 1);
        Require(HasRecord(status, sizeof(*status)));
    }

    {
        MappedPage readOnlyPage;
        auto* roStatus = readOnlyPage.At<std::int32_t>(0);
        auto* roAvailable = readOnlyPage.At<std::int8_t>(16);
        auto* roBuffer = readOnlyPage.At<char>(64);
        *roStatus = 0;
        *roAvailable = 7;
        std::memcpy(roBuffer, "keep", 5);
        readOnlyPage.ProtectReadOnly();

        const ScopedHostWriteHook hook;
        bool threw = false;
        errno = EBUSY;
        try {
            ures_getFunctionalEquivalent_nid_postfix(
                buffer, 64, nullptr, "calendar", "calendar", "en_US", available, 0, roStatus);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        Require(threw);
        Require(errno == EBUSY);
        Require(*roStatus == 0);
        Require(HasRecord(roStatus, sizeof(*roStatus)));

        g_hostWriteRecords.clear();
        *status = 0;
        threw = false;
        errno = EBUSY;
        try {
            ures_getFunctionalEquivalent_nid_postfix(
                roBuffer, 64, nullptr, "calendar", "calendar", "en_US", available, 0, status);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        Require(threw);
        Require(errno == EBUSY);
        Require(std::memcmp(roBuffer, "keep", 5) == 0);
        Require(HasRecord(roBuffer, 64));

        g_hostWriteRecords.clear();
        *status = 0;
        threw = false;
        errno = EBUSY;
        try {
            ures_getFunctionalEquivalent_nid_postfix(
                buffer, 64, nullptr, "calendar", "calendar", "en_US", roAvailable, 0, status);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        Require(threw);
        Require(errno == EBUSY);
        Require(*roAvailable == 7);
        Require(HasRecord(roAvailable, sizeof(*roAvailable)));
    }

    if (GuestWriteWatch::GuestWriteWatchAvailable_nid_postfix()) {
        MappedPage watchedPage;
        auto* watchedStatus = watchedPage.At<std::int32_t>(0);
        auto* watchedAvail = watchedPage.At<std::int8_t>(16);
        auto* watchedBuffer = watchedPage.At<char>(64);
        *watchedStatus = 0;
        *watchedAvail = -1;
        std::memset(watchedBuffer, 0, 64);
        const auto baseAddress = reinterpret_cast<std::uintptr_t>(watchedPage.base);
        GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(watchedPage.base, watchedPage.size);
        if (GuestWriteWatch::GuestWriteWatchCovers_nid_postfix(baseAddress, watchedPage.size)) {
            const auto len = ures_getFunctionalEquivalent_nid_postfix(
                watchedBuffer, 64, nullptr, "calendar", "calendar", "en_US@calendar=gregorian", watchedAvail, 0, watchedStatus);
            Require(len >= 0);
            Require(GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(watchedPage.base, watchedPage.size));
        }
    }
}

}

int main() {
    char buffer[64]{};
    std::int8_t available = 0;

    bool threw = false;
    try {
        ures_getFunctionalEquivalent_nid_postfix(buffer, sizeof(buffer), nullptr, "calendar", "calendar", "en_US", &available, 0, nullptr);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    Require(threw);

    std::int32_t incomingFailure = 1;
    Require(ures_getFunctionalEquivalent_nid_postfix(buffer, sizeof(buffer), nullptr, "calendar", "calendar", "en_US", &available, 0, &incomingFailure) == 0);
    Require(incomingFailure == 1);

    std::int32_t status = 0;
    Require(ures_getFunctionalEquivalent_nid_postfix(nullptr, 8, nullptr, "calendar", "calendar", "en_US", &available, 0, &status) == 0);
    Require(status == 1);

    status = 0;
    Require(ures_getFunctionalEquivalent_nid_postfix(buffer, -1, nullptr, "calendar", "calendar", "en_US", &available, 0, &status) == 0);
    Require(status == 1);

    std::array<char, 64> actual{};
    std::array<char, 64> expected{};
    std::int8_t actualAvail = -1;
    std::int8_t expectedAvail = -1;
    std::int32_t actualStatus = 0;
    UErrorCode expectedStatus = U_ZERO_ERROR;

    const auto actualLen = ures_getFunctionalEquivalent_nid_postfix(
        actual.data(), static_cast<std::int32_t>(actual.size()), nullptr, "calendar", "calendar", "en_US@calendar=gregorian", &actualAvail, 0, &actualStatus);
    const auto expectedLen = ures_getFunctionalEquivalent(
        expected.data(), static_cast<std::int32_t>(expected.size()), nullptr, "calendar", "calendar", "en_US@calendar=gregorian", &expectedAvail, 0, &expectedStatus);

    Require(actualLen == expectedLen);
    Require(actualStatus == static_cast<std::int32_t>(expectedStatus));
    Require(actualAvail == expectedAvail);
    Require(std::memcmp(actual.data(), expected.data(), actual.size()) == 0);

    std::int32_t preflightStatus = 0;
    std::int8_t preflightAvail = -1;
    const auto preflightLen = ures_getFunctionalEquivalent_nid_postfix(
        nullptr, 0, nullptr, "calendar", "calendar", "en_US@calendar=gregorian", &preflightAvail, 0, &preflightStatus);
    Require(preflightLen == expectedLen);
    Require(preflightAvail == expectedAvail);

    std::int32_t defaultStatus = 0;
    uloc_setDefault_nid_postfix("de_DE@calendar=gregorian", &defaultStatus);
    Require(defaultStatus <= 0);
    std::array<char, 64> defaultActual{};
    std::array<char, 64> explicitActual{};
    std::int8_t defaultAvail = -1;
    std::int8_t explicitAvail = -1;
    std::int32_t defaultCallStatus = 0;
    std::int32_t explicitCallStatus = 0;
    const auto defaultLen = ures_getFunctionalEquivalent_nid_postfix(
        defaultActual.data(), static_cast<std::int32_t>(defaultActual.size()), nullptr, "calendar", "calendar", nullptr, &defaultAvail, 0, &defaultCallStatus);
    const auto explicitLen = ures_getFunctionalEquivalent_nid_postfix(
        explicitActual.data(), static_cast<std::int32_t>(explicitActual.size()), nullptr, "calendar", "calendar", "de_DE@calendar=gregorian", &explicitAvail, 0, &explicitCallStatus);
    Require(defaultLen == explicitLen);
    Require(defaultCallStatus == explicitCallStatus);
    Require(defaultAvail == explicitAvail);
    Require(std::memcmp(defaultActual.data(), explicitActual.data(), defaultActual.size()) == 0);
    defaultStatus = 0;
    uloc_setDefault_nid_postfix(nullptr, &defaultStatus);
    TestHostWriteGuards();
    return 0;
}
