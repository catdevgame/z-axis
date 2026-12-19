// The window loop's side of frame interpolation (runtime/frame_interpolation.h).
#include "runtime/frame_interpolation.h"

#include "host_backend.h"
#include "machine.h"
#include "runtime/host_pacing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace zx
{
    namespace gi = gs_interpolate;

    namespace
    {
        int64_t nanoseconds(FrameInterpolation::Clock::time_point t)
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
        }

        bool paced()
        {
            static const bool unpaced = []
            {
                const char *v = std::getenv("ZX_UNPACED");
                return v && v[0] == '1';
            }();
            return !unpaced;
        }

        // Percentile p (0..1) of v (sorted in place).
        double percentile(std::vector<double> &v, double p)
        {
            if (v.empty())
                return 0.0;
            std::sort(v.begin(), v.end());
            return v[std::min(v.size() - 1u, static_cast<size_t>(p * static_cast<double>(v.size())))];
        }

        double largest(const std::vector<double> &v)
        {
            return v.empty() ? 0.0 : *std::max_element(v.begin(), v.end());
        }

        // ZX_INTERP_LOG=<file>: a line for every refresh that interpolates: the latch (ms since the first), its
        // display time (vblank ticks), the shown frame's tick, the next one's (0: none waiting), where between
        // them the picture is (0: the shown frame as it is) and why no picture between was made ("between" when
        // one was). tools/checks/interp_steps.py reads it: how evenly the game's time moves on the display.
        std::FILE *refreshLog()
        {
            static std::FILE *const file = []() -> std::FILE *
            {
                const char *path = std::getenv("ZX_INTERP_LOG");
                return path && path[0] ? std::fopen(path, "w") : nullptr;
            }();
            return file;
        }
    }

    bool FrameInterpolation::active(PS2Machine &runtime)
    {
        if (!gi::enabled() || !paced() || !runtime.gs().frameQueue())
            return false;
        // Variable refresh in effect wins (gs_interpolate::interpolates): each game frame shown when it is ready.
        const bool variableRefresh = ps2_host::variableRefresh();
        if (variableRefresh)
            return false;
        // A display faster than the game's frames: its refresh under 90 % of a vblank. The refresh is the one
        // measured at the latches once it is steady, before that its display mode's: the first latches after the
        // start can be a refresh apart (a refresh missed while presenting changes over), which alone would read as
        // a display slower than the game.
        int64_t refresh = host_pacing::g_periodNs.load(std::memory_order_relaxed);
        if (host_pacing::g_steady.load(std::memory_order_relaxed) < host_pacing::kSteadyLatches)
        {
            if (const int64_t mode = ps2_host::displayRefreshNs(); mode > 0)
            {
                if (!m_modeReported)
                {
                    m_modeReported = true;
                    std::fprintf(stderr, "[interp] the display mode's refresh: %.2f ms (until one is measured)\n",
                                 static_cast<double>(mode) * 1e-6);
                }
                refresh = mode;
            }
        }
        const gi::VblankClock clock = gi::vblankClock();
        return clock.tickNs != 0 && gi::interpolates(variableRefresh, refresh, clock.periodNs);
    }

    double FrameInterpolation::displayTick(Clock::time_point latch)
    {
        const gi::VblankClock clock = gi::vblankClock();
        const int64_t refresh = host_pacing::g_periodNs.load(std::memory_order_relaxed);
        // Phase-locked: a whole number of refreshes per vblank (within 1 %), the lock steady and the guest at the
        // PS2's rate (on a host too slow for it the vblanks come when the frames are made, in no phase).
        bool locked = false;
        if (refresh > 0 && host_pacing::enabled() && (clock.nominal() || gi::oldDisplayClock()) &&
            host_pacing::g_steady.load(std::memory_order_relaxed) >= host_pacing::kSteadyLatches)
        {
            const double ratio = static_cast<double>(clock.periodNs) / static_cast<double>(refresh);
            locked = std::fabs(ratio - std::round(ratio)) < 0.01 * ratio && std::round(ratio) >= 2.0;
        }
        const int64_t afterLatch = std::chrono::duration_cast<std::chrono::nanoseconds>(host_pacing::kAfterLatch).count();
        const int64_t delay = locked ? clock.periodNs - afterLatch : clock.periodNs + m_lag.lagNs;
        if (gi::oldDisplayClock())
            return static_cast<double>(clock.tick) +
                   static_cast<double>(nanoseconds(latch) - delay - clock.tickNs) / static_cast<double>(clock.periodNs);
        return m_displayTime.at(clock.tickAt(nanoseconds(latch) - delay));
    }

    void FrameInterpolation::between(PS2Machine &runtime, double displayTick, Clock::time_point latch,
                                     const GS::TakenFrame &taken, GSGpuPicture &picture)
    {
        GS &gs = runtime.gs();
        m_pendingMadeNs = 0;
        m_wholeMadeNs = taken.frame != 0u ? taken.madeNs : 0;
        // Every frame's lag, the first time it is seen, oldest first: taken at once (a frame made after the display
        // time passed it is never seen as the next one, and the delay has to learn from it most), as the next one,
        // or as the newest waiting (after a stall the frames come at once, each less late: the delay comes back
        // with the newest, so the queue's two waiting frames are not outrun).
        measureLag(taken);
        const GS::TakenFrame shown = gs.shownPresentationFrame();
        GS::TakenFrame next;
        auto logRefresh = [&](uint64_t nextTick, float t, const char *what)
        {
            std::FILE *log = refreshLog();
            if (!log)
                return;
            static const int64_t first = nanoseconds(latch);
            std::fprintf(log, "%.3f %.4f %llu %llu %.4f %s\n", static_cast<double>(nanoseconds(latch) - first) * 1e-6,
                         displayTick, static_cast<unsigned long long>(shown.vsync),
                         static_cast<unsigned long long>(nextTick), static_cast<double>(t), what);
        };
        uint64_t nextTick = 0;
        auto skip = [&](gi::Skip why)
        {
            ++m_skips[static_cast<size_t>(why)];
            logRefresh(nextTick, 0.0f, gi::skipName(why));
        };
        if (shown.frame == 0u)
        {
            skip(gi::Skip::NoPair);
            return;
        }
        if (!gs.peekPresentationFrame(next) || next.vsync <= shown.vsync)
        {
            // The display time past the latched frame, with nothing newer to go to.
            skip(displayTick > static_cast<double>(shown.vsync) + gi::kSnap ? gi::Skip::NotReady : gi::Skip::Exact);
            return;
        }
        nextTick = next.vsync;
        measureLag(next);
        if (GS::TakenFrame newest; next.waiting != 0u && gs.peekNewestPresentationFrame(newest))
            measureLag(newest);
        const float t = gi::alphaBetween(shown.vsync, next.vsync, displayTick);
        if (t <= gi::kSnap || t >= 1.0f - gi::kSnap)
        {
            skip(gi::Skip::Exact);
            return;
        }
        GSGpuPicture between;
        const gi::Skip why = gs.presentBetween(shown.frame, next.frame, t, between);
        if (why != gi::Skip::kCount)
        {
            ++m_skips[static_cast<size_t>(why)];
            // (the renderer gives the pair's last picture again when it has one and cannot make the next: the
            // frame as it is would be a step back from it)
            if (between.texture)
                picture = between;
            logRefresh(nextTick, between.texture ? m_lastT : 0.0f, between.texture ? "again" : gi::skipName(why));
            return;
        }
        m_lastT = t;
        picture = between;
        ++m_between;
        logRefresh(nextTick, t, "between");
        if (next.frame != m_firstSeenFrame)
        {
            m_firstSeenFrame = next.frame;
            m_pendingMadeNs = next.madeNs;
        }
    }

    void FrameInterpolation::measureLag(const GS::TakenFrame &frame)
    {
        if (frame.frame == 0u || frame.frame <= m_lastMeasuredFrame)
            return;
        // The renderer's lag: the frame made after its vblank's host time.
        m_lastMeasuredFrame = frame.frame;
        const gi::VblankClock clock = gi::vblankClock();
        const int64_t vblankNs = gi::oldDisplayClock()
                                     ? clock.tickNs - static_cast<int64_t>(clock.tick - frame.vsync) * clock.periodNs
                                     : clock.timeOf(frame.vsync);
        const int64_t lag = frame.madeNs - vblankNs;
        m_lag.made(lag, clock.periodNs);
        if (m_frameLagMs.size() < 200000u)
        {
            m_frameLagMs.push_back(static_cast<double>(lag) * 1e-6);
            m_makingMs.push_back(static_cast<double>(frame.makingNs) * 1e-6);
        }
    }

    void FrameInterpolation::presented(Clock::time_point at)
    {
        if (!gi::enabled())
            return;
        const int64_t now = nanoseconds(at);
        if (m_lastPresent != Clock::time_point{} && m_intervals.size() < 200000u)
            m_intervals.push_back(std::chrono::duration<double, std::milli>(at - m_lastPresent).count());
        m_lastPresent = at;
        if (m_pendingMadeNs && m_firstMs.size() < 200000u)
            m_firstMs.push_back(static_cast<double>(now - m_pendingMadeNs) * 1e-6);
        if (m_wholeMadeNs && m_wholeMs.size() < 200000u)
            m_wholeMs.push_back(static_cast<double>(now - m_wholeMadeNs) * 1e-6);
        m_pendingMadeNs = m_wholeMadeNs = 0;
    }

    void FrameInterpolation::report(PS2Machine &runtime, double span)
    {
        std::string line = "[interp] between=" + std::to_string(m_between);
        char buf[160];
        std::snprintf(buf, sizeof(buf), " (%.1f/s)", span > 0.0 ? static_cast<double>(m_between) / span : 0.0);
        line += buf;
        line += " shown-as-is:";
        for (size_t i = 0; i < kSkips; ++i)
            line += std::string(" ") + gi::skipName(static_cast<gi::Skip>(i)) + "=" + std::to_string(m_skips[i]);
        std::snprintf(buf, sizeof(buf), " | refresh ms p50=%.2f p99=%.2f max=%.2f n=%zu", percentile(m_intervals, 0.5),
                      percentile(m_intervals, 0.99), largest(m_intervals), m_intervals.size());
        line += buf;
        std::snprintf(buf, sizeof(buf), " | first ms p50=%.1f p95=%.1f whole ms p50=%.1f p95=%.1f", percentile(m_firstMs, 0.5),
                      percentile(m_firstMs, 0.95), percentile(m_wholeMs, 0.5), percentile(m_wholeMs, 0.95));
        line += buf;
        std::snprintf(buf, sizeof(buf), " | frame lag ms p50=%.1f p95=%.1f max=%.1f n=%zu (making p50=%.1f p95=%.1f) lag=%.1f",
                      percentile(m_frameLagMs, 0.5), percentile(m_frameLagMs, 0.95), largest(m_frameLagMs),
                      m_frameLagMs.size(), percentile(m_makingMs, 0.5), percentile(m_makingMs, 0.95),
                      static_cast<double>(m_lag.lagNs) * 1e-6);
        line += buf;
        std::fprintf(stderr, "%s\n", line.c_str());
        // The game's frames made and those the frame queue pushed out unshown (the [perf] game_fps counts the
        // frames shown).
        const uint64_t made = runtime.gs().framesMade(), dropped = runtime.gs().framesDropped();
        std::fprintf(stderr, "[interp] frames made=%llu (%.1f/s) dropped=%llu\n",
                     static_cast<unsigned long long>(made - m_reportedMade),
                     span > 0.0 ? static_cast<double>(made - m_reportedMade) / span : 0.0,
                     static_cast<unsigned long long>(dropped - m_reportedDropped));
        m_reportedMade = made;
        m_reportedDropped = dropped;
        const std::string renderer = runtime.gs().interpolationReport();
        if (!renderer.empty())
            std::fprintf(stderr, "[interp] renderer %s\n", renderer.c_str());
        m_between = 0;
        for (uint64_t &n : m_skips)
            n = 0;
        m_intervals.clear();
        m_firstMs.clear();
        m_wholeMs.clear();
        m_frameLagMs.clear();
        m_makingMs.clear();
    }
}
