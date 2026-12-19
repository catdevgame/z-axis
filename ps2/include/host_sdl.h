#pragma once

// SDL-typed side of the host layer (host_backend.h), for code that
// draws on top of the game picture or wants the raw events (the debug UI).

#include <SDL3/SDL.h>

#include <functional>

namespace ps2_host
{
    SDL_Window *sdlWindow();
    SDL_GPUDevice *gpuDevice();
    SDL_GPUTextureFormat swapchainFormat();

    // A GPU device for shaders in these formats, as SDL_CreateGPUDevice makes
    // one. clipDistance comes back false where SDL makes none unless told to
    // do without clip distances (a Vulkan GPU without shaderClipDistance:
    // ARM's Mali): that device runs no shader that writes one. ZX_GPU_BARE=1
    // (gs/gs_gpu_formats.h) makes any Vulkan GPU's device that way.
    SDL_GPUDevice *createGpuDevice(SDL_GPUShaderFormat formats, bool debug, bool &clipDistance);
    // Whether gpuDevice() takes shaders that write a clip distance.
    bool gpuClipDistance();

    // Other users of gpuDevice() (the GPU GS renderer) release their
    // resources in these hooks, which shutdown() runs before it destroys
    // the device. Any thread.
    int addGpuDeviceReleaseHook(std::function<void()> hook);
    void removeGpuDeviceReleaseHook(int id);

    // Every event pumpEvents sees, before the host layer handles it.
    using EventHook = std::function<void(const SDL_Event &event)>;
    void setEventHook(EventHook hook);

    // Drawn over the game picture: prepare runs on the frame's command
    // buffer before any pass (uploads), render inside a pass on the
    // swapchain texture.
    struct Overlay
    {
        std::function<void(SDL_GPUCommandBuffer *commands)> prepare;
        std::function<void(SDL_GPUCommandBuffer *commands, SDL_GPURenderPass *pass)> render;
    };
    void setOverlay(Overlay overlay);
    // The window loop's waits on the display (the swapchain's next picture, a present's submit): begin and end
    // run on the waiting thread around each one, and must only note the time. Windows: the platform's display
    // watch, which frees a wait that does not end (platform_windows.cpp). Set before the first frame.
    struct DisplayWaitHooks
    {
        void (*begin)() = nullptr;
        void (*end)() = nullptr;
    };
    void setDisplayWaitHooks(DisplayWaitHooks hooks);
    // Where the last presented picture is in the window, as fractions of
    // the window's width and height (empty before the first): for drawing
    // over the picture itself. The window thread.
    SDL_FRect shownPicture();
}
