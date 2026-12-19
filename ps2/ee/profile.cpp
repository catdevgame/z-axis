// ZX_FNPROF=<file.csv>: a profile of the game's functions, for planning
// what to port next (tools/readable/readable_coverage.py reads it).
//
// Every function start in the dispatch table (each recompiled function,
// readable replacement or hook) is wrapped with a counter: calls, and the
// host time spent in it with and without its callees, on the EE thread.
// A function that yields to the scheduler halfway ends its measurement
// there (its resumption runs unwrapped), so times of functions that wait
// (thread switches, vsync waits) are low bounds; the ranking is what
// matters. The file is written at exit and every 10 seconds of vsyncs:
//
//     address,calls,inclusive_ns,self_ns
//
// ZX_FNPROF_FROM=<vsync>: start counting at this vsync (e.g. once the
// level runs), ZX_FNPROF_FOR=<vsyncs>: stop after that many.
//
// ZX_EE_TIME=<prefix>: emulated EE time, to set two runs of one input side
// by side (the defaults against ZX_READABLE=off: READABLE.md "EE time").
// Generated code charges 32 cycles at every branch back and 8 at every call
// it dispatches; a readable body charges the 8s only. Two files, written at
// exit and every 600 vsyncs:
//
//     <prefix>.vsync.tsv   tick, ee_cycle, charged, charged_loops
//         the EE cycle at the vsync, and the cycles guest code was charged
//         since the vsync before, as charged (before ZX_EE_SCALE; the rest of
//         a vsync is the idle jump to it), those of branches back apart
//     <prefix>.fn.tsv      address, readable, calls, charged, charged_loops
//         with ZX_EE_TIME_FUNCTIONS=1 (every table slot wrapped, as
//         ZX_FNPROF's, and its entry blocks too: what a function is charged
//         after the scheduler resumed it at one is the function's): whether
//         its readable version is the one that ran, its calls, and what its
//         own code was charged (its callees' apart), from
//         ZX_EE_TIME_FROM=<vsync> for ZX_EE_TIME_FOR=<vsyncs>
//     <prefix>.on.tsv      address, name of every readable function switched
//         on in this run (written once, at the start)
//
// Per function it is exact with ZX_READABLE=off, where every call goes
// through the table; a readable function's direct callees (game::call) and
// what it runs after a fiber left are counted to whatever is open then.

#include "readable.h"

#include "game_overrides.h"
#include "machine.h"
#include "runtime/ee_scheduler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "sym/ee/profile.cpp.h"

namespace game::profile
{
    namespace
    {
        // Code region of the game's ELF (start .. the end of .text).
        constexpr uint32_t kCodeBegin = (1u << 20);
        constexpr uint32_t kCodeEnd = sym::codeEnd;

        struct Stats
        {
            uint32_t address = 0;
            PS2Machine::RecompiledFunction function = nullptr;
            uint64_t calls = 0;
            uint64_t inclusive = 0;
            uint64_t self = 0;
            uint64_t charged = 0, chargedLoops = 0; // (ZX_EE_TIME: its own code's)
        };

        struct Profiler
        {
            std::string path;
            std::vector<Stats> functions;
            std::vector<int32_t> indexOf; // per 4-byte slot of the code region, -1: not a function start
            // Children's time of the open calls (the shadow stack).
            std::vector<uint64_t> childTime;
            uint64_t from = 0, until = ~0ull;
            uint64_t lastWrite = 0;
            bool counting = false;
            bool wraps = true; // (ZX_EE_TIME without ZX_EE_TIME_FUNCTIONS: the vsync lines only, no slot wrapped)
            // ZX_EE_TIME: the files' prefix, the callees' charges of the open calls, the vsync lines, the
            // scheduler's counters at the last vsync.
            std::string eeTime;
            struct Charges
            {
                uint64_t all = 0, loops = 0;
            };
            std::vector<Charges> childCharges;
            std::string vsyncLines;
            Charges atVsync;
        };
        Profiler *g_profiler = nullptr;

        uint64_t now()
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        }

