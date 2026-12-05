#include "prx/libSceIcu/libSceIcu.hpp"
#include "prx/libSceIcu/DefaultLocaleName.hpp"
#include "prx/libc/include/General.hpp"
#include "prx/libc/include/GuestArena.hpp"
#include "unicode/urename.h"
#include "unicode/uvernum.h"
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace {

struct ErrnoGuard {
    int saved = errno;
    ~ErrnoGuard() { errno = saved; }
};

class GuestWriteWindow {
public:
    bool Open(void* destination, std::size_t bytes) {
        if (!destination || bytes == 0) return true;
        guard_.emplace(destination, bytes);
        if (!guard_->Open() || !GuestWritable_nid_no_patch(destination, bytes)) {
            guard_.reset();
            return false;
        }
        return true;
    }

private:
    std::optional<GuestArena::HostWrite> guard_;
};

}

extern "C" {

std::int32_t uloc_countAvailable();
const char* uloc_getAvailable(std::int32_t index);
std::int32_t uloc_addLikelySubtags(const char* locale, char* result, std::int32_t capacity, std::int32_t* status);
std::int32_t uloc_getName(const char* localeID, char* name, std::int32_t capacity, std::int32_t* status);
std::int32_t uloc_minimizeSubtags(const char* locale, char* result, std::int32_t capacity, std::int32_t* status);
void udata_setCommonData(const void* data, std::int32_t* status);
void udata_setFileAccess(std::int32_t access, std::int32_t* status);

}

extern "C" {

std::int32_t APS5_VABI uloc_countAvailable_nid_postfix() {
    return uloc_countAvailable();
}

const char* APS5_VABI uloc_getAvailable_nid_postfix(std::int32_t index) {
    return uloc_getAvailable(index);
}

std::int32_t APS5_VABI uloc_addLikelySubtags_nid_postfix(const char* locale, char* result, std::int32_t capacity,
    std::int32_t* status) {
    const ErrnoGuard restoreErrno;
    GuestWriteWindow statusWrite;
    GuestWriteWindow resultWrite;
    if (!statusWrite.Open(status, sizeof(std::int32_t)) ||
        !resultWrite.Open(result, capacity > 0 ? static_cast<std::size_t>(capacity) : 0u)) {
        return 0;
    }
    if (!locale) locale = Icu::DefaultLocaleName();
    return uloc_addLikelySubtags(locale, result, capacity, status);
}

std::int32_t APS5_VABI uloc_minimizeSubtags_nid_postfix(const char* locale, char* result, std::int32_t capacity,
    std::int32_t* status) {
    const ErrnoGuard restoreErrno;
    GuestWriteWindow statusWrite;
    GuestWriteWindow resultWrite;
    if (!statusWrite.Open(status, sizeof(std::int32_t)) ||
        !resultWrite.Open(result, capacity > 0 ? static_cast<std::size_t>(capacity) : 0u)) {
        return 0;
    }
    if (!locale) locale = Icu::DefaultLocaleName();
    return uloc_minimizeSubtags(locale, result, capacity, status);
}

std::int32_t APS5_VABI uloc_getName_nid_postfix(const char* localeID, char* name, std::int32_t capacity,
    std::int32_t* status) {
    const ErrnoGuard restoreErrno;
    GuestWriteWindow statusWrite;
    GuestWriteWindow nameWrite;
    if (!statusWrite.Open(status, sizeof(std::int32_t)) ||
        !nameWrite.Open(name, capacity > 0 ? static_cast<std::size_t>(capacity) : 0u)) {
        return 0;
    }
    if (!localeID) localeID = Icu::DefaultLocaleName();
    return uloc_getName(localeID, name, capacity, status);
}

void APS5_VABI udata_setCommonData_nid_postfix(const void* data, std::int32_t* status) {
    const ErrnoGuard restoreErrno;
    GuestWriteWindow statusWrite;
    if (!statusWrite.Open(status, sizeof(std::int32_t))) return;
    udata_setCommonData(data, status);
}

void APS5_VABI udata_setFileAccess_nid_postfix(std::int32_t access, std::int32_t* status) {
    const ErrnoGuard restoreErrno;
    GuestWriteWindow statusWrite;
    if (!statusWrite.Open(status, sizeof(std::int32_t))) return;
    udata_setFileAccess(access, status);
}

}
