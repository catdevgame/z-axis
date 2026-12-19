// Keep Files (collection/keep_files.h): the player's files moved between
// the user's folder and the one beside the app: renamed on one volume,
// copied and checked across two; each refusal, with nothing changed; the
// copy a damaged disk gives refused; the player's Stop; what the app wrote
// while it quit brought along; and a process ended at every step, after
// which the next start finds one whole copy in the place the mark names.
#include "MiniTest.h"

#include "collection/keep_files.h"
#include "collection/offered.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace zx::app;
    namespace fs = std::filesystem;

    struct TempDir
    {
        fs::path path;
        TempDir()
        {
            static int made = 0;
            const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
            path = fs::temp_directory_path() / ("zx-keep-files-" + std::to_string(now) + "-" + std::to_string(++made));
            fs::create_directories(path);
        }
        ~TempDir()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };

    void write(const fs::path &file, const std::string &text)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }

    // Every file below `folder` with its contents (a save's bytes: the same bytes, the same hash).
    std::map<std::string, std::string> files(const fs::path &folder)
    {
        std::map<std::string, std::string> out;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file())
            {
                std::ifstream in(it->path(), std::ios::binary);
                std::stringstream text;
                text << in.rdbuf();
                out[it->path().lexically_relative(folder).generic_string()] = text.str();
            }
        return out;
    }

    bool holdsNothing(const fs::path &folder) { return files(folder).empty(); }

    // One copy of the app in `top`: app\ (the program's folder) and
    // roaming\Z-Axis Collection (the user's folder for it).
    FilesFolders foldersIn(const fs::path &top)
    {
        FilesFolders folders;
        folders.appFolder = top / "app";
        folders.userFolder = top / "roaming" / "Z-Axis Collection";
        folders.besideFolder = besideFolderOf(folders.appFolder, "Z-Axis Collection");
        fs::create_directories(folders.appFolder);
        fs::create_directories(folders.userFolder.parent_path());
        write(folders.appFolder / "Z-Axis Collection.exe", "the program");
        return folders;
    }

    // A set-up install's files: settings, a game set up, a save, a log.
    void setUp(const fs::path &folder)
    {
        write(folder / "settings.ini", "[display]\nfullscreen = false\n");
        write(folder / "games" / "dm2" / "disc" / "SYSTEM.CNF", "BOOT2 = cdrom0:\\SLUS_201.59;1\n");
        write(folder / "games" / "dm2" / "disc" / "ASSETS" / "LEVEL.ZAL", std::string(300000, 'z'));
        write(folder / "games" / "dm2" / "memcards" / "slot1" / "BASLUS-20159BMX2GAME" / "BMX2SAVE.DAT", std::string("save\0data\x01\x02", 11));
        write(folder / "games" / "dm2" / "settings.ini", "[game]\n");
        write(folder / "Logs" / "z-axis-collection.log", "[app] started\n");
        fs::create_directories(folder / "Mods");
    }

    // Every file below `folder` written an hour ago: settled, as a library's files are (a file written in the
    // seconds before a move is copied again at the start whatever its time says).
    void age(const fs::path &folder)
    {
        std::error_code ec;
        const fs::file_time_type then = fs::file_time_type::clock::now() - std::chrono::hours(1);
        for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file())
                fs::last_write_time(it->path(), then, ec);
    }

    FilesSystem oneVolume()
    {
        FilesSystem system;
        system.sameVolume = [](const fs::path &, const fs::path &) { return true; };
        system.freeBytes = [](const fs::path &) { return std::uintmax_t(0); }; // (a rename needs no room)
        return system;
    }

    FilesSystem twoVolumes(std::uintmax_t free = std::uintmax_t(1) << 40)
    {
        FilesSystem system;
        system.sameVolume = [](const fs::path &, const fs::path &) { return false; };
        system.freeBytes = [free](const fs::path &) { return free; };
        return system;
    }

    // Nothing of a move in sight: no journal, no copy in the making.
    bool noMoveLeft(const FilesFolders &folders)
    {
        return !fs::exists(folders.journal()) && !fs::exists(movingFolderOf(folders.besideFolder)) &&
               !fs::exists(movingFolderOf(folders.userFolder));
    }

    bool moved(const FilesFolders &folders, FilesPlace to, const FilesSystem &system, std::string *why = nullptr)
    {
        const MovePlan plan = planMove(folders, to, system);
        std::string error;
        if (!plan.ok() || !prepareMove(folders, plan, system, {}, &error))
        {
            if (why)
                *why = plan.ok() ? error : plan.why;
            return false;
        }
        const MoveOutcome outcome = finishMove(folders, system);
        if (why)
            *why = outcome.message;
        return outcome.kind == MoveOutcome::Kind::Moved;
    }

    GetEnv envOf(const std::map<std::string, std::string> &values)
    {
        return [values](const char *name) -> const char *
        {
            const auto it = values.find(name);
            return it == values.end() ? nullptr : it->second.c_str();
        };
    }
}

