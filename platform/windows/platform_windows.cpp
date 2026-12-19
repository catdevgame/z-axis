#include "platform/platform.h"

#include "host_backend.h"
#include "host_sdl.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// Windows front end: the game files sit next to the executable, messages are
// message boxes. The macOS menus' items are in the window's system menu (the
// title bar's icon, a right click on the title bar, or Alt+Space in every
// display mode): the app menu's Settings..., the View menu's toggles (Full
// Screen, Integer Scaling, Widescreen, Renderer, Pause in Background, Map
// Window, each acting on the same setting as the macOS item) and the File
// menu's Switch Game..., Show Settings Folder and Show Logs Folder. Full
// screen is also Alt+Enter or F11 (in app.cpp). Full Screen is the window
// library's; Borderless is the game window itself, without its frame, over
// the whole display.

namespace zx_app::platform
{
    namespace
    {
        std::wstring wide(const std::string &text)
        {
            if (text.empty())
                return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            std::wstring out(static_cast<size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
            return out;
        }

        // The game window, so that boxes are modal to it.
        HWND ownerWindow()
        {
            HWND window = GetActiveWindow();
            return window ? window : nullptr;
        }

        // The game window (the host's SDL window), not the map window.
        HWND gameWindow()
        {
            SDL_Window *window = ps2_host::sdlWindow();
            if (!window)
                return nullptr;
            return static_cast<HWND>(
                SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        }

        std::unique_ptr<MenuActions> g_actions;
        std::function<void()> g_openSettings;
        std::function<bool()> g_openSettingsAvailable;

        // The system menu's own items. Their ids are below 0xF000 (the
        // system's SC_ commands) with the low four bits clear, which
        // Windows keeps for itself in WM_SYSCOMMAND.
        enum MenuItem : UINT
        {
            kSettingsItem = 0x0010,
            kSwitchGameItem = 0x0020,
            kSettingsFolderItem = 0x0030,
            kLogsFolderItem = 0x0040,
            kFullScreenItem = 0x0050,
            kIntegerScalingItem = 0x0060,
            kWidescreenItem = 0x0070,
            kPauseInBackgroundItem = 0x0080,
            kMapWindowItem = 0x0090,
            // The Renderer submenu: the CPU renderer, then the GPU one at
            // 1x to 4x (kRendererGpuItem + (scale - 1) * kRendererStep).
            kRendererCpuItem = 0x0100,
            kRendererGpuItem = 0x0110,
            kRendererStep = 0x0010,
        };
        constexpr int kRendererScales = 4;
        HMENU g_rendererMenu = nullptr;

        // The window's procedure before the menu's (the window library's).
        WNDPROC g_windowProcedure = nullptr;

        void showFolder(const std::filesystem::path &folder)
        {
            ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }

        bool g_borderless = false;

        // Full screen or borderless, as Alt+Enter toggles it (app.cpp): the
        // borderless window goes back to a window, else the window
        // library's full screen.
        bool fullScreenNow()
        {
            return g_borderless || ps2_host::windowFullscreen();
        }

        void toggleFullScreenItem()
        {
            if (!toggleFullscreen())
                ps2_host::setWindowFullscreen(!ps2_host::windowFullscreen());
        }

        void call(const std::function<void()> &action)
        {
            if (action)
                action();
        }

        // An item chosen: true when it is one of the app's.
        bool runMenuItem(UINT item)
        {
            switch (item)
            {
            case kSettingsItem:
                if (g_openSettings)
                    g_openSettings();
                return true;
            case kSwitchGameItem:
                if (g_actions && g_actions->switchGame)
                    g_actions->switchGame();
                return true;
            case kSettingsFolderItem:
                if (g_actions)
                    showFolder(g_actions->settingsFolder);
                return true;
            case kLogsFolderItem:
                if (g_actions)
                    showFolder(g_actions->logsFolder);
                return true;
            case kFullScreenItem:
                toggleFullScreenItem();
                return true;
            case kIntegerScalingItem:
                if (g_actions)
                    call(g_actions->toggleIntegerScaling);
                return true;
            case kWidescreenItem:
                if (g_actions)
                    call(g_actions->toggleWidescreen);
                return true;
            case kPauseInBackgroundItem:
                if (g_actions)
                    call(g_actions->togglePauseInBackground);
                return true;
            case kMapWindowItem:
                if (g_actions)
                    call(g_actions->toggleMapWindow);
                return true;
            case kRendererCpuItem:
                if (g_actions && g_actions->setRenderer)
                    g_actions->setRenderer(false, g_actions->internalResolution ? g_actions->internalResolution() : 1);
                return true;
            default:
                if (item >= kRendererGpuItem && item < kRendererGpuItem + kRendererScales * kRendererStep)
                {
                    if (g_actions && g_actions->setRenderer)
                        g_actions->setRenderer(true, static_cast<int>((item - kRendererGpuItem) / kRendererStep) + 1);
                    return true;
                }
                return false;
            }
        }

        // Borderless: the window's place before (restored, maximized or not).
        WINDOWPLACEMENT g_savedPlacement{};

        void setChecked(HMENU menu, UINT item, bool on)
        {
            CheckMenuItem(menu, item, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
        }

        // Greyed out as the macOS items are: Settings... without a settings
        // page of the game's own, Switch Game... on the collection's menu,
        // Widescreen in a game without it. Ticked as they are: each toggle
        // by its setting, the renderer in use.
        void updateMenuItems(HMENU menu)
        {
            const bool settings = g_openSettings && (!g_openSettingsAvailable || g_openSettingsAvailable());
            EnableMenuItem(menu, kSettingsItem, MF_BYCOMMAND | (settings ? MF_ENABLED : MF_GRAYED));
            if (!g_actions)
                return;
            if (g_actions->switchGame)
            {
                const bool switchGame = !g_actions->switchGameAvailable || g_actions->switchGameAvailable();
                EnableMenuItem(menu, kSwitchGameItem, MF_BYCOMMAND | (switchGame ? MF_ENABLED : MF_GRAYED));
            }
            setChecked(menu, kFullScreenItem, fullScreenNow());
            if (g_actions->integerScaling)
                setChecked(menu, kIntegerScalingItem, g_actions->integerScaling());
            if (g_actions->toggleWidescreen)
            {
                if (g_actions->widescreen)
                    setChecked(menu, kWidescreenItem, g_actions->widescreen());
                const bool widescreen = !g_actions->widescreenAvailable || g_actions->widescreenAvailable();
                EnableMenuItem(menu, kWidescreenItem, MF_BYCOMMAND | (widescreen ? MF_ENABLED : MF_GRAYED));
            }
            if (g_actions->pauseInBackground)
                setChecked(menu, kPauseInBackgroundItem, g_actions->pauseInBackground());
            if (g_actions->toggleMapWindow && g_actions->mapWindow)
                setChecked(menu, kMapWindowItem, g_actions->mapWindow());
            if (g_rendererMenu && g_actions->gpuRenderer && g_actions->internalResolution)
            {
                const int scale = std::clamp(g_actions->internalResolution(), 1, kRendererScales);
                const UINT picked = g_actions->gpuRenderer() ? kRendererGpuItem + (scale - 1) * kRendererStep
                                                             : kRendererCpuItem;
                CheckMenuRadioItem(g_rendererMenu, kRendererCpuItem,
                                   kRendererGpuItem + (kRendererScales - 1) * kRendererStep, picked, MF_BYCOMMAND);
            }
        }

        // Alt+Space in a window without a system menu of its own (full
        // screen): the same menu at the window's top left corner, its pick
        // sent on as the system menu's would be.
        void showMenuAtCorner(HWND window)
        {
            const HMENU menu = GetSystemMenu(window, FALSE);
            if (!menu)
                return;
            RECT frame{};
            GetWindowRect(window, &frame);
            updateMenuItems(menu);
            // (the window is the display's: Alt+Enter or F11 give the window back)
            for (const UINT command : {SC_RESTORE, SC_MOVE, SC_SIZE, SC_MAXIMIZE})
                EnableMenuItem(menu, command, MF_BYCOMMAND | MF_GRAYED);
            const UINT picked = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
                                                                 frame.left, frame.top, 0, window, nullptr));
            if (picked != 0)
                SendMessageW(window, WM_SYSCOMMAND, picked, 0);
        }

        LRESULT CALLBACK menuWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            switch (message)
            {
            case WM_SYSCOMMAND:
                if (runMenuItem(static_cast<UINT>(wParam & 0xFFF0)))
                    return 0;
                // Alt+Space opens the system menu. The window library takes
                // every other keyboard menu (Alt alone would stop the game).
                if ((wParam & 0xFFF0) == SC_KEYMENU && lParam == VK_SPACE)
                {
                    if ((GetWindowLongW(window, GWL_STYLE) & WS_SYSMENU) != 0)
                        return DefWindowProcW(window, message, wParam, lParam);
                    showMenuAtCorner(window);
                    return 0;
                }
                break;
            case WM_SYSKEYDOWN:
                // Alt+Space is the system menu's: its Space is not the
                // game's (the menu itself comes from its WM_SYSCHAR). Its
                // release goes on to the window library: a Space held before
                // Alt went down ends there, never left down.
                if (wParam == VK_SPACE)
                    return 0;
                break;
            case WM_SYSCHAR:
                // (a window without WS_SYSMENU gets no SC_KEYMENU from it)
                if (wParam == VK_SPACE && (GetWindowLongW(window, GWL_STYLE) & WS_SYSMENU) == 0)
                {
                    showMenuAtCorner(window);
                    return 0;
                }
                break;
            case WM_INITMENUPOPUP:
            {
                const LRESULT result = CallWindowProcW(g_windowProcedure, window, message, wParam, lParam);
                if (reinterpret_cast<HMENU>(wParam) == GetSystemMenu(window, FALSE))
                    updateMenuItems(reinterpret_cast<HMENU>(wParam));
                return result;
            }
            default:
                break;
            }
            return CallWindowProcW(g_windowProcedure, window, message, wParam, lParam);
        }

