#pragma once

#include <cstdint>
#include <cstdlib>

// The window loop's swapchain picture asked for without SDL's wait
// (Direct3D 12, VSync at a fixed refresh).
//
// SDL 3.4's Direct3D 12 driver waits for the swapchain's oldest picture
// (SDL_WaitAndAcquireGPUSwapchainTexture: D3D12_WaitForFences) holding the
// lock every SDL_SubmitGPUCommandBuffer takes. With VSync the window loop
// sits in that wait for most of every refresh, so each GPU submit the GS
// worker makes for the game's frame stands at the lock until the display's
// next refresh: measured on a 144 Hz display (lane present2, the app's own
// frame trace), 931 of 962 GS submits ended as the window's wait ended, 9.5
// of a game frame's 16.7 ms, and the EE waited 3.4 ms a frame for the GS;
// with the game's frame over its budget the game ran at half speed with
// VSync on and at nine tenths with it off (public issue 6). It is the wait
// of the full-screen start that stopped (platform_windows.cpp's display
// watch), at its everyday length.
//
// So the window loop asks without waiting (SDL_AcquireGPUSwapchainTexture:
// no picture yet is no error and no lock is held) and again after a short
// sleep until the picture is there, kGiveUpNs at most; then SDL's waiting
// acquire, as before: a display that stopped answering is still the display
// watch's to end. The loop's DisplayWait covers the asking too, so the
// display wait hooks see one wait, from the first ask to the picture.
//
// Not with variable refresh (each frame is presented when it is ready and
// the wait is short), not without VSync (no wait), not while interpolating
// (waitForRefresh has its own asking there), and only on Direct3D 12 (SDL's
// Vulkan and Metal drivers wait for the fence and for the next picture before
// they take that lock).
namespace zx::acquire_poll
{
    // The sleep between two asks, by the window thread's CPU (lane present2, a 144 Hz display, DM2's Train Yard,
    // ms a game frame): SDL's waiting acquire 0.76, asking every 200 us 0.87, every 500 us 0.81, every 1000 us
    // 0.78; the GS worker's submits (0.11 ms a game frame against 9.37) and the game's rate with its frame near
    // the budget (60.0 against 52.5 to 53.0) are the same at all three. 500 us: half of what 200 us costs, and
    // the picture taken at most half a millisecond after it is free, well inside a 240 Hz display's 4.2 ms.
    constexpr int64_t kDefaultSleepNs = 500'000;
    constexpr int64_t kGiveUpNs = 100'000'000;

    // ZX_ACQUIRE_POLL (developer switch): "0" or "off" is SDL's waiting
    // acquire as it was; a number is the sleep between two asks in
    // microseconds (50 to 5000); anything else, or unset, the default.
    inline int64_t sleepNs(const char *value)
    {
        if (!value || !value[0])
            return kDefaultSleepNs;
        if (value[0] == 'o' && value[1] == 'f' && value[2] == 'f' && value[3] == '\0')
            return 0;
        char *end = nullptr;
        const long us = std::strtol(value, &end, 10);
        if (end == value || *end != '\0')
            return kDefaultSleepNs;
        if (us == 0)
            return 0;
        if (us < 50 || us > 5000)
            return kDefaultSleepNs;
        return static_cast<int64_t>(us) * 1000;
    }

    // Whether the window loop asks by poll: sleep is sleepNs()'s.
    inline bool wanted(bool direct3d12, bool vsync, bool variableRefresh, bool interpolating, int64_t sleep)
    {
        return direct3d12 && vsync && !variableRefresh && !interpolating && sleep > 0;
    }
}
