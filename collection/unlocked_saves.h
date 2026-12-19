#pragma once

// The Everything Unlocked save profile: for each game a career with all of
// it open, which the Save Profiles page offers last among a game's profiles
// (collection/app.cpp refreshSaveProfiles). Its save is one the game itself
// wrote, after its own Unlock Everything (Settings > Gameplay > CHEATS) on a
// new career, so it holds what that row opens and nothing else. The saves
// are in the app, not beside it: collection/resources/saves/<game><kind>.z
// (the profile's file <profile><kind>, as a zlib stream), built in by
// ps2/CMakeLists.txt, so every platform's package has them with no step of
// its own. A native save is the bytes of the memory card's data file, which
// the game's own code reads, the same on every platform.
//
// To make one again (a game's Unlock Everything opens more): start the game
// on a new profile, choose Unlock Everything twice, have the game save,
// and deflate its <profile>.sav (python3: zlib.compress(bytes, 9)).

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace zx::collection
{
    // The profile's name, in the menus' words. A player's own profile of
    // this name (one that has a save) is theirs: nothing here writes over a
    // save.
    constexpr const char *kUnlockedProfile = "Everything Unlocked";

    // Whether the app has the game's (by its collection id: "ai").
    bool hasUnlockedSave(std::string_view game);
    // Its game save's bytes (the profile's .sav); none when the app has none.
    std::vector<uint8_t> unlockedSave(std::string_view game);
    // The game's files written as `profile`'s in its saves folder (made when
    // missing), each atomically and only where there is none yet. False and
    // why when the app has none or one is not written.
    bool writeUnlockedSave(std::string_view game, const std::filesystem::path &savesDir, const std::string &profile,
                           std::string *error = nullptr);
}