        // The taskbar told the window is full screen, so that it goes
        // under the window while the window is active.
        void markFullscreenWindow(HWND window, bool fullscreen)
        {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            ITaskbarList2 *taskbar = nullptr;
            if (SUCCEEDED(CoCreateInstance(__uuidof(TaskbarList), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskbar))))
            {
                if (SUCCEEDED(taskbar->HrInit()))
                    taskbar->MarkFullscreenWindow(window, fullscreen ? TRUE : FALSE);
                taskbar->Release();
            }
            if (SUCCEEDED(com))
                CoUninitialize();
        }

        // Square corners while the window covers the display (Windows 11
        // rounds a window's corners; no effect before it).
        void setRoundedCorners(HWND window, bool rounded)
        {
            const DWM_WINDOW_CORNER_PREFERENCE corners = rounded ? DWMWCP_DEFAULT : DWMWCP_DONOTROUND;
            DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
        }

        // ---- the display watch ---------------------------------------------------
        // A full-screen start at a fixed refresh (Variable Refresh off) can stop for good a few refreshes in:
        // Direct3D's queue stops behind a picture the window presented, that picture's fence never comes, and the
        // window thread waits for it without limit and without taking window messages inside SDL (SDL 3.4's
        // D3D12_WaitForFences in the swapchain acquire, holding the lock every submit takes, so the GS worker
        // stops at that lock). What holds the queue is outside the process: no wait of ours moved elsewhere ends
        // it, only its place changes. Seen on a GeForce RTX 3070 Ti with one 75 Hz display as the only display
        // (not with a second, 144 Hz one as the primary), from 1 start in 30 to more than half, never in a window.
        // Windows ends it when it takes the window for one that does not answer and puts its ghost in its place,
        // which needs 5 s without a message taken and something that asks (IsHungAppWindow). The window taken
        // off the screen by the compositor for a moment (cloaked) ends it as well, at once.
        // So this thread watches the window loop's waits on the display (ps2_host::setDisplayWaitHooks). One that
        // has lasted kStallMs with the window shown over its whole display gets the window cloaked for 50 ms, at
        // most once in kCloakApartMs (a wait that long which is no stall, a display asleep or a frame that takes
        // half a second, must not blink the picture again and again); one that still goes on kHungCheckMs after it
        // began, in a window too, gets Windows' own check. Each is logged with whether the wait ended.
        // ZX_DISPLAY_WATCH=off: no watch. ZX_DISPLAY_WATCH_MS=<n>: n ms instead of kStallMs and no time between
        // two cloaks (1: the cloak about once a second with no stall, to see that the picture's rate stays).
        // ZX_DISPLAY_WATCH_LOG=<n>: every n s, how long the window loop's waits on the display were so far.
        constexpr long kStallMs = 500;
        constexpr ULONGLONG kCloakApartMs = 10000;
        constexpr ULONGLONG kHungCheckMs = 5300;
        // The waits counted by length: under each of these, and the rest.
        constexpr int kWaitLengths = 7;
        constexpr long long kWaitUnderUs[kWaitLengths] = {2000, 8000, 20000, 50000, 100000, 250000, 500000};

