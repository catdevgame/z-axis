#pragma once

// The app under RecompLauncher (https://github.com/elripalda/RecompLauncher),
// which installs, sets up and starts it for the player. What it is told is in
// the release's recomplauncher.json (the repository's root); what it tells
// the app is here:
//  - RECOMPLAUNCHER=1: it started the app (on Android an extra of the same
//    name in the intent, which android_app.cpp puts in the environment). It
//    installs every release itself, so the app's own update is off
//    (collection/updater.h): a self-update would replace files under it.
//  - RECOMPLAUNCHER_DATA: the one folder for everything the app writes, in
//    place of the player's support folder and over portable.txt.
//  - --setup --ai=DISC --ai-xbox=DISC ...: the setup with no window. Each
//    disc is named for the row it was picked in (LauncherPick), so a wrong
//    one is answered on that row (wrongInputLine). The step runs again after
//    every release, with or without the discs: games set up before are only
//    brought up to date.

#include "collection/game_setup.h"
#include "collection/settings.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zx::app
{
    // Whether RecompLauncher started this run.
    bool startedByRecompLauncher(const GetEnv &getEnv);
    // Its folder for what the app writes, "" when it gave none.
    std::string recompLauncherData(const GetEnv &getEnv);

    // The file the setup leaves in that folder once a game is ready to play
    // (recomplauncher.json, prepare.done).
    inline constexpr const char *kLauncherSetupMark = "setup-done.txt";

    // A disc picked in one of the launcher's rows: "--ai=PATH" is the game's
    // PS2 disc, "--ai-xbox=PATH" its Xbox disc (an extras disc's release,
    // collection/extras/setup.h).
    struct LauncherPick
    {
        std::string id;      // the row's: "ai", "ai-xbox"
        std::string game;    // the collection's id
        std::string release; // "xbox", "gamecube"; "" the PS2 disc
        std::string path;    // UTF-8
    };
    // None when the argument is not one, or names no disc of `games` (ids).
    std::optional<LauncherPick> launcherPick(std::string_view argument, const std::vector<std::string> &games);

    // "wrong-input <id> <reason>": the launcher goes back to that row and says why.
    std::string wrongInputLine(const std::string &id, const std::string &reason);

    // The launcher's progress lines, "progress <0-1> <text>", over several
    // games' setups: each game an equal part, its steps (the disc's copy, the
    // code's, the extras') shares of it by how long they take. It never goes
    // back, and a line comes only when there is something new to show.
    class LauncherProgress
    {
    public:
        explicit LauncherProgress(size_t games) : m_games(games ? games : 1u) {}
        // The next game's part starts (the one before is done).
        void nextGame(const std::string &title);
        // The line for this report of the setup's, "" when none is due.
        std::string line(const SetupProgress &progress);

    private:
        size_t m_games;
        size_t m_game = 0; // the game at work, from 1
        std::string m_title;
        std::string m_stage;      // the step now, with its own part ("Compiling")
        double m_from = 0.0;      // the stage's share of the game, 0 to 1
        double m_to = 0.0;
        double m_reached = 0.0;   // of the game, 0 to 1
        std::string m_last;
    };
}
