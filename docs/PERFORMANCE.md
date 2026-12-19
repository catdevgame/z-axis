# Where a frame's time goes

How a game frame is made, which part of it must be done before the picture can be shown, what it costs on the
computers it was measured on, and what that says about others. Measured on 2026-12-19 at version 1.5.0's code.

## The threads of a frame

Four threads make a picture, and each has a processor of its own when the computer has four to give:

| Thread | What it does in a frame | What it waits for |
|---|---|---|
| the game (EE) | the game's code, once a frame; writes the draw lists | the next vblank (its slack); the GS worker where it reads back what was drawn; the buffer swap, when the one before it is not done yet |
| VU1 worker | the draw lists unpacked, the vertex programs run | the game's lists |
| GS worker | primitives turned into GPU draws, submitted to the GPU; the frame's picture made at the buffer swap | the VU1 worker's output; the GPU when it is full; the backend's lock when the window thread holds it |
| window | at each refresh of the display: the newest picture taken, the swapchain's picture acquired, drawn and presented | the display |

The game and the workers overlap: while the game computes one frame, the workers draw the one before. So the parts are
not added up. A game holds 60 while each of these ends inside 16.7 ms by itself:

1. the game's code, with its waits for the workers;
2. the two workers (each alone; their sum is the upper bound);
3. the GPU's work for the frame.

The longest of the three is the critical path. Time saved anywhere else does not make the frame come sooner: it saves
power, and room on a computer with fewer processors.

## A fast computer: the game's own code

Windows, Ryzen 9 5900X and RTX 3070 Ti, Direct3D 12, nothing else running, the window hidden and refreshed at 144 Hz.
All 24 levels hold 60 at the defaults (Resolution 3x). The level of each game that costs the processor most, CPU ms:

| Game, level | game thread, median | its worst 1 % of frames | VU1 worker | GS worker |
|---|---|---|---|---|
| Aggressive Inline, free skate entry 5 | 5.6 to 5.9 | 7.2 to 8.2 | 1.3 | 1.7 to 1.8 |
| Dave Mirra BMX 2, FREERIDE value 3 | 7.9 to 8.3 | 12.3 to 13.2 | 0.4 | 1.2 |
| BMX XXX, level select row 7 | 8.6 to 9.0 | 10.1 to 10.7 | 0.7 | 0.8 to 0.9 |

The ranges are over Resolution Native to 4x: the processor's work does not depend on it. The path in all three games is
the game's own code; nothing on it waits for the workers or the GPU (0.15 ms a frame at most, in Dave Mirra BMX 2).

So a slower processor is held back by one thread. Scaled from these rows, one with about 55 % of the 5900X's speed on one
thread still holds 60 in the median frame, and one with about 80 % in all but the worst 1 %. That is an estimate from one
processor: no slower one was measured.

## The GPU against Resolution

GPU ms a game frame on the RTX 3070 Ti:

| Resolution | Native | 2x | 3x | 4x |
|---|---|---|---|---|
| upper bound, the heaviest of six levels | 0.5 | 1.3 | 2.6 | 4.4 |
| the app's own share of the GPU, the three levels above | 0.3 to 0.4 | 0.7 to 0.8 | 1.3 to 1.8 | 1.9 to 2.3 |

The upper bound is the growth of `zx-gsreplay --gpu --time` from Native to 4x over recorded play, the reading back of the
picture included, and a fixed part as large as one Native picture's pixels. The second line is Windows's counter,
scaled by the clock the card had lowered itself to, so it is rough.

What grows with the pixels is the GPU's work alone. Motion Blur, Anti-Aliasing and the Xbox textures are too small to
tell apart on this card; Frame Interpolation at 144 Hz takes about 3.5 ms of GPU where the game alone takes 1.3, and
1.6 ms of the window thread.

## Which players hold 60

The GPU times above, scaled by PassMark's G3D mark to the cards of the Steam Hardware and Software Survey of November
2026 (`tools/perf/surveyshare.py`), with 13.3 of the 16.7 ms allowed:

| Resolution | players who hold 60 | a frame on the 95th percentile's card |
|---|---|---|
| Native | 89 to 99 % | 5 to 9 ms |
| 2x | 84 to 96 % | 12 to 22 ms |
| 3x (the default) | 82 to 94 % | 23 to 44 ms |
| 4x | 78 to 86 % | 39 to 74 ms |

3x is a reasonable default for a dedicated graphics card. It is not one for the slowest twentieth of players, whose
graphics are integrated: for them 2x is about the limit and Native is safe.

How far to trust it: one card was measured, and one benchmark number stands for each of the others, so a share can be
several points off either way. Integrated graphics share the processor's memory and do worse than their mark. The lower
share of each pair counts every card the survey does not name as too slow, the higher one leaves those out. The processor
is not in these shares. Macs are not on PassMark's scale and no Mac was measured.

## A handheld: the GPU

The Thor, a dual-screen Android handheld (Adreno GPU, Vulkan), the first level of each game, game frames a second and GPU ms a frame:

| Game | Native | 2x (the Android default before 1.5.0) | 3x |
|---|---|---|---|
| Aggressive Inline | 59.4, 5.5 ms | 59.4, 14.0 ms | 24.0, 40.8 ms |
| Dave Mirra BMX 2 | 59.5, 5.2 ms | 59.3, 14.1 ms | 36.2, 27.3 ms |
| BMX XXX | 59.5, 7.4 ms | 44.2, 21.9 ms | 22.9, 42.4 ms |

Here the GPU is the path. In BMX XXX at 2x it is busy 97 % of the time: the GS worker waits 10.9 ms of a frame to hand its
work over, and the game then waits 6.1 ms at the buffer swap. Eleven minutes of it did not make the device throttle (the
GPU stayed at 680 MHz and levelled off at 73 C), but the sound ran dry hundreds of times.

What holds 60 there, as game frames a second (the median and the lowest 5 s) and the GPU's busy share. 2x3 is 2x wide by 3x
high, three lines where 2x with Full Height drew four. Since 1.5.0 it is what Resolution 2x with Full Height draws on
Android, the default there:

| Level | 2x (the default before 1.5.0) | 2x3 (the default) | 2x, Full Height off |
|---|---|---|---|
| BMX XXX, the Bronx, standing at the start | 44.2, 42.5; 97 % | 59.7, 59.3; 85 % | 59.4, 59.1; 68 % |
| BMX XXX, the Bronx, riding | 59.5, 55.5; 84 % | 59.5, 58.9; 69 % | 59.4, 59.1; 52 % |
| BMX XXX, row 7, riding | 59.5, 58.9; 72 % | 59.3, 59.1; 56 % | 59.4, 59.1; 40 % |
| Aggressive Inline, the Movie Lot, skating | 59.4, 36.7; 83 % | 59.4, 58.7; 66 % | 59.5, 59.1; 51 % |
| Aggressive Inline, entry 5, skating | 59.3, 57.9; 75 % | 59.3, 58.9; 59 % | 59.3, 58.9; 45 % |
| Dave Mirra BMX 2, the Train Yard, riding | 59.4, 57.0; 87 % | 59.6, 59.3; 75 % | not measured |
| Dave Mirra BMX 2, value 3, riding | 59.3, 59.1; 82 % | 59.3, 55.9; 66 % | 59.3, 58.3; 48 % |

Motion Blur off brings BMX XXX to 59.5 with no room left (96 %) and leaves Aggressive Inline its dips (42.4). Texture
Filtering off (44.7 in BMX XXX) and Anti-Aliasing off (dips to 40.1 in Aggressive Inline) do not help.

## A start that crawls

A level's load that takes half a minute, with the loading screen at a few pictures a second, is the game waiting for its
files: they are on a hard disk that is busy with something else (Windows's own defragmenting when the computer is idle,
a download, a backup). The game reads its files on its own thread in thousands of small pieces, and each one that has to
come from the disk waits behind the other program's. It is not shader compiling: the pipelines a game has used are made
ahead at its next start, in about a second.

Since 1.5.0 a file is read through a window of 256 KB (`HostFile` in `ps2/runtime/game_files.cpp`). A level's load behind
the same busy disk, before and after: Aggressive Inline 22 to 24 s and 4.5 s, Dave Mirra BMX 2 35 and 6 s, BMX XXX 36 and
15 s. On a quiet disk nothing changed (2.9 s). The wait before the first picture is as long as it was: 10 to 36 s behind a
busy disk, about 1 s on a quiet one.

## The next gains

| What | What it would buy | What it costs |
|---|---|---|
| Windows: 2x at the first start on integrated graphics | about half the GPU time for the players who miss 60 at 3x | small: ask the graphics device what it is; a wrong guess gives a softer picture |
| The wait before the first picture behind a busy disk | up to half a minute of a start, for players with the games on a busy hard disk | not known: what is read before it has to be traced first |
| The game's own code | the only thing that helps a slower processor; Dave Mirra BMX 2's worst frames first (13 of 16.7 ms here) | large: the readable code has to be profiled and changed function by function, each proven again |

Not worth it now: the waits at the GPU backend's lock that Frame Interpolation adds (0.1 to 1.2 ms a frame). They are on
the GS worker, which has over 10 ms to spare.

## Measuring

- `ZX_PERF_LOG=<seconds>`: a line every so many seconds with the rates, the frame times and each thread's CPU time per
  vsync.
- `ZX_FTRACE=<file>` (with `ZX_FTRACE_FROM`, `ZX_FTRACE_SECS`): every thread's marks on one clock, from the start of
  the process. The run has to last longer than the trace: the file is written when its time is up.
  - `tools/perf/framepath.py FILE`: ms per game frame and thread, what each waited for, and the chains above with
    their median, 99th percentile and longest.
  - `tools/perf/coldstart.py FILE`: a start, second by second: what each thread waited on.
- `tools/perf/surveyshare.py`: the share of the Steam survey's graphics cards that holds 60, from one card's
  measured GPU time.

Never compare two runs taken under different loads: take them in turns, on a quiet computer, and log what else ran. A
graphics card that has little to do lowers its clock, so its busy share alone says nothing: log the clock beside it.