        std::atomic<ULONGLONG> g_displayWaitSince{0}; // GetTickCount64 when the window loop's wait began; 0: none
        std::atomic<uint32_t> g_displayWaits{0};      // the waits begun
        std::atomic<HWND> g_watchedWindow{nullptr};
        std::atomic<uint64_t> g_waitCounts[kWaitLengths + 1];
        std::atomic<long long> g_waitLongestUs{0};
        bool g_displayWatchStarted = false;
        // The window thread's: the wait's begin, and the window the watch was last told.
        LARGE_INTEGER g_waitBegan{};
        SDL_Window *g_watchedSdlWindow = nullptr;

        void displayWaitBegin()
        {
            // (a game window made again is watched from its first wait)
            if (SDL_Window *sdl = ps2_host::sdlWindow(); sdl != g_watchedSdlWindow)
            {
                g_watchedSdlWindow = sdl;
                g_watchedWindow.store(gameWindow());
            }
            QueryPerformanceCounter(&g_waitBegan);
            g_displayWaits.fetch_add(1, std::memory_order_relaxed);
            g_displayWaitSince.store(GetTickCount64(), std::memory_order_release);
        }

        void displayWaitEnd()
        {
            g_displayWaitSince.store(0, std::memory_order_release);
            static const long long perSecond = []
            {
                LARGE_INTEGER frequency{};
                QueryPerformanceFrequency(&frequency);
                return std::max<long long>(1, frequency.QuadPart);
            }();
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            const long long us = (now.QuadPart - g_waitBegan.QuadPart) * 1000000 / perSecond;
            int length = 0;
            while (length < kWaitLengths && us >= kWaitUnderUs[length])
                ++length;
            g_waitCounts[length].fetch_add(1, std::memory_order_relaxed);
            if (us > g_waitLongestUs.load(std::memory_order_relaxed))
                g_waitLongestUs.store(us, std::memory_order_relaxed);
        }

