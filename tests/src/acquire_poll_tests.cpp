#include "MiniTest.h"
#include "runtime/acquire_poll.h"

namespace ap = zx::acquire_poll;

void register_acquire_poll_tests()
{
    MiniTest::Case("AcquirePoll", [](TestCase &tc)
    {
        tc.Run("the switch: off, a sleep in microseconds, the default for anything else", [](TestCase &t)
        {
            t.IsTrue(ap::sleepNs(nullptr) == ap::kDefaultSleepNs, "unset: the default");
            t.IsTrue(ap::sleepNs("") == ap::kDefaultSleepNs, "empty: the default");
            t.IsTrue(ap::sleepNs("0") == 0, "0: off");
            t.IsTrue(ap::sleepNs("off") == 0, "off: off");
            t.IsTrue(ap::sleepNs("200") == 200'000, "200 us");
            t.IsTrue(ap::sleepNs("50") == 50'000 && ap::sleepNs("5000") == 5'000'000, "the ends of the range");
            t.IsTrue(ap::sleepNs("49") == ap::kDefaultSleepNs && ap::sleepNs("5001") == ap::kDefaultSleepNs, "out of range: the default");
            t.IsTrue(ap::sleepNs("-1") == ap::kDefaultSleepNs, "negative: the default");
            t.IsTrue(ap::sleepNs("200us") == ap::kDefaultSleepNs && ap::sleepNs("on") == ap::kDefaultSleepNs, "not a number: the default");
            t.IsTrue(ap::kDefaultSleepNs >= 50'000 && ap::kDefaultSleepNs <= 5'000'000, "the default is in the range");
        });

        tc.Run("asked by poll only on Direct3D 12 with VSync at a fixed refresh, not while interpolating", [](TestCase &t)
        {
            const int64_t sleep = ap::kDefaultSleepNs;
            t.IsTrue(ap::wanted(true, true, false, false, sleep), "Direct3D 12, VSync, fixed refresh");
            t.IsTrue(!ap::wanted(false, true, false, false, sleep), "not on another driver");
            t.IsTrue(!ap::wanted(true, false, false, false, sleep), "not without VSync");
            t.IsTrue(!ap::wanted(true, true, true, false, sleep), "not with variable refresh");
            t.IsTrue(!ap::wanted(true, true, false, true, sleep), "not while interpolating (waitForRefresh's own asking)");
            t.IsTrue(!ap::wanted(true, true, false, false, 0), "not when switched off");
        });

        tc.Run("the asking gives up well before the display watch looks", [](TestCase &t)
        {
            // (platform_windows.cpp's watch acts on a wait of 500 ms; the waiting acquire must have begun by then)
            t.IsTrue(ap::kGiveUpNs > 0 && ap::kGiveUpNs <= 250'000'000, "at most 250 ms of asking");
        });
    });
}
