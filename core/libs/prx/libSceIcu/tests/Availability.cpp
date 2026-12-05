#include "prx/libSceIcu/libSceIcu.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "prx/libc/include/GuestWriteWatch.hpp"
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

void Require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error("icu availability: " + message);
}

constexpr std::int32_t ZeroError = 0;
constexpr std::int32_t MissingResourceError = 2;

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
        Require(base != nullptr, "VirtualAlloc failed");
#else
        base = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        Require(base != MAP_FAILED, "mmap failed");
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
        Require(VirtualProtect(base, size, PAGE_READONLY, &oldProtect) != 0, "VirtualProtect failed");
#else
        Require(mprotect(base, size, PROT_READ) == 0, "mprotect failed");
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
    auto* buffer = writablePage.At<char>(64);

    {
        const ScopedHostWriteHook hook;
        *status = ZeroError;
        std::memset(buffer, 0, 64);
        errno = EBUSY;
        const auto len = uloc_getName_nid_postfix("EN-us", buffer, 32, status);
        Require(errno == EBUSY, "uloc_getName clobbered errno");
        Require(*status == ZeroError && len == 5, "uloc_getName failed under HostWrite hook");
        Require(std::string(buffer, 5) == "en_US", "uloc_getName output mismatch under HostWrite hook");
        Require(HasRecord(status, sizeof(std::int32_t)), "uloc_getName did not open HostWrite for status");
        Require(HasRecord(buffer, 32), "uloc_getName did not open HostWrite for name");

        g_hostWriteRecords.clear();
        *status = ZeroError;
        std::memset(buffer, 0, 64);
        errno = EBUSY;
        const auto maxLen = uloc_addLikelySubtags_nid_postfix("en", buffer, 64, status);
        Require(errno == EBUSY, "uloc_addLikelySubtags clobbered errno");
        Require(maxLen >= 0 && (*status == ZeroError || *status == MissingResourceError),
            "uloc_addLikelySubtags failed under HostWrite hook");
        Require(HasRecord(status, sizeof(std::int32_t)), "uloc_addLikelySubtags did not open HostWrite for status");
        Require(HasRecord(buffer, 64), "uloc_addLikelySubtags did not open HostWrite for result");

        g_hostWriteRecords.clear();
        *status = ZeroError;
        std::memset(buffer, 0, 64);
        errno = EBUSY;
        const auto minLen = uloc_minimizeSubtags_nid_postfix("en_Latn_US", buffer, 64, status);
        Require(errno == EBUSY, "uloc_minimizeSubtags clobbered errno");
        Require(minLen >= 0 && (*status == ZeroError || *status == MissingResourceError),
            "uloc_minimizeSubtags failed under HostWrite hook");
        Require(HasRecord(status, sizeof(std::int32_t)), "uloc_minimizeSubtags did not open HostWrite for status");
        Require(HasRecord(buffer, 64), "uloc_minimizeSubtags did not open HostWrite for result");

        g_hostWriteRecords.clear();
        *status = ZeroError;
        errno = EBUSY;
        udata_setFileAccess_nid_postfix(0, status);
        Require(errno == EBUSY, "udata_setFileAccess clobbered errno");
        Require(*status == ZeroError, "udata_setFileAccess failed under HostWrite hook");
        Require(HasRecord(status, sizeof(std::int32_t)), "udata_setFileAccess did not open HostWrite for status");

        g_hostWriteRecords.clear();
        *status = MissingResourceError;
        errno = EBUSY;
        udata_setCommonData_nid_postfix(nullptr, status);
        Require(errno == EBUSY, "udata_setCommonData clobbered errno");
        Require(*status == MissingResourceError, "udata_setCommonData altered failing status");
        Require(HasRecord(status, sizeof(std::int32_t)), "udata_setCommonData did not open HostWrite for status");
    }

    {
        MappedPage readOnlyPage;
        auto* roStatus = readOnlyPage.At<std::int32_t>(0);
        auto* roBuffer = readOnlyPage.At<char>(64);
        *roStatus = ZeroError;
        std::memcpy(roBuffer, "keep", 5);
        readOnlyPage.ProtectReadOnly();

        const ScopedHostWriteHook hook;
        errno = EBUSY;
        Require(uloc_getName_nid_postfix("EN-us", roBuffer, 32, status) == 0,
            "uloc_getName accepted read-only name buffer");
        Require(errno == EBUSY, "uloc_getName ro name clobbered errno");
        Require(std::string(roBuffer) == "keep", "uloc_getName modified read-only buffer");
        Require(HasRecord(roBuffer, 32), "uloc_getName ro name did not open HostWrite before GuestWritable");

        g_hostWriteRecords.clear();
        errno = EBUSY;
        udata_setFileAccess_nid_postfix(0, roStatus);
        Require(errno == EBUSY, "udata_setFileAccess ro status clobbered errno");
        Require(*roStatus == ZeroError, "udata_setFileAccess modified read-only status");
        Require(HasRecord(roStatus, sizeof(std::int32_t)), "udata_setFileAccess ro status did not open HostWrite");
    }

    if (GuestWriteWatch::GuestWriteWatchAvailable_nid_postfix()) {
        MappedPage watchedPage;
        auto* watchedStatus = watchedPage.At<std::int32_t>(0);
        auto* watchedBuffer = watchedPage.At<char>(64);
        *watchedStatus = ZeroError;
        std::memset(watchedBuffer, 0, 32);
        const auto baseAddress = reinterpret_cast<std::uintptr_t>(watchedPage.base);
        GuestWriteWatch::GuestWriteWatchRegister_nid_postfix(watchedPage.base, watchedPage.size);
        if (GuestWriteWatch::GuestWriteWatchCovers_nid_postfix(baseAddress, watchedPage.size)) {
            const auto len = uloc_getName_nid_postfix("EN-us", watchedBuffer, 32, watchedStatus);
            Require(len == 5 && *watchedStatus == ZeroError && std::string(watchedBuffer, 5) == "en_US",
                "uloc_getName failed on write-watched guest page");
            Require(GuestWriteWatch::GuestWriteWatchUnregister_nid_postfix(watchedPage.base, watchedPage.size),
                "GuestWriteWatchUnregister failed");
        }
    }
}

}