        bool displayWaitGoesOn(uint32_t wait)
        {
            return g_displayWaitSince.load(std::memory_order_acquire) != 0 &&
                   g_displayWaits.load(std::memory_order_relaxed) == wait;
        }

        // Whether the wait ended within ms.
        bool displayWaitEnds(uint32_t wait, DWORD ms)
        {
            const ULONGLONG until = GetTickCount64() + ms;
            while (displayWaitGoesOn(wait))
            {
                if (GetTickCount64() >= until)
                    return false;
                Sleep(5);
            }
            return true;
        }

        // Whether the window covers the whole display it is on (full screen or Borderless).
        bool coversItsDisplay(HWND window)
        {
            RECT place{};
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            if (!GetWindowRect(window, &place) ||
                !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
                return false;
            const RECT &display = monitor.rcMonitor;
            return place.left <= display.left && place.top <= display.top && place.right >= display.right &&
                   place.bottom >= display.bottom;
        }

        bool setCloaked(HWND window, bool cloaked)
        {
            BOOL on = cloaked ? TRUE : FALSE;
            const HRESULT result = DwmSetWindowAttribute(window, DWMWA_CLOAK, &on, sizeof(on));
            if (FAILED(result))
                std::fprintf(stderr, "[host] display watch: %s 0x%08lx\n", cloaked ? "cloak" : "uncloak",
                             static_cast<unsigned long>(result));
            return SUCCEEDED(result);
        }

        void logDisplayWaits()
        {
            uint64_t counts[kWaitLengths + 1];
            uint64_t all = 0;
            for (int i = 0; i <= kWaitLengths; ++i)
                all += counts[i] = g_waitCounts[i].load(std::memory_order_relaxed);
            std::fprintf(stderr,
                         "[host] display waits: n=%llu under 2 ms %llu, 8 ms %llu, 20 ms %llu, 50 ms %llu, 100 ms %llu, "
                         "250 ms %llu, 500 ms %llu, longer %llu; longest %.1f ms\n",
                         static_cast<unsigned long long>(all), static_cast<unsigned long long>(counts[0]),
                         static_cast<unsigned long long>(counts[1]), static_cast<unsigned long long>(counts[2]),
                         static_cast<unsigned long long>(counts[3]), static_cast<unsigned long long>(counts[4]),
                         static_cast<unsigned long long>(counts[5]), static_cast<unsigned long long>(counts[6]),
                         static_cast<unsigned long long>(counts[7]),
                         static_cast<double>(g_waitLongestUs.load(std::memory_order_relaxed)) / 1000.0);
        }

        void displayWatch(DWORD stallMs, ULONGLONG cloakApartMs, ULONGLONG logEveryMs)
        {
            uint32_t handled = 0;
            bool any = false;
            ULONGLONG last = 0;
            ULONGLONG lastCloak = 0;
            ULONGLONG nextLog = GetTickCount64() + logEveryMs;
            HWND uncloakOwed = nullptr; // a window whose uncloak failed: asked again until it takes
            for (;;)
            {
                Sleep(50);
                if (uncloakOwed && (!IsWindow(uncloakOwed) || setCloaked(uncloakOwed, false)))
                    uncloakOwed = nullptr;
                if (logEveryMs && GetTickCount64() >= nextLog)
                {
                    nextLog += logEveryMs;
                    logDisplayWaits();
                }
                const uint32_t wait = g_displayWaits.load(std::memory_order_relaxed);
                const ULONGLONG since = g_displayWaitSince.load(std::memory_order_acquire);
                if (!since || g_displayWaits.load(std::memory_order_relaxed) != wait || (any && handled == wait))
                    continue;
                const ULONGLONG now = GetTickCount64();
                // (one wait is dealt with once, and no two within a second)
                if (now - since < stallMs || now - last < 1000)
                    continue;
                const HWND window = g_watchedWindow.load();
                if (!window || !IsWindow(window) || !IsWindowVisible(window) || IsIconic(window))
                    continue;
                handled = wait;
                any = true;
                const bool covers = coversItsDisplay(window);
                const bool cloak = covers && (lastCloak == 0 || now - lastCloak >= cloakApartMs);
                std::fprintf(stderr, "[host] display watch: the window loop has waited %llu ms on the display%s\n",
                             static_cast<unsigned long long>(now - since),
                             cloak ? "" : covers ? " (no cloak: one a moment ago)" : " (no cloak: in a window)");
                bool ended = false;
                if (cloak)
                {
                    setCloaked(window, true);
                    Sleep(50);
                    if (!setCloaked(window, false))
                        uncloakOwed = window;
                    lastCloak = GetTickCount64();
                    ended = displayWaitEnds(wait, 400);
                    std::fprintf(stderr, "[host] display watch: %s %llu ms after it began, after the cloak\n",
                                 ended ? "the wait ended" : "still waiting",
                                 static_cast<unsigned long long>(GetTickCount64() - since));
                }
                if (!ended)
                {
                    // (Windows takes a window for one that does not answer 5 s after its last message taken)
                    while (displayWaitGoesOn(wait) && GetTickCount64() - since < kHungCheckMs)
                    {
                        Sleep(20);
                        if (uncloakOwed && setCloaked(uncloakOwed, false))
                            uncloakOwed = nullptr;
                    }
                    if (displayWaitGoesOn(wait))
                    {
                        const BOOL hung = IsHungAppWindow(window);
                        ended = displayWaitEnds(wait, 1500);
                        std::fprintf(stderr,
                                     "[host] display watch: %s %llu ms after it began, after Windows' check (%d)\n",
                                     ended ? "the wait ended" : "still waiting",
                                     static_cast<unsigned long long>(GetTickCount64() - since), hung ? 1 : 0);
                    }
                }
                last = GetTickCount64();
            }
        }

        // The thread lives as long as the process: it sleeps 50 ms at a time, reads the counters above and calls
        // Windows only with a window handle it has just checked (IsWindow).
        void startDisplayWatch()
        {
            if (g_displayWatchStarted)
                return;
            g_displayWatchStarted = true;
            const char *asked = std::getenv("ZX_DISPLAY_WATCH");
            if (asked && (std::strcmp(asked, "off") == 0 || std::strcmp(asked, "0") == 0))
                return;
            const char *ms = std::getenv("ZX_DISPLAY_WATCH_MS");
            const long stallMs = std::clamp(ms && ms[0] ? std::strtol(ms, nullptr, 10) : kStallMs, 1L, 60000L);
            const char *every = std::getenv("ZX_DISPLAY_WATCH_LOG");
            const long logSeconds = std::clamp(every && every[0] ? std::strtol(every, nullptr, 10) : 0L, 0L, 3600L);
            ps2_host::setDisplayWaitHooks({&displayWaitBegin, &displayWaitEnd});
            std::thread(displayWatch, static_cast<DWORD>(stallMs), ms && ms[0] ? 0ULL : kCloakApartMs,
                        static_cast<ULONGLONG>(logSeconds) * 1000ULL)
                .detach();
            std::fprintf(stderr, "[host] display watch: on, a wait of %ld ms\n", stallMs);
        }
    }