        void writeEeTime()
        {
            Profiler &p = *g_profiler;
            if (std::FILE *out = std::fopen((p.eeTime + ".vsync.tsv").c_str(), "a"))
            {
                std::fwrite(p.vsyncLines.data(), 1, p.vsyncLines.size(), out);
                std::fclose(out);
                p.vsyncLines.clear();
            }
            std::FILE *out = p.wraps ? std::fopen((p.eeTime + ".fn.tsv").c_str(), "w") : nullptr;
            if (!out)
                return;
            std::fputs("address\treadable\tcalls\tcharged\tcharged_loops\n", out);
            const readable::Game game = readable::runningGame();
            for (const Stats &s : p.functions)
            {
                if (!s.calls)
                    continue;
                const readable::Function *f = readable::find(s.address, game);
                std::fprintf(out, "0x%08x\t%d\t%llu\t%llu\t%llu\n", s.address, f && f->enabled ? 1 : 0,
                             static_cast<unsigned long long>(s.calls), static_cast<unsigned long long>(s.charged),
                             static_cast<unsigned long long>(s.chargedLoops));
            }
            std::fclose(out);
        }

        void write()
        {
            if (!g_profiler->eeTime.empty())
            {
                writeEeTime();
                return;
            }
            std::ofstream out(g_profiler->path, std::ios::trunc);
            out << "address,calls,inclusive_ns,self_ns\n";
            char line[96];
            for (const Stats &s : g_profiler->functions)
            {
                if (!s.calls)
                    continue;
                std::snprintf(line, sizeof(line), "0x%08x,%llu,%llu,%llu\n", s.address,
                              static_cast<unsigned long long>(s.calls), static_cast<unsigned long long>(s.inclusive),
                              static_cast<unsigned long long>(s.self));
                out << line;
            }
        }

        void counted(uint8_t *rdram, R5900Context *ctx, PS2Machine *runtime)
        {
            Profiler &p = *g_profiler;
            const uint32_t slot = (ctx->pc - kCodeBegin) >> 2;
            const int32_t index = (ctx->pc >= kCodeBegin && slot < p.indexOf.size()) ? p.indexOf[slot] : -1;
            if (index < 0)
                return; // not reachable: only function starts point here
            Stats &s = p.functions[static_cast<size_t>(index)];
            if (!p.counting)
            {
                s.function(rdram, ctx, runtime);
                return;
            }
            if (!p.eeTime.empty())
            {
                // What its own code is charged: the scheduler's counters over the call, less its callees'.
                const EeScheduler &scheduler = runtime->eeScheduler();
                const uint32_t entered = ctx->pc;
                p.childCharges.push_back({});
                const Profiler::Charges start{scheduler.chargedCycles(), scheduler.chargedLoopCycles()};
                s.function(rdram, ctx, runtime);
                const Profiler::Charges spent{scheduler.chargedCycles() - start.all, scheduler.chargedLoopCycles() - start.loops};
                const Profiler::Charges children = p.childCharges.back();
                p.childCharges.pop_back();
                if (entered == s.address)
                    ++s.calls; // (not a resume of a call counted already)
                s.charged += spent.all > children.all ? spent.all - children.all : 0u;
                s.chargedLoops += spent.loops > children.loops ? spent.loops - children.loops : 0u;
                if (!p.childCharges.empty())
                {
                    p.childCharges.back().all += spent.all;
                    p.childCharges.back().loops += spent.loops;
                }
                return;
            }
            p.childTime.push_back(0);
            const uint64_t start = now();
            s.function(rdram, ctx, runtime);
            const uint64_t spent = now() - start;
            const uint64_t children = p.childTime.back();
            p.childTime.pop_back();
            ++s.calls;
            s.inclusive += spent;
            s.self += spent > children ? spent - children : 0u;
            if (!p.childTime.empty())
                p.childTime.back() += spent;
        }

