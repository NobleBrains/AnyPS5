#include "prx/libSceAgcDriver/Execution/include/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GuestBufferMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ShaderResources.hpp"
#include "prx/libSceAgcDriver/Submit/include/Acb.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "prx/libc/include/Shutdown.hpp"
#include "VulkanTestDevice.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

constexpr std::uint32_t Lanes = 64;
constexpr std::uint32_t BufferBytes = 131072;
constexpr std::uint32_t ComputeQueue = 0x20;
constexpr std::uint32_t Filled = 8;
constexpr std::uint32_t Fresh = 12;

alignas(256) constexpr std::array<std::uint32_t, 5> StoreCode{0x34020082u, 0x4a040087u, 0xe0701000u, 0x80000201u, 0xbf810000u};

void check(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("staging shadow eviction: " + what);
}

std::uint32_t* NewBlock() {
#ifdef _WIN32
    auto* block = static_cast<std::uint32_t*>(VirtualAlloc(nullptr, BufferBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    auto* block = static_cast<std::uint32_t*>(std::aligned_alloc(BufferBytes, BufferBytes));
#endif
    check(block != nullptr, "cannot allocate a guest block");
    std::memset(block, 0, BufferBytes);
    GuestAllocations::Mutation().Add(block, BufferBytes, true, true, true);
    return block;
}

void Store(std::uint32_t* block, const std::string& what) {
    const auto data = reinterpret_cast<std::uintptr_t>(block);
    const auto codeAddress = reinterpret_cast<std::uintptr_t>(StoreCode.data());
    std::array<std::uint32_t, 23> words{
        0xc0037600u, 0x207u, Lanes, 1u, 1u,
        0xc0017600u, 0x213u, 4u << 1u,
        0xc0047600u, 0x240u, static_cast<std::uint32_t>(data), static_cast<std::uint32_t>((data >> 32u) & 0xffffu), BufferBytes, 0x31016facu,
        0xc0027600u, 0x20cu, static_cast<std::uint32_t>(codeAddress >> 8u), static_cast<std::uint32_t>(codeAddress >> 40u),
        0xc0031500u, 1u, 1u, 1u, 0x8041u,
    };
    Packet packet{words.data(), static_cast<std::uint32_t>(words.size()), 0, {}};
    check(sceAgcDriverSubmitAcb(ComputeQueue, &packet) == 0, what + ": submission failed");
    AgcDriverWaitIdle_nid_postfix();
    AgcDriver::GuestMemory::FlushGpuWrites(data, BufferBytes);
    for (std::uint32_t lane = 0; lane < Lanes; ++lane) {
        const auto value = std::atomic_ref<std::uint32_t>(block[lane]).load(std::memory_order_acquire);
        check(value == lane + 7u, what + ": lane " + std::to_string(lane) + " is " + std::to_string(value) + ", expected " + std::to_string(lane + 7u));
    }
}

void WaitForShadowBytes(std::uint64_t most) {
    for (int wait = 0; wait < 5000 && AgcDriver::Graphics::StagingShadowBytes() > most; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

}

int main() {
    try {
#ifdef _WIN32
        _putenv_s("APS5_WRITTEN_SHADOW_MIN_KIB", "0");
        _putenv_s("APS5_STAGING_SHADOW_MAX_MIB", "1");
        _putenv_s("APS5_NO_ADAPTIVE_STAGING", "1");
#else
        setenv("APS5_WRITTEN_SHADOW_MIN_KIB", "0", 1);
        setenv("APS5_STAGING_SHADOW_MAX_MIB", "1", 1);
        setenv("APS5_NO_ADAPTIVE_STAGING", "1", 1);
#endif
        {
            const auto probe = OpenVulkanTestDevice();
            if (!probe) return VulkanTestSkipped;
        }
        Shader shader{};
        shader.file_header = 0x34333231;
        shader.version = 0x18;
        shader.header_size = sizeof(Shader);
        shader.shader_size = sizeof(StoreCode);
        shader.code = StoreCode.data();
        AgcDriverRegisterShader_nid_postfix(&shader);

        for (std::uint32_t index = 0; index < Filled; ++index) Store(NewBlock(), "filling dispatch " + std::to_string(index));
        const auto limit = AgcDriver::Graphics::StagingShadowLimit();
        const auto filled = AgcDriver::Graphics::StagingShadowBytes();
        check(limit == std::uint64_t{1} << 20u, "the limit is " + std::to_string(limit) + " bytes");
        check(filled > limit / 2u, "the filling dispatches hold only " + std::to_string(filled) + " bytes of shadows");

        std::this_thread::sleep_for(AgcDriver::Graphics::ResourceCache::StagedIdleTime + std::chrono::milliseconds(200));
        Store(NewBlock(), "the first dispatch after the idle time");
        WaitForShadowBytes(limit - limit / 4u);
        check(AgcDriver::Graphics::StagingShadowBytes() <= limit - limit / 4u, std::to_string(AgcDriver::Graphics::StagingShadowBytes()) + " bytes of shadows are still held after the idle builds aged out");

        const auto refused = AgcDriver::Graphics::StagingShadowsRefused();
        for (std::uint32_t index = 0; index < Fresh; ++index) {
            std::this_thread::sleep_for(AgcDriver::Graphics::ResourceCache::StagedIdleTime / 4);
            Store(NewBlock(), "fresh dispatch " + std::to_string(index));
            WaitForShadowBytes(limit - limit / 4u);
        }
        check(AgcDriver::Graphics::StagingShadowsRefused() == refused, std::to_string(AgcDriver::Graphics::StagingShadowsRefused() - refused) + " shadows were refused while idle builds held the limit");
        LibcRunShutdown_nid_postfix();
        std::puts("staging shadow eviction tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        try { LibcRunShutdown_nid_postfix(); } catch (...) {}
        return 1;
    }
}