    std::filesystem::path resourceFolder(const char *argv0)
    {
        std::wstring path(MAX_PATH, L'\0');
        for (;;)
        {
            const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
            if (n == 0)
                break;
            if (n < path.size())
            {
                path.resize(n);
                return std::filesystem::path(path).parent_path();
            }
            path.resize(path.size() * 2);
        }
        std::error_code ec;
        return std::filesystem::absolute(argv0 ? argv0 : "", ec).parent_path();
    }

    void showMessage(const std::string &title, const std::string &message, bool critical)
    {
        std::cerr << "[app] " << title << ": " << message << std::endl;
        MessageBoxW(ownerWindow(), wide(message).c_str(), wide(title).c_str(),
                    MB_OK | (critical ? MB_ICONERROR : MB_ICONINFORMATION));
    }

    bool ask(const std::string &title, const std::string &message, const std::string &yes, const std::string &no)
    {
        // A message box has fixed Yes/No buttons: say what they do.
        const std::string text = message + "\n\nYes: " + yes + "\nNo: " + no;
        return MessageBoxW(ownerWindow(), wide(text).c_str(), wide(title).c_str(), MB_YESNO | MB_ICONQUESTION) == IDYES;
    }

    void installMenus(const MenuActions &actions)
    {
        const HWND window = gameWindow();
        if (window)
            startDisplayWatch();
        if (!window || g_windowProcedure)
            return;
        g_actions = std::make_unique<MenuActions>(actions);

        // At the top of the system menu: Settings..., Switch Game... (a
        // collection), the macOS View menu's items in its order, the two
        // folders, then the system's own items. Their keys (Alt+Space, then
        // T, G, U, I, W, E, P, D, F or L) are none of the system's.
        const HMENU menu = GetSystemMenu(window, FALSE);
        if (!menu)
            return;
        UINT at = 0;
        auto add = [&](UINT item, const wchar_t *title)
        { InsertMenuW(menu, at++, MF_BYPOSITION | MF_STRING, item, title); };
        auto separator = [&]()
        { InsertMenuW(menu, at++, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr); };
        add(kSettingsItem, L"Se&ttings\u2026");
        if (g_actions->switchGame)
            add(kSwitchGameItem, L"Switch &Game\u2026");
        separator();
        add(kFullScreenItem, L"F&ull Screen\tAlt+Enter");
        add(kIntegerScalingItem, L"&Integer Scaling");
        if (g_actions->toggleWidescreen)
            add(kWidescreenItem, L"&Widescreen");
        // The renderer: the CPU one, or the GPU one at 1x-4x.
        g_rendererMenu = CreatePopupMenu();
        AppendMenuW(g_rendererMenu, MF_STRING, kRendererCpuItem, L"&CPU (Accurate)");
        AppendMenuW(g_rendererMenu, MF_SEPARATOR, 0, nullptr);
        const wchar_t *const gpuTitles[kRendererScales] = {L"GPU, &Native (640x448)", L"GPU, &2x (1280x896)",
                                                           L"GPU, &3x (1920x1344)", L"GPU, &4x (2560x1792)"};
        for (int scale = 1; scale <= kRendererScales; ++scale)
            AppendMenuW(g_rendererMenu, MF_STRING, kRendererGpuItem + (scale - 1) * kRendererStep, gpuTitles[scale - 1]);
        InsertMenuW(menu, at++, MF_BYPOSITION | MF_POPUP | MF_STRING, reinterpret_cast<UINT_PTR>(g_rendererMenu),
                    L"Rend&erer");
        add(kPauseInBackgroundItem, L"&Pause in Background");
        if (g_actions->toggleMapWindow)
            add(kMapWindowItem, L"Map Win&dow");
        separator();
        add(kSettingsFolderItem, L"Show Settings &Folder");
        add(kLogsFolderItem, L"Show &Logs Folder");
        separator();

        g_windowProcedure = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&menuWindowProcedure)));
    }

    bool toggleFullscreen()
    {
        // Borderless goes back to the window; full screen is the window
        // library's.
        if (g_borderless)
            return setBorderless(false);
        return false;
    }

    bool isFullscreen(bool &known)
    {
        // Known while borderless (the window library sees a window then);
        // else the window library's.
        known = g_borderless;
        return g_borderless;
    }

    bool setBorderless(bool on)
    {
        SDL_Window *sdl = ps2_host::sdlWindow();
        const HWND window = gameWindow();
        if (!sdl || !window)
            return false;
        if (on == g_borderless)
            return true;
        if (on)
        {
            // From the window library's full screen or a maximized window:
            // the window as it is in a window first, the place kept.
            if ((SDL_GetWindowFlags(sdl) & SDL_WINDOW_FULLSCREEN) != 0)
            {
                SDL_SetWindowFullscreen(sdl, false);
                SDL_SyncWindow(sdl);
            }
            g_savedPlacement = {};
            g_savedPlacement.length = sizeof(g_savedPlacement);
            GetWindowPlacement(window, &g_savedPlacement);
            if ((SDL_GetWindowFlags(sdl) & SDL_WINDOW_MAXIMIZED) != 0)
            {
                SDL_RestoreWindow(sdl);
                SDL_SyncWindow(sdl);
            }
            SDL_SetWindowBordered(sdl, false);
            MONITORINFO monitor{};
            monitor.cbSize = sizeof(monitor);
            GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
            const RECT &display = monitor.rcMonitor;
            setRoundedCorners(window, false);
            SetWindowPos(window, HWND_TOP, display.left, display.top, display.right - display.left,
                         display.bottom - display.top, SWP_FRAMECHANGED);
            markFullscreenWindow(window, true);
        }
        else
        {
            markFullscreenWindow(window, false);
            setRoundedCorners(window, true);
            SDL_SetWindowBordered(sdl, true);
            SetWindowPlacement(window, &g_savedPlacement);
        }
        g_borderless = on;
        return true;
    }

    bool isBorderless()
    {
        return g_borderless;
    }

    void setOpenSettingsAction(std::function<void()> action, std::function<bool()> available)
    {
        g_openSettings = std::move(action);
        g_openSettingsAvailable = std::move(available);
    }

    void frameInterpolationChanged(bool on)
    {
        (void)on;
    }

    bool pickDocuments(bool folder, std::function<void(std::vector<std::string>)> picked)
    {
        (void)folder;
        (void)picked;
        return false;
    }

    bool pickDocumentsOnce(bool folder, std::function<void(std::vector<std::string>)> picked)
    {
        (void)folder;
        (void)picked;
        return false;
    }

    bool createDocument(const std::string &name, const std::string &mimeType, std::function<void(std::string)> created)
    {
        (void)name;
        (void)mimeType;
        (void)created;
        return false;
    }

    bool pickFolderOrFile(const std::string &extension, std::function<void(std::vector<std::string>)> picked)
    {
        // (IFileOpenDialog picks folders or files, never both at once: the menu asks
        // which, and the window library shows it)
        (void)extension;
        (void)picked;
        return false;
    }

    // ---- the app's own update (collection/updater.h) ---------------------------

    namespace
    {
        // A system tool (System32's curl.exe, tar.exe) run to its end with no
        // window, its output (both streams) into `output`; its exit code, -1
        // when it could not start.
        long runTool(const std::wstring &tool, const std::vector<std::wstring> &args, std::string *output)
        {
            wchar_t system[MAX_PATH];
            const UINT n = GetSystemDirectoryW(system, MAX_PATH);
            if (n == 0 || n >= MAX_PATH)
                return -1;
            const std::wstring exe = std::wstring(system) + L"\\" + tool;
            std::wstring line = L"\"" + exe + L"\"";
            for (const std::wstring &arg : args)
                line += L" \"" + arg + L"\"";
            SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
            HANDLE readEnd = nullptr, writeEnd = nullptr;
            if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0))
                return -1;
            SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdOutput = writeEnd;
            startup.hStdError = writeEnd;
            startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            PROCESS_INFORMATION process{};
            const BOOL started = CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                                nullptr, &startup, &process);
            CloseHandle(writeEnd);
            if (started)
            {
                char buffer[4096];
                DWORD got = 0;
                while (ReadFile(readEnd, buffer, sizeof(buffer), &got, nullptr) && got > 0)
                    if (output && output->size() < 65536)
                        output->append(buffer, got);
            }
            CloseHandle(readEnd);
            if (!started)
                return -1;
            WaitForSingleObject(process.hProcess, INFINITE);
            DWORD code = 0;
            GetExitCodeProcess(process.hProcess, &code);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return static_cast<long>(code);
        }

        std::string lastLine(std::string text)
        {
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
                text.pop_back();
            const size_t newline = text.rfind('\n');
            return newline == std::string::npos ? text : text.substr(newline + 1);
        }

        std::filesystem::path executablePath()
        {
            std::wstring path(MAX_PATH, L'\0');
            for (;;)
            {
                const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
                if (n == 0)
                    return {};
                if (n < path.size())
                {
                    path.resize(n);
                    return std::filesystem::path(path);
                }
                path.resize(path.size() * 2);
            }
        }

        // An executable's product version by its version resource's numbers ("1.3.1": a release's x.y.z, which
        // ps2/CMakeLists.txt writes as x,y,z,0), "" none. (The numbers, not the ProductVersion text: the text's name
        // as a string here would be the first one release_check.py finds in the executable, before the resource's.)
        std::string productVersion(const std::filesystem::path &exe)
        {
            DWORD handle = 0;
            const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &handle);
            if (size == 0)
                return {};
            std::vector<char> info(size);
            if (!GetFileVersionInfoW(exe.c_str(), 0, size, info.data()))
                return {};
            VS_FIXEDFILEINFO *fixed = nullptr;
            UINT length = 0;
            if (!VerQueryValueW(info.data(), L"\\", reinterpret_cast<void **>(&fixed), &length) || !fixed ||
                length < sizeof(VS_FIXEDFILEINFO))
                return {};
            return std::to_string(HIWORD(fixed->dwProductVersionMS)) + "." + std::to_string(LOWORD(fixed->dwProductVersionMS)) +
                   "." + std::to_string(HIWORD(fixed->dwProductVersionLS));
        }
    }

    std::vector<std::string> utf8Arguments(int argc, char *argv[])
    {
        int count = 0;
        wchar_t **words = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!words)
            return std::vector<std::string>(argv, argv + argc);
        std::vector<std::string> out;
        for (int i = 0; i < count; ++i)
        {
            const int length = static_cast<int>(wcslen(words[i]));
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, words[i], length, nullptr, 0, nullptr, nullptr);
            std::string text(static_cast<size_t>(bytes), '\0');
            WideCharToMultiByte(CP_UTF8, 0, words[i], length, text.data(), bytes, nullptr, nullptr);
            out.push_back(std::move(text));
        }
        LocalFree(words);
        return out;
    }

    zx::collection::UpdatePlatform updatePlatform(const char *argv0)
    {
        (void)argv0;
        zx::collection::UpdatePlatform update;
        const std::filesystem::path exe = executablePath();
        if (exe.empty())
            return update;
        update.install = zx::collection::UpdatePlatform::Install::Folder;
        update.packageSuffixes = {"-windows-x64.zip", "-windows.zip"};
        update.installed = exe.parent_path();
        update.updateFolder = exe.parent_path() / "update";
        update.download = [](const std::string &url, const std::filesystem::path &to, std::string *error)
        {
            // (curl.exe, Windows' own since Windows 10 1803: redirects followed, as GitHub's release downloads need)
            std::string output;
            const long code = runTool(L"curl.exe", {L"--fail", L"--silent", L"--show-error", L"--location", L"--retry", L"2",
                                                    L"--connect-timeout", L"20", L"--output", to.wstring(), wide(url)},
                                      &output);
            if (code != 0 && error)
                *error = output.empty() ? "curl.exe stopped (" + std::to_string(code) + ")" : lastLine(output);
            return code == 0;
        };
        update.unpack = [](const std::filesystem::path &zip, const std::filesystem::path &into, std::string *error)
        {
            // (tar.exe, Windows' own bsdtar, which reads zips)
            std::error_code ec;
            std::filesystem::create_directories(into, ec);
            std::string output;
            const long code = runTool(L"tar.exe", {L"-x", L"-f", zip.wstring(), L"-C", into.wstring()}, &output);
            if (code != 0 && error)
                *error = "tar.exe could not unpack " + zip.filename().string() + ": " + lastLine(output);
            return code == 0;
        };
        update.packageVersion = [name = exe.filename()](const std::filesystem::path &folder)
        { return productVersion(folder / name); };
        update.relaunch = [exe]() -> long
        {
            // (the executable now in place, in this one's environment but the script that drove this run)
            SetEnvironmentVariableW(L"ZX_MENU_SCRIPT", nullptr);
            std::wstring line = L"\"" + exe.wstring() + L"\"";
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, exe.parent_path().c_str(),
                                &startup, &process))
                return -1;
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return static_cast<long>(process.dwProcessId);
        };
        return update;
    }
}
