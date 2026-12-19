// Settings... (the app menu, Cmd+,) by the engine's own path: see
// zge_settings_open.h.
#include "zge_settings_open.h"
#include "zge_settings.h"

#include "runtime/pad.h"
#include "runtime/session.h"
#include "runtime/settings_registry.h"

#include <atomic>
#include <iostream>

namespace zge_host::settings_open
{
    namespace
    {
        constexpr const char *kNoticeOptions = "Settings are in Options";
        constexpr const char *kNoticePauseMenu = "Settings are in the pause menu";

        // One game boot's request (zx::session: gone with the boot).
        struct State
        {
            Hooks hooks{};
            PS2Machine *runtime = nullptr;
            std::atomic<bool> requested{false};   // raised by the handler (window thread), consumed at the play frame (EE)
            std::atomic<bool> openAtPause{false}; // the play frame paused for it: the next pause menu opens the page
        };
        State &state() { return zx::session::state<State>(); }

        void log(const char *what)
        {
            std::cout << "[" << state().hooks.game << "] settings: " << what << std::endl;
        }

        // Android's Back opens the pause menu where play runs (PSPadBackend::setPlayRuns).
        bool playRuns(const uint8_t *rdram)
        {
            const Hooks &hooks = state().hooks;
            return hooks.inLevel && hooks.playing && hooks.inLevel(rdram) && hooks.playing(rdram);
        }

        // The app asked (the window thread).
        void requested()
        {
            State &st = state();
            const uint8_t *rdram = st.runtime ? st.runtime->memory().getRDRAM() : nullptr;
            if (!rdram)
                return;
            if (!st.hooks.inLevel(rdram))
            {
                if (st.hooks.elsewhere && st.hooks.elsewhere())
                {
                    log("asked outside a level: the front end's own way");
                    return;
                }
                log("asked outside a level: the game's Options have the page");
                zx::settings::notify(kNoticeOptions);
                return;
            }
            if (!st.hooks.playing(rdram))
            {
                log("asked with play stopped: the pause menu has the page");
                zx::settings::notify(kNoticePauseMenu);
                return;
            }
            st.requested = true;
            log("asked in play: the next play frame pauses as Start does");
        }
    }

    void install(PS2Machine &runtime, const Hooks &hooks)
    {
        State &st = state();
        st.hooks = hooks;
        st.runtime = &runtime;
        zx::settings::setOpenHandler(&requested);
        PSPadBackend::setPlayRuns(&playRuns);
        zx::session::onEnd([] {
            zx::settings::setOpenHandler({});
            PSPadBackend::setPlayRuns(nullptr);
        });
        if (zge_host::settings::tracing())
            log("Settings... opens the page by the game's own Start and pause menu");
    }

    bool consumeAtPlayFrame(uint8_t *rdram, R5900Context *ctx, PS2Machine *runtime)
    {
        State &st = state();
        if (!st.requested.exchange(false))
            return false;
        if (!st.hooks.pausable(rdram))
        {
            // The menu is up, or play has not started: Start would do
            // nothing here either.
            log("play not pausable at this frame: dropped with the notice");
            zx::settings::notify(kNoticePauseMenu);
            return false;
        }
        log("pausing as the game's Start does; the pause menu opens the page");
        st.openAtPause = true;
        st.hooks.pause(rdram, ctx, runtime);
        return true;
    }

    void pauseMenuShown(uint8_t *rdram, R5900Context *ctx, PS2Machine *runtime, uint32_t menuRoot)
    {
        State &st = state();
        if (!st.openAtPause.exchange(false))
            return;
        if (!menuRoot)
        {
            log("the pause menu is up but its tree's root is unknown: the page stays in its SETTINGS line");
            return;
        }
        log("the pause menu is up: the Settings page in its place");
        st.hooks.openFromPause(rdram, ctx, runtime, menuRoot);
    }
}