int main() {
    const auto locales = uloc_countAvailable_nid_postfix();
    Require(locales >= 0, "uloc_countAvailable returned a negative count");
    if (locales > 0) {
        Require(uloc_getAvailable_nid_postfix(0) != nullptr, "uloc_getAvailable returned null for index 0");
    }

    std::int32_t status = ZeroError;
    char maximized[64] = {};
    const auto length = uloc_addLikelySubtags_nid_postfix("en", maximized, 64, &status);
    Require(length >= 0, "uloc_addLikelySubtags returned a negative length");
    Require(status == ZeroError || status == MissingResourceError, "uloc_addLikelySubtags returned an unexpected status");
    if (status == ZeroError) {
        Require(std::string(maximized, static_cast<std::size_t>(length)) == "en_Latn_US",
            "uloc_addLikelySubtags did not maximize en to en_Latn_US");
    }

    status = ZeroError;
    char minimized[64] = {};
    const auto minimizedLength = uloc_minimizeSubtags_nid_postfix("en_Latn_US", minimized, 64, &status);
    Require(minimizedLength >= 0, "uloc_minimizeSubtags returned a negative length");
    Require(status == ZeroError || status == MissingResourceError, "uloc_minimizeSubtags returned an unexpected status");
    if (status == ZeroError) {
        Require(std::string(minimized, static_cast<std::size_t>(minimizedLength)) == "en",
            "uloc_minimizeSubtags did not minimize en_Latn_US to en");
    }

    status = ZeroError;
    char canonical[32] = {};
    const auto canonicalLength = uloc_getName_nid_postfix("EN-us", canonical, 32, &status);
    Require(status == ZeroError, "uloc_getName failed");
    Require(canonicalLength == 5, "uloc_getName returned the wrong length");
    Require(std::string(canonical, static_cast<std::size_t>(canonicalLength)) == "en_US",
        "uloc_getName did not canonicalize EN-us to en_US");

    status = ZeroError;
    char small[4] = {};
    Require(uloc_getName_nid_postfix("en_us", small, 4, &status) == 5, "uloc_getName did not report the required length");
    Require(status != ZeroError, "uloc_getName did not report the overflow");

    const std::uint16_t wide[] = {0x61, 0x62, 0x63};
    Require(ustr_hashUCharsN_nid_postfix(wide, 3) == 136518, "ustr_hashUCharsN hashed abc wrongly");
    Require(ustr_hashUCharsN_nid_postfix(wide, 0) == 0, "ustr_hashUCharsN hashed the empty string wrongly");
    Require(ustr_hashCharsN_nid_postfix("abc", 3) == 136518, "ustr_hashCharsN hashed abc wrongly");
    Require(ustr_hashCharsN_nid_postfix("", 0) == 0, "ustr_hashCharsN hashed the empty string wrongly");
    Require(ustr_hashICharsN_nid_postfix("abc", 3) == 136518, "ustr_hashICharsN hashed abc wrongly");
    Require(ustr_hashICharsN_nid_postfix("ABC", 3) == 136518, "ustr_hashICharsN ignored case");

    status = ZeroError;
    udata_setFileAccess_nid_postfix(0, &status);
    Require(status == ZeroError, "udata_setFileAccess failed");
    TestHostWriteGuards();
    return 0;
}