        // Wraps every function start in the table: once, at the first vsync,
        // after every override has installed its hooks.
        void wrapAll(PS2Machine &runtime)
        {
            Profiler &p = *g_profiler;
            // (ZX_EE_TIME: every game's code, DM2's and BMX XXX's libraries past AI's end included)
            const uint32_t codeEnd = p.eeTime.empty() ? kCodeEnd : (1u << 22);
            p.indexOf.assign((codeEnd - kCodeBegin) >> 2, -1);
            // A function's start is the lowest slot holding its pointer; the
            // later ones are its resume points.
            // (ZX_EE_TIME counts a function's resume points to it as well: the scheduler enters a call it left at
            // a branch back or a call's return there, and the rest of that call's charges are the function's)
            std::unordered_map<PS2Machine::RecompiledFunction, int32_t> seen;
            std::vector<uint32_t> resumePoints;
            for (uint32_t address = kCodeBegin; address < codeEnd; address += 4u)
            {
                if (!runtime.hasFunction(address))
                    continue;
                PS2Machine::RecompiledFunction fn = runtime.lookupFunction(address);
                const auto [found, isNew] = seen.emplace(fn, static_cast<int32_t>(p.functions.size()));
                if (!isNew)
                {
                    if (!p.eeTime.empty())
                    {
                        p.indexOf[(address - kCodeBegin) >> 2] = found->second;
                        resumePoints.push_back(address);
                    }
                    continue;
                }
                Stats s;
                s.address = address;
                s.function = fn;
                p.indexOf[(address - kCodeBegin) >> 2] = static_cast<int32_t>(p.functions.size());
                p.functions.push_back(s);
            }
            for (const Stats &s : p.functions)
                runtime.replaceFunction(s.address, &counted);
            for (const uint32_t address : resumePoints)
                runtime.replaceFunction(address, &counted);
            std::cout << "[fnprof] " << p.functions.size() << " functions counted into " << p.path << std::endl;
        }

        void onVsync(PS2Machine &runtime, uint64_t tick)
        {
            Profiler &p = *g_profiler;
            if (p.functions.empty() && p.wraps)
                wrapAll(runtime);
            if (!p.eeTime.empty())
            {
                const EeScheduler &scheduler = runtime.eeScheduler();
                const Profiler::Charges now{scheduler.chargedCycles(), scheduler.chargedLoopCycles()};
                char line[96];
                std::snprintf(line, sizeof(line), "%llu\t%llu\t%llu\t%llu\n", static_cast<unsigned long long>(tick),
                              static_cast<unsigned long long>(scheduler.eeCycle()),
                              static_cast<unsigned long long>(now.all - p.atVsync.all),
                              static_cast<unsigned long long>(now.loops - p.atVsync.loops));
                p.vsyncLines += line;
                p.atVsync = now;
                if (tick % 600u == 0u)
                    writeEeTime(); // (a run stopped by a signal keeps all but its last ten seconds)
            }
            const bool counting = tick >= p.from && tick < p.until;
            if (counting != p.counting)
            {
                p.counting = counting;
                p.childTime.clear();
                p.childCharges.clear();
                if (!counting)
                    write();
            }
            if (counting && tick - p.lastWrite >= 600u)
            {
                p.lastWrite = tick;
                write();
            }
        }

        void atExit(PS2Machine &)
        {
            if (g_profiler)
                write();
        }
    }

    void install(PS2Machine &runtime)
    {
        const char *path = std::getenv("ZX_FNPROF");
        const char *eeTime = std::getenv("ZX_EE_TIME");
        const bool times = eeTime && *eeTime;
        if (!times && (!path || !*path))
            return;
        static Profiler profiler;
        profiler.path = times ? std::string(eeTime) + ".fn.tsv" : path;
        if (times)
        {
            profiler.eeTime = eeTime;
            const char *functions = std::getenv("ZX_EE_TIME_FUNCTIONS");
            profiler.wraps = functions && functions[0] == '1';
            if (std::FILE *out = std::fopen((profiler.eeTime + ".vsync.tsv").c_str(), "w"))
            {
                std::fputs("tick\tee_cycle\tcharged\tcharged_loops\n", out);
                std::fclose(out);
            }
            if (std::FILE *out = std::fopen((profiler.eeTime + ".on.tsv").c_str(), "w"))
            {
                const readable::Game game = readable::runningGame();
                for (const readable::Function *f : readable::functions())
                    if (f->game == game && f->enabled)
                        std::fprintf(out, "0x%08x\t%s\n", f->address, f->name);
                std::fclose(out);
            }
        }
        if (const char *from = std::getenv(times ? "ZX_EE_TIME_FROM" : "ZX_FNPROF_FROM"))
            profiler.from = std::strtoull(from, nullptr, 0);
        if (const char *span = std::getenv(times ? "ZX_EE_TIME_FOR" : "ZX_FNPROF_FOR"))
            profiler.until = profiler.from + std::strtoull(span, nullptr, 0);
        g_profiler = &profiler;
        PS2Machine *rt = &runtime;
        runtime.addVSyncHook([rt](uint8_t *, uint64_t tick) { onVsync(*rt, tick); });
        ps2_game_overrides::addShutdownHook(&atExit);
    }
}
