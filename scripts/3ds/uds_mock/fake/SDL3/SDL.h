// The two SDL calls the session layer uses, for the desktop loopback test of link_uds.cpp.
#pragma once
#include <chrono>
#include <cstdint>
#include <thread>
inline uint64_t SDL_GetTicks() {
    using namespace std::chrono;
    static const auto t0 = steady_clock::now();
    return static_cast<uint64_t>(duration_cast<milliseconds>(steady_clock::now() - t0).count()) + 1000;
}
inline uint64_t SDL_GetPerformanceCounter() { return static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()); }
inline void SDL_Delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
