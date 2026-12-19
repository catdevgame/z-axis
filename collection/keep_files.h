#pragma once

// Keep Files (the collection's Settings > Games page, on Windows): where the
// player's files are kept (settings, saves, the set-up games, mods, logs and
// screenshots): the user's own folder (%APPDATA%\<app>), or "<app> Data"
// beside the program, which a portable.txt beside it says (portable mode:
// collection/app.cpp applyPortableMode). Choosing the other one moves the
// files there:
//  - on the same volume the folder is renamed;
//  - across volumes it is copied, every file checked (its size and its
//    SHA-256) before the old one goes.
// The app cannot move a folder it has files open in (its log, a game's
// code), so the move is in two parts with a note between them, the journal
// (moving-files.txt in the app's folder):
//  1. prepareMove, while the app runs (the Games page, its progress shown):
//     the journal written, across volumes the checked copy made beside the
//     target ("<target>.moving"); then the app starts again;
//  2. finishMove, at the next start, before anything in either folder is
//     open: across volumes the copy brought up to date (what the app wrote
//     while it quit), then the folder in its new place, portable.txt
//     written or removed, the old folder removed, the journal removed.
// Each step can be the last one a killed process took: at every point one
// of the two folders is whole and is the one the mark names, and the next
// start's finishMove takes it from there (to the new place once the journal
// says the copy was ready, else back to the old).
// Nothing is changed, and planMove says why, when the app's folder cannot be
// written, the target already holds files, or its disk has no room.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace zx::app
{
    // The file beside the program that says portable mode, and the journal.
    inline constexpr const char *kPortableMark = "portable.txt";
    inline constexpr const char *kMoveJournal = "moving-files.txt";

    enum class FilesPlace
    {
        UserFolder, // the user's support folder (%APPDATA%\<app>)
        BesideApp,  // "<app> Data" beside the program
    };

    // One copy of the app: its own folder and the two places.
    struct FilesFolders
    {
        std::filesystem::path appFolder;    // the program's
        std::filesystem::path userFolder;   // "" when the system names none
        std::filesystem::path besideFolder; // "<app> Data" in appFolder

        std::filesystem::path mark() const { return appFolder / kPortableMark; }
        std::filesystem::path journal() const { return appFolder / kMoveJournal; }
        const std::filesystem::path &folderOf(FilesPlace place) const
        {
            return place == FilesPlace::BesideApp ? besideFolder : userFolder;
        }
    };
    // "<app> Data" in the app's folder.
    std::filesystem::path besideFolderOf(const std::filesystem::path &appFolder, const std::string &appName);
    // The place in use: beside the app when the mark is there.
    FilesPlace filesPlaceNow(const FilesFolders &folders);
    // Where a move's copy is made before it takes the target's name.
    std::filesystem::path movingFolderOf(const std::filesystem::path &target);

    // What the machine answers (a test's stand-in for another volume, a full
    // disk, a process killed at a step).
    struct FilesSystem
    {
        // Whether a rename from one to the other can work (one volume).
        std::function<bool(const std::filesystem::path &a, const std::filesystem::path &b)> sameVolume;
        // The room on the volume a folder is (or will be) on, in bytes.
        std::function<std::uintmax_t(const std::filesystem::path &folder)> freeBytes;
        // Called before each step that changes something ("journal",
        // "copy", "rename", "mark", "remove", "done"); false: the process
        // ends here (nothing after it is done). Null: never.
        std::function<bool(const char *step)> before;
        // Called with each file copied, before it is read back (a test's
        // disk that kept other bytes than it was given). Null: never.
        std::function<void(const std::filesystem::path &file)> wrote;
        // A folder's rename, in place of the system's (a test's rename
        // that fails: a file in the folder held open). Null: the system's.
        std::function<bool(const std::filesystem::path &from, const std::filesystem::path &to)> rename;
    };
    FilesSystem hostFilesSystem();

    // What moving the files to `to` takes, or why it cannot be done.
    struct MovePlan
    {
        enum class Refusal
        {
            None,
            AlreadyThere,    // `to` is the place in use
            NoUserFolder,    // the system names no user folder
            AppFolderLocked, // the app's folder cannot be written
            TargetLocked,    // the target's folder cannot be made or written
            TargetInUse,     // the target already holds files (another setup)
            Nested,          // one folder is inside the other
            Unreadable,      // a file to move cannot be read
            NoRoom,          // across volumes: not enough room for the copy
            Linked,          // a folder of the move is a link, or (across volumes) a link is among the files
        } refusal = Refusal::None;
        std::string why;   // the row's line for a refusal: short, the page shows one line of it
        std::string where; // what it is about (a folder, a file and the system's reason), for the log
        FilesPlace to = FilesPlace::UserFolder;
        std::filesystem::path from, into;
        bool rename = false;     // one volume: no copy
        std::uintmax_t bytes = 0; // what is there to move
        size_t files = 0;

        bool ok() const { return refusal == Refusal::None; }
    };
    // Nothing is changed (a probe file is written in the app's folder and
    // the target's and removed again).
    MovePlan planMove(const FilesFolders &folders, FilesPlace to, const FilesSystem &system = hostFilesSystem());

    struct MoveProgress
    {
        std::uintmax_t done = 0, total = 0; // bytes
        std::string file;                   // the one being copied, "" none
    };
    // False stops the copy (the player's Stop).
    using MoveReport = std::function<bool(const MoveProgress &)>;

    // The first part, while the app runs. True: the journal says the move
    // is ready and the app should start again. False and why (or "" when
    // `report` stopped it): the journal and the unfinished copy are gone,
    // nothing else changed.
    bool prepareMove(const FilesFolders &folders, const MovePlan &plan, const FilesSystem &system, const MoveReport &report,
                     std::string *error);

    // The second part, at a start.
    struct MoveOutcome
    {
        enum class Kind
        {
            None,  // no journal: nothing to do
            Moved, // the files are in the journal's place now
            Kept,  // not moved: `message` says why ("" when a copy never got ready: its leftovers removed)
            // The files are in the journal's place (`to`) but portable.txt
            // could not be made or removed to say so, and they could not be
            // put back: the app uses `to` for this run whatever the mark
            // says, the journal stays, and the next start tries again.
            Unrecorded,
        } kind = Kind::None;
        FilesPlace to = FilesPlace::UserFolder;
        std::string message;          // for the player (Kept, Unrecorded)
        std::vector<std::string> log; // what was done, a line each
    };
    MoveOutcome finishMove(const FilesFolders &folders, const FilesSystem &system = hostFilesSystem());
}