void register_keep_files_tests()
{
    MiniTest::Case("Keep Files", [](TestCase &tc)
    {
        tc.Run("the place in use is what portable.txt says; where the row is offered", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            t.Equals(folders.besideFolder.filename().string(), std::string("Z-Axis Collection Data"), "\"<app> Data\" beside the program");
            t.IsTrue(filesPlaceNow(folders) == FilesPlace::UserFolder, "no portable.txt: the user's folder");
            write(folders.mark(), "");
            t.IsTrue(filesPlaceNow(folders) == FilesPlace::BesideApp, "portable.txt: beside the app");
            t.Equals(movingFolderOf(folders.besideFolder).filename().string(), std::string("Z-Axis Collection Data.moving"), "the copy's name");
            const Installed own = platformInstalled(envOf({}));
            const Installed launcher = platformInstalled(envOf({{"RECOMPLAUNCHER", "1"}}));
#if defined(_WIN32)
            t.IsTrue(own[Need::KeepFilesChoice], "Windows: the Keep Files row");
#else
            t.IsTrue(!own[Need::KeepFilesChoice], "no Keep Files row but on Windows (the Mac: portable.txt by hand; Android: none)");
#endif
            t.IsTrue(!launcher[Need::KeepFilesChoice], "no Keep Files row under RecompLauncher, whose folder wins");
        });

        tc.Run("one volume: renamed at the next start, and back, the save's bytes the same", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            const auto before = files(folders.userFolder);
            const FilesSystem system = oneVolume();

            const MovePlan plan = planMove(folders, FilesPlace::BesideApp, system);
            t.IsTrue(plan.ok() && plan.rename && plan.files == before.size() && plan.bytes > 300000, "planned: a rename of every file");
            t.IsTrue(files(folders.userFolder) == before && !fs::exists(folders.journal()), "planning changes nothing");
            std::string error;
            t.IsTrue(prepareMove(folders, plan, system, {}, &error), "prepared: " + error);
            t.IsTrue(fs::exists(folders.journal()) && files(folders.userFolder) == before && filesPlaceNow(folders) == FilesPlace::UserFolder &&
                         !fs::exists(folders.besideFolder),
                     "while the app runs only the journal is written (its files are open)");
            const MoveOutcome outcome = finishMove(folders, system);
            t.IsTrue(outcome.kind == MoveOutcome::Kind::Moved && outcome.to == FilesPlace::BesideApp, "the next start moves them");
            t.IsTrue(files(folders.besideFolder) == before, "every file beside the app, the save's bytes the same");
            t.IsTrue(fs::is_directory(folders.besideFolder / "Mods"), "an empty folder too");
            t.IsTrue(!fs::exists(folders.userFolder) && holdsNothing(folders.userFolder.parent_path()), "nothing left in the user's folder");
            t.IsTrue(filesPlaceNow(folders) == FilesPlace::BesideApp && noMoveLeft(folders), "portable.txt written, the journal gone");
            t.IsTrue(finishMove(folders, system).kind == MoveOutcome::Kind::None, "a start after it has nothing to do");

            std::string why;
            t.IsTrue(moved(folders, FilesPlace::UserFolder, system, &why), "and back: " + why);
            t.IsTrue(files(folders.userFolder) == before && !fs::exists(folders.besideFolder), "every file in the user's folder again");
            t.IsTrue(filesPlaceNow(folders) == FilesPlace::UserFolder && noMoveLeft(folders), "portable.txt removed, the journal gone");
            t.IsTrue(fs::exists(folders.appFolder / "Z-Axis Collection.exe"), "the program untouched");
        });

        tc.Run("two volumes: copied and checked, what the app wrote while it quit brought along, the old folder removed last", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            age(folders.userFolder);
            const FilesSystem system = twoVolumes();
            const MovePlan plan = planMove(folders, FilesPlace::BesideApp, system);
            t.IsTrue(plan.ok() && !plan.rename, "planned: a copy");
            std::vector<MoveProgress> seen;
            std::string error;
            t.IsTrue(prepareMove(folders, plan, system, [&seen](const MoveProgress &p) { seen.push_back(p); return true; }, &error),
                     "prepared: " + error);
            const fs::path moving = movingFolderOf(folders.besideFolder);
            t.IsTrue(files(moving) == files(folders.userFolder), "the copy is whole beside the target");
            t.IsTrue(!fs::exists(folders.besideFolder) && filesPlaceNow(folders) == FilesPlace::UserFolder,
                     "the target's name and the mark are the next start's");
            t.IsTrue(!seen.empty() && seen.back().done == seen.back().total && seen.back().total == plan.bytes, "its progress, to the end");

            // The app quits: its settings written again, its log longer, a file gone, one new; and a stray file in the copy.
            write(folders.userFolder / "settings.ini", "[display]\nfullscreen = true\nwidth = 1920\n");
            write(folders.userFolder / "Logs" / "z-axis-collection.log", "[app] started\n[app] quit\n");
            fs::remove(folders.userFolder / "games" / "dm2" / "settings.ini");
            write(folders.userFolder / "games" / "dm2" / "gpu_pipelines.txt", "1\n");
            write(moving / "games" / "stray.part", "half");
            const auto atQuit = files(folders.userFolder);

            const MoveOutcome outcome = finishMove(folders, system);
            t.IsTrue(outcome.kind == MoveOutcome::Kind::Moved, "the next start finishes it: " + outcome.message);
            t.IsTrue(files(folders.besideFolder) == atQuit, "the files as they were at the quit");
            bool three = false;
            for (const std::string &line : outcome.log)
                three = three || line.find("copied and checked 3 files") != std::string::npos;
            t.IsTrue(three, "only the three files written since are copied again");
            t.IsTrue(!fs::exists(folders.userFolder) && filesPlaceNow(folders) == FilesPlace::BesideApp && noMoveLeft(folders),
                     "the old folder, the copy's name and the journal gone; portable.txt written");

            std::string why;
            t.IsTrue(moved(folders, FilesPlace::UserFolder, system, &why), "and back: " + why);
            t.IsTrue(files(folders.userFolder) == atQuit && !fs::exists(folders.besideFolder) &&
                         filesPlaceNow(folders) == FilesPlace::UserFolder && noMoveLeft(folders),
                     "every file in the user's folder again");
        });

        tc.Run("the app's own writing while it copies (its log longer, a temporary file gone) does not stop the move", [](TestCase &t)
        {
            // (found by a run across two drives: the app logs the job's start into the very log being copied)
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            const fs::path log = folders.userFolder / "Logs" / "z-axis-collection.log";
            write(folders.userFolder / "settings.ini.tmp", "half a settings file");
            FilesSystem system = twoVolumes();
            int copies = 0;
            system.before = [&](const char *step)
            {
                if (std::string(step) == "copy" && ++copies == 1)
                {
                    // (after the folder was listed, before its first file is copied)
                    std::ofstream(log, std::ios::binary | std::ios::app) << "[setup] Moving your files\n";
                    fs::remove(folders.userFolder / "settings.ini.tmp");
                }
                return true;
            };
            const MovePlan plan = planMove(folders, FilesPlace::BesideApp, system);
            std::string error;
            t.IsTrue(prepareMove(folders, plan, system, {}, &error), "prepared, the log longer than it was listed: " + error);
            std::ofstream(log, std::ios::binary | std::ios::app) << "[app] quit\n";
            const auto atQuit = files(folders.userFolder);
            const MoveOutcome outcome = finishMove(folders, twoVolumes());
            t.IsTrue(outcome.kind == MoveOutcome::Kind::Moved, "the next start finishes it: " + outcome.message);
            t.IsTrue(files(folders.besideFolder) == atQuit && !fs::exists(folders.userFolder) && noMoveLeft(folders),
                     "every file as it was at the quit, the log whole, the temporary file not brought along");
        });

        // What follows was asked by a review of the move for ways to lose a player's files.
        tc.Run("files found under the target's name at the start are the copy only when every one is the same: else nothing is removed",
               [](TestCase &t)
        {
            // (the player, a sync tool or another copy of the app put files there between the quit and the start)
            for (const int kind : {0, 1, 2})
            {
                TempDir temp;
                const FilesFolders folders = foldersIn(temp.path);
                setUp(folders.userFolder);
                age(folders.userFolder);
                const auto before = files(folders.userFolder);
                const FilesSystem system = twoVolumes();
                const MovePlan plan = planMove(folders, FilesPlace::BesideApp, system);
                std::string error;
                t.IsTrue(prepareMove(folders, plan, system, {}, &error), "prepared: " + error);
                if (kind == 0)
                    write(folders.besideFolder / "settings.ini", "another setup's");
                else
                {
                    // (the copy itself under the target's name, as a start ended before the mark leaves it; then one
                    // file of it other bytes of the same length, or one file more)
                    fs::rename(movingFolderOf(folders.besideFolder), folders.besideFolder);
                    if (kind == 1)
                        write(folders.besideFolder / "games" / "dm2" / "settings.ini", "[GAME]\n");
                    else
                        write(folders.besideFolder / "games" / "ai" / "settings.ini", "[game]\n");
                }
                const auto theirs = files(folders.besideFolder);
                const MoveOutcome outcome = finishMove(folders, system);
                const std::string what = kind == 0 ? "other files there" : kind == 1 ? "one file changed" : "one file more";
                t.IsTrue(outcome.kind == MoveOutcome::Kind::Kept && !outcome.message.empty(), what + ": not moved, and said (" + outcome.message + ")");
                t.IsTrue(files(folders.userFolder) == before, what + ": the player's files all there");
                t.IsTrue(files(folders.besideFolder) == theirs, what + ": the other folder as it was found");
                t.IsTrue(filesPlaceNow(folders) == FilesPlace::UserFolder && !fs::exists(folders.journal()), what + ": the mark as it was");
            }
            // The copy itself, whole: taken, and the old folder removed.
            {
                TempDir temp;
                const FilesFolders folders = foldersIn(temp.path);
                setUp(folders.userFolder);
                const auto before = files(folders.userFolder);
                const FilesSystem system = twoVolumes();
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
                fs::rename(movingFolderOf(folders.besideFolder), folders.besideFolder);
                t.IsTrue(finishMove(folders, system).kind == MoveOutcome::Kind::Moved && files(folders.besideFolder) == before &&
                             !fs::exists(folders.userFolder) && noMoveLeft(folders),
                         "the checked copy under the target's name: taken");
            }
            // The mark set already (by other hands, or a start ended while it removed the old folder) and the old
            // folder holding what the new one has not: the old folder stays.
            {
                TempDir temp;
                const FilesFolders folders = foldersIn(temp.path);
                setUp(folders.userFolder);
                const auto before = files(folders.userFolder);
                const FilesSystem system = twoVolumes();
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
                write(folders.besideFolder / "settings.ini", "another setup's");
                write(folders.mark(), "");
                finishMove(folders, system);
                t.IsTrue(files(folders.userFolder) == before, "the mark set and other files there: the old folder is not removed");
            }
        });

        tc.Run("a file of the copy changed between the quit and the start is copied again before the original goes", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            age(folders.userFolder);
            const auto before = files(folders.userFolder);
            const FilesSystem system = twoVolumes();
            std::string error;
            t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
            // (the same length, other bytes)
            write(movingFolderOf(folders.besideFolder) / "games" / "dm2" / "memcards" / "slot1" / "BASLUS-20159BMX2GAME" / "BMX2SAVE.DAT",
                  std::string("SAVE\0DATA\x01\x02", 11));
            t.IsTrue(finishMove(folders, system).kind == MoveOutcome::Kind::Moved && files(folders.besideFolder) == before &&
                         !fs::exists(folders.userFolder),
                     "moved, the save as the player left it");
        });

        tc.Run("portable.txt cannot be written after the rename: the folder goes back, or is used where it is; nothing is lost", [](TestCase &t)
        {
            for (const bool back : {true, false})
            {
                TempDir temp;
                const FilesFolders folders = foldersIn(temp.path);
                setUp(folders.userFolder);
                const auto before = files(folders.userFolder);
                FilesSystem system = oneVolume();
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
                // (a folder of that name: the mark cannot be written, though the app's folder can)
                fs::create_directories(folders.mark() / "in the way");
                int renames = 0;
                system.rename = [&](const fs::path &from, const fs::path &to)
                {
                    // (the rename back refused: a scanner holds a file of the folder)
                    if (++renames == 2 && !back)
                        return false;
                    std::error_code ec;
                    fs::rename(from, to, ec);
                    return !ec;
                };
                const MoveOutcome outcome = finishMove(folders, system);
                const std::string what = back ? "renamed back" : "no way back";
                if (back)
                    t.IsTrue(outcome.kind == MoveOutcome::Kind::Kept && files(folders.userFolder) == before && !fs::exists(folders.besideFolder),
                             what + ": the files where they were");
                else
                    t.IsTrue(outcome.kind == MoveOutcome::Kind::Unrecorded && outcome.to == FilesPlace::BesideApp &&
                                 files(folders.besideFolder) == before && !outcome.message.empty(),
                             what + ": the files are beside the app, and the app is told to use them there (" + outcome.message + ")");
                t.IsTrue(fs::exists(folders.journal()), what + ": the journal stays for the next start");
                // The next start, the mark writable again: carried out.
                fs::remove_all(folders.mark());
                const MoveOutcome next = finishMove(folders, oneVolume());
                t.IsTrue(next.kind == MoveOutcome::Kind::Moved && files(folders.besideFolder) == before && !fs::exists(folders.userFolder) &&
                             filesPlaceNow(folders) == FilesPlace::BesideApp && noMoveLeft(folders),
                         what + ": the next start finishes it");
            }
        });

        tc.Run("one volume and the rename refused (a file in use): copied when there is room, left alone when there is none", [](TestCase &t)
        {
            for (const bool room : {false, true})
            {
                TempDir temp;
                const FilesFolders folders = foldersIn(temp.path);
                setUp(folders.userFolder);
                const auto before = files(folders.userFolder);
                FilesSystem system = oneVolume();
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
                system.freeBytes = [room](const fs::path &) { return room ? std::uintmax_t(1) << 40 : std::uintmax_t(4096); };
                system.rename = [&](const fs::path &from, const fs::path &to)
                {
                    if (from == folders.userFolder)
                        return false;
                    std::error_code ec;
                    fs::rename(from, to, ec);
                    return !ec;
                };
                const MoveOutcome outcome = finishMove(folders, system);
                if (room)
                    t.IsTrue(outcome.kind == MoveOutcome::Kind::Moved && files(folders.besideFolder) == before && !fs::exists(folders.userFolder) &&
                                 noMoveLeft(folders),
                             "room: copied, checked and moved");
                else
                    t.IsTrue(outcome.kind == MoveOutcome::Kind::Kept && files(folders.userFolder) == before && holdsNothing(folders.besideFolder) &&
                                 filesPlaceNow(folders) == FilesPlace::UserFolder && noMoveLeft(folders) &&
                                 outcome.message.find("no room") != std::string::npos,
                             "no room: nothing copied, the files where they were (" + outcome.message + ")");
            }
        });

        tc.Run("a file written again in the seconds before the move, its length and time the same, is copied again at the start", [](TestCase &t)
        {
            // (a disk that keeps times to 2 s, a USB stick's: the journal's record of a file just written says nothing)
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            age(folders.userFolder);
            const fs::path fresh = folders.userFolder / "games" / "dm2" / "settings.ini";
            write(fresh, "[game]\nmusic = 1\n");
            const fs::file_time_type written = fs::last_write_time(fresh);
            const FilesSystem system = twoVolumes();
            std::string error;
            t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
            write(fresh, "[game]\nmusic = 0\n");
            fs::last_write_time(fresh, written);
            const auto atQuit = files(folders.userFolder);
            t.IsTrue(finishMove(folders, system).kind == MoveOutcome::Kind::Moved && files(folders.besideFolder) == atQuit,
                     "the file as it was at the quit, not as it was copied first");
        });

        tc.Run("a file marked read-only does not stop the old folder's removal; the real disk's answers", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            const fs::path locked = folders.userFolder / "games" / "dm2" / "disc" / "SYSTEM.CNF";
            fs::permissions(locked, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
            const auto before = files(folders.userFolder);
            std::string why;
            t.IsTrue(moved(folders, FilesPlace::BesideApp, twoVolumes(), &why), "moved: " + why);
            t.IsTrue(files(folders.besideFolder) == before && !fs::exists(folders.userFolder), "the old folder gone, the read-only file with it");
            // (hostFilesSystem: two folders of one temporary folder are on one volume, which has room)
            const FilesSystem host = hostFilesSystem();
            t.IsTrue(host.sameVolume(folders.appFolder, folders.userFolder.parent_path()), "the system: one volume for two folders of one");
            t.IsTrue(host.sameVolume(folders.besideFolder, folders.userFolder), "the system: folders not made yet are on their parents' volume");
            t.IsTrue(host.freeBytes(folders.besideFolder) > 0, "the system: the room on it");
        });

        tc.Run("the mark cannot be written at the start of a copied move: nothing is removed or copied twice, a later start finishes it",
               [](TestCase &t)
        {
            // `locked`: the way back, the app's whole folder read-only (where the system lets a test make it so);
            // else the way over, and portable.txt cannot be made (a folder of its name).
            for (const bool locked : {false, true})
            {
#if defined(_WIN32)
                if (locked)
                    continue; // (a folder's read-only mark stops no write there: the other case stands for it)
#endif
                TempDir temp;
                const FilesFolders folders = foldersIn(temp.path);
                const FilesPlace to = locked ? FilesPlace::UserFolder : FilesPlace::BesideApp;
                const fs::path from = folders.folderOf(locked ? FilesPlace::BesideApp : FilesPlace::UserFolder), into = folders.folderOf(to);
                setUp(from);
                if (locked)
                    write(folders.mark(), "");
                age(from);
                const auto before = files(from);
                int copies = 0;
                FilesSystem system = twoVolumes();
                system.before = [&](const char *step)
                {
                    copies += std::string(step) == "copy" ? 1 : 0;
                    return true;
                };
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, to, system), system, {}, &error), "prepared: " + error);
                const fs::perms writable = fs::status(folders.appFolder).permissions();
                if (locked)
                    fs::permissions(folders.appFolder, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
                else
                    fs::create_directories(folders.mark() / "in the way");
                const std::string what = locked ? "the app's folder read-only" : "portable.txt cannot be made";
                if (locked && std::ofstream(folders.appFolder / "probe").good())
                {
                    // (an administrator's run writes anywhere)
                    fs::remove(folders.appFolder / "probe");
                    fs::permissions(folders.appFolder, writable);
                    continue;
                }
                for (int start = 1; start <= 2; ++start)
                {
                    copies = 0;
                    const MoveOutcome outcome = finishMove(folders, system);
                    t.IsTrue(outcome.kind == MoveOutcome::Kind::Kept && !outcome.message.empty() && files(from) == before,
                             what + ", start " + std::to_string(start) + ": not moved, said, the files all there");
                    t.IsTrue(copies == 0, what + ", start " + std::to_string(start) + ": nothing copied again (" + std::to_string(copies) + ")");
                    t.IsTrue(holdsNothing(into) && filesPlaceNow(folders) != to, what + ": nothing under the other folder's name, the mark as it was");
                }
                if (locked)
                    fs::permissions(folders.appFolder, writable);
                else
                    fs::remove_all(folders.mark());
                t.IsTrue(finishMove(folders, system).kind == MoveOutcome::Kind::Moved && files(into) == before && !fs::exists(from) &&
                             filesPlaceNow(folders) == to && noMoveLeft(folders),
                         what + ": writable again, the next start finishes the move");
            }
        });

        tc.Run("a link among the files or for a folder: renamed along on one volume, never copied through, followed or removed", [](TestCase &t)
        {
            // (on Windows a junction: what a player makes to keep a folder on another drive, and no right is asked
            // for it; elsewhere a symbolic link)
            auto linked = [](const fs::path &to, const fs::path &link)
            {
                std::error_code ec;
                fs::create_directories(link.parent_path(), ec);
#if defined(_WIN32)
                const std::string command = "mklink /J \"" + link.string() + "\" \"" + to.string() + "\" >NUL 2>&1";
                return std::system(command.c_str()) == 0;
#else
                fs::create_directory_symlink(to, link, ec);
                return !ec;
#endif
            };
            // The link is there yet and leads to `file`.
            auto leads = [](const fs::path &link, const fs::path &file)
            {
                std::error_code ec;
                return fs::exists(link / file, ec);
            };
            const fs::path theirFile = fs::path("ai") / "disc" / "SYSTEM.CNF";
            TempDir temp;
            const fs::path elsewhere = temp.path / "another drive" / "library";
            write(elsewhere / "ai" / "disc" / "SYSTEM.CNF", "the player's, kept elsewhere");
            const auto theirs = files(elsewhere);
            {
                const FilesFolders folders = foldersIn(temp.path / "1");
                setUp(folders.userFolder);
                if (!linked(elsewhere, folders.userFolder / "games" / "ai"))
                {
                    t.IsTrue(false, "the test could make no link: links are not tested here");
                    return;
                }
                const auto before = files(folders.userFolder);
                const MovePlan plan = planMove(folders, FilesPlace::BesideApp, twoVolumes());
                t.IsTrue(plan.refusal == MovePlan::Refusal::Linked && plan.why.size() <= 50, "two volumes: refused (" + plan.why + ")");
                t.IsTrue(files(folders.userFolder) == before && noMoveLeft(folders) && files(elsewhere) == theirs, "nothing changed");
                // (a copy asked for all the same, the start's fallback from a rename: refused there too)
                FilesSystem system = oneVolume();
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
                system.freeBytes = [](const fs::path &) { return std::uintmax_t(1) << 40; };
                system.rename = [](const fs::path &, const fs::path &) { return false; };
                t.IsTrue(finishMove(folders, system).kind == MoveOutcome::Kind::Kept && files(folders.userFolder) == before &&
                             files(elsewhere) == theirs && leads(folders.userFolder / "games" / "ai", theirFile),
                         "the rename refused: not copied, the files, the link and what it leads to as they were");
                // One volume: the folder renamed, the link in it as it was.
                std::string why;
                t.IsTrue(moved(folders, FilesPlace::BesideApp, oneVolume(), &why), "one volume: moved: " + why);
                t.IsTrue(leads(folders.besideFolder / "games" / "ai", theirFile) && files(elsewhere) == theirs, "the link and what it leads to kept");
            }
            {
                // The target's folder a link to a folder of nothing but folders: not taken for empty and removed.
                const FilesFolders folders = foldersIn(temp.path / "2");
                setUp(folders.userFolder);
                const fs::path empty = temp.path / "another drive" / "data";
                fs::create_directories(empty / "games");
                t.IsTrue(linked(empty, folders.besideFolder), "a link for the folder beside the app");
                const MovePlan plan = planMove(folders, FilesPlace::BesideApp, oneVolume());
                t.IsTrue(plan.refusal == MovePlan::Refusal::Linked && plan.why.size() <= 50, "the target a link: refused (" + plan.why + ")");
                t.IsTrue(leads(folders.besideFolder, "games") && fs::is_directory(empty / "games"), "the link and its folder as they were");
            }
            {
                // The mark set and the old folder holding a link: the old folder is not removed on the app's account.
                const FilesFolders folders = foldersIn(temp.path / "3");
                setUp(folders.userFolder);
                FilesSystem system = twoVolumes();
                std::string error;
                t.IsTrue(prepareMove(folders, planMove(folders, FilesPlace::BesideApp, system), system, {}, &error), "prepared: " + error);
                fs::rename(movingFolderOf(folders.besideFolder), folders.besideFolder);
                write(folders.mark(), "");
                t.IsTrue(linked(elsewhere, folders.userFolder / "games" / "ai"), "a link made in the old folder since");
                finishMove(folders, system);
                t.IsTrue(leads(folders.userFolder / "games" / "ai", theirFile) && files(elsewhere) == theirs,
                         "the old folder with the link is left, and what the link leads to");
            }
        });

        tc.Run("refused, with nothing changed: the app's folder not writable, the target holding files, no room", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            const auto before = files(temp.path);
            auto refused = [&](const FilesFolders &f, FilesPlace to, const FilesSystem &system, MovePlan::Refusal refusal, const char *what)
            {
                const MovePlan plan = planMove(f, to, system);
                std::string error;
                const bool prepared = prepareMove(f, plan, system, {}, &error);
                t.IsTrue(plan.refusal == refusal && !plan.why.empty(), std::string(what) + ": refused, and says why (" + plan.why + ")");
                // (the Games page shows one line of a help: 52 letters of the menu's font, Michroma, fill it)
                t.IsTrue(plan.why.size() <= 50, std::string(what) + ": its reason fits the row's one line");
                t.IsTrue(!prepared && error == plan.why, std::string(what) + ": nothing prepared");
                t.IsTrue(files(temp.path) == before && noMoveLeft(f) && finishMove(f, system).kind == MoveOutcome::Kind::None,
                         std::string(what) + ": nothing changed");
            };

            refused(folders, FilesPlace::UserFolder, oneVolume(), MovePlan::Refusal::AlreadyThere, "the place in use");

            // The app's folder cannot be written: one that is not there, and (where permissions say so) a read-only one.
            FilesFolders gone = folders;
            gone.appFolder = temp.path / "no-such-folder";
            gone.besideFolder = besideFolderOf(gone.appFolder, "Z-Axis Collection");
            refused(gone, FilesPlace::BesideApp, oneVolume(), MovePlan::Refusal::AppFolderLocked, "no app folder to write");
#if !defined(_WIN32)
            fs::permissions(folders.appFolder, fs::perms::owner_read | fs::perms::owner_exec);
            if (!std::ofstream(folders.appFolder / "probe")) // (not for a user who may write anywhere)
                refused(folders, FilesPlace::BesideApp, oneVolume(), MovePlan::Refusal::AppFolderLocked, "a read-only app folder");
            fs::permissions(folders.appFolder, fs::perms::owner_all);
            fs::remove(folders.appFolder / "probe");
#endif

            // No user folder named.
            FilesFolders nameless = folders;
            nameless.userFolder.clear();
            refused(nameless, FilesPlace::BesideApp, oneVolume(), MovePlan::Refusal::NoUserFolder, "no user folder");

            // Two volumes and no room for the copy.
            const MovePlan tight = planMove(folders, FilesPlace::BesideApp, twoVolumes(1000));
            refused(folders, FilesPlace::BesideApp, twoVolumes(1000), MovePlan::Refusal::NoRoom, "a full disk");
            t.IsTrue(tight.why.find("1 KB free") != std::string::npos, "the room there is, said: " + tight.why);
            t.IsTrue(planMove(folders, FilesPlace::BesideApp, oneVolume()).ok(), "a rename needs no room");

            // The app unzipped inside the folder its files are kept in.
            FilesFolders nested = folders;
            nested.appFolder = folders.userFolder / "app";
            nested.besideFolder = besideFolderOf(nested.appFolder, "Z-Axis Collection");
            refused(nested, FilesPlace::BesideApp, oneVolume(), MovePlan::Refusal::Nested, "the app inside its own files");

            // The target already holds another setup (last: it adds files).
            write(folders.besideFolder / "games" / "ai" / "settings.ini", "another setup");
            const auto withOther = files(temp.path);
            const MovePlan taken = planMove(folders, FilesPlace::BesideApp, oneVolume());
            std::string error;
            t.IsTrue(taken.refusal == MovePlan::Refusal::TargetInUse && taken.why.find("holds files") != std::string::npos &&
                         taken.why.size() <= 50,
                     "the target holding another setup: refused, and says why (" + taken.why + ")");
            t.IsTrue(!prepareMove(folders, taken, oneVolume(), {}, &error) && files(temp.path) == withOther && noMoveLeft(folders),
                     "the target holding another setup: nothing changed, neither setup");
            write(folders.mark(), "");
            fs::remove_all(folders.userFolder);
            write(folders.userFolder / "settings.ini", "the user's setup");
            t.IsTrue(planMove(folders, FilesPlace::UserFolder, twoVolumes()).refusal == MovePlan::Refusal::TargetInUse,
                     "the other way too: the user's folder holding a setup");
            fs::remove_all(folders.userFolder);
            fs::create_directories(folders.userFolder / "Logs");
            t.IsTrue(planMove(folders, FilesPlace::UserFolder, twoVolumes()).ok(), "a folder of empty folders is no setup");
        });

        tc.Run("a copy the disk did not keep whole is refused: the files stay where they are", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            const auto before = files(folders.userFolder);
            FilesSystem system = twoVolumes();
            system.wrote = [](const fs::path &file)
            {
                // (one byte of the save other than it was written; the same size)
                if (file.filename() == "BMX2SAVE.DAT.part")
                {
                    std::fstream out(file, std::ios::binary | std::ios::in | std::ios::out);
                    out.seekp(2);
                    out.put('X');
                }
            };
            const MovePlan plan = planMove(folders, FilesPlace::BesideApp, system);
            std::string error;
            t.IsTrue(plan.ok() && !prepareMove(folders, plan, system, {}, &error), "not prepared");
            t.IsTrue(error.find("BMX2SAVE.DAT") != std::string::npos && error.find("SHA-256") != std::string::npos, "the file and its hash said: " + error);
            t.IsTrue(files(folders.userFolder) == before && noMoveLeft(folders) && !fs::exists(folders.besideFolder) &&
                         filesPlaceNow(folders) == FilesPlace::UserFolder,
                     "nothing changed: no copy, no journal, no mark");

            // The same at the next start's own copy (a rename that did not work): kept, and said.
            FilesSystem atStart = twoVolumes();
            const MovePlan again = planMove(folders, FilesPlace::BesideApp, atStart);
            t.IsTrue(prepareMove(folders, again, atStart, {}, &error), "prepared on a good disk");
            write(folders.userFolder / "games" / "dm2" / "memcards" / "slot1" / "BASLUS-20159BMX2GAME" / "BMX2SAVE.DAT", "a newer save, longer");
            const auto newer = files(folders.userFolder);
            atStart.wrote = system.wrote;
            const MoveOutcome outcome = finishMove(folders, atStart);
            t.IsTrue(outcome.kind == MoveOutcome::Kind::Kept && outcome.message.find("BMX2SAVE.DAT") != std::string::npos, "kept, and why: " + outcome.message);
            t.IsTrue(files(folders.userFolder) == newer && noMoveLeft(folders) && !fs::exists(folders.besideFolder) &&
                         filesPlaceNow(folders) == FilesPlace::UserFolder,
                     "the files where they were, whole");
        });

        tc.Run("the player's Stop: the unfinished copy and the journal gone", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            setUp(folders.userFolder);
            const auto before = files(folders.userFolder);
            const FilesSystem system = twoVolumes();
            const MovePlan plan = planMove(folders, FilesPlace::BesideApp, system);
            int reports = 0;
            std::string error = "unset";
            t.IsTrue(!prepareMove(folders, plan, system, [&reports](const MoveProgress &) { return ++reports < 3; }, &error) && error.empty(),
                     "stopped, with no error to show");
            t.IsTrue(files(folders.userFolder) == before && noMoveLeft(folders) && !fs::exists(folders.besideFolder), "nothing left of it");
        });

        tc.Run("a first start's switch: nothing to move, the mark alone", [](TestCase &t)
        {
            TempDir temp;
            const FilesFolders folders = foldersIn(temp.path);
            std::string why;
            t.IsTrue(moved(folders, FilesPlace::BesideApp, twoVolumes(0), &why), "no files, no room needed: " + why);
            t.IsTrue(filesPlaceNow(folders) == FilesPlace::BesideApp && noMoveLeft(folders) && holdsNothing(folders.userFolder.parent_path()),
                     "portable.txt written, nothing in the user's folder");
            // (only empty folders there, as a start that wrote nothing yet leaves)
            fs::remove(folders.mark());
            fs::create_directories(folders.userFolder / "Logs");
            t.IsTrue(moved(folders, FilesPlace::BesideApp, oneVolume(), &why) && !fs::exists(folders.userFolder), "empty folders are not left behind");
        });

        tc.Run("ended at any step: the next start finds one whole copy where the mark says", [](TestCase &t)
        {
            for (const bool rename : {true, false})
                for (const FilesPlace to : {FilesPlace::BesideApp, FilesPlace::UserFolder})
                {
                    int ends = 0, movedOn = 0, keptBack = 0;
                    for (int at = 1; at < 64; ++at)
                    {
                        TempDir temp;
                        const FilesFolders folders = foldersIn(temp.path);
                        const FilesPlace from = to == FilesPlace::BesideApp ? FilesPlace::UserFolder : FilesPlace::BesideApp;
                        setUp(folders.folderOf(from));
                        if (from == FilesPlace::BesideApp)
                            write(folders.mark(), "");
                        const auto before = files(folders.folderOf(from));
                        FilesSystem system = rename ? oneVolume() : twoVolumes();
                        int calls = 0;
                        bool ended = false;
                        system.before = [&](const char *)
                        {
                            ended = ended || ++calls == at;
                            return !ended;
                        };
                        // The process: the row's part, then (the app started again) the start's.
                        const MovePlan plan = planMove(folders, to, system);
                        std::string error;
                        const bool prepared = prepareMove(folders, plan, system, {}, &error);
                        bool ready = prepared && !ended;
                        if (ready)
                            finishMove(folders, system);
                        if (!ended)
                            break; // (every step taken: no step left to end at)
                        ++ends;
                        // The next start, on whatever that left.
                        const bool journal = fs::exists(folders.journal());
                        const FilesSystem clean = rename ? oneVolume() : twoVolumes();
                        const MoveOutcome next = finishMove(folders, clean);
                        const FilesPlace now = filesPlaceNow(folders);
                        const std::string where = std::string(rename ? "one volume" : "two volumes") +
                                                  (to == FilesPlace::BesideApp ? ", to beside the app" : ", to the user's folder") +
                                                  ", ended at step " + std::to_string(at) + ": ";
                        t.IsTrue(files(folders.folderOf(now)) == before, where + "the folder the mark names is whole");
                        t.IsTrue(holdsNothing(folders.folderOf(now == to ? from : to)) && noMoveLeft(folders), where + "one copy, no journal, no leftovers");
                        // (the copy was ready when the journal said so: from then on the next start carries it out)
                        t.IsTrue((now == to) == ready, where + (ready ? "ready: moved" : "not ready: as it was"));
                        t.IsTrue(next.kind == (ready ? MoveOutcome::Kind::Moved : journal ? MoveOutcome::Kind::Kept : MoveOutcome::Kind::None),
                                 where + "and says which");
                        t.IsTrue(finishMove(folders, clean).kind == MoveOutcome::Kind::None, where + "a start after that has nothing to do");
                        (now == to ? movedOn : keptBack) += 1;
                    }
                    const std::string which = std::string(rename ? "one volume" : "two volumes") + (to == FilesPlace::BesideApp ? ", over" : ", back");
                    t.IsTrue(ends >= (rename ? 5 : 10) && movedOn >= 3 && keptBack >= 2,
                             which + ": every step ended at (" + std::to_string(ends) + " steps, " + std::to_string(movedOn) + " moved on, " +
                                 std::to_string(keptBack) + " kept back)");
                }
        });
    });
}
