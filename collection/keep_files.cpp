#include "collection/keep_files.h"

#include "collection/disc_check.h"
#include "collection/game_setup.h"
#include "collection/settings.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace zx::app
{
    namespace fs = std::filesystem;

    namespace
    {
        // A step a test may end the process at.
        bool reached(const FilesSystem &system, const char *step)
        {
            return !system.before || system.before(step);
        }

        // The nearest folder up from `path` that is there (a folder not made
        // yet is on its parent's volume).
        fs::path existingAbove(fs::path path)
        {
            std::error_code ec;
            path = fs::absolute(path, ec);
            while (!path.empty() && !fs::exists(path, ec))
            {
                const fs::path parent = path.parent_path();
                if (parent == path)
                    break;
                path = parent;
            }
            return path;
        }

        bool hostSameVolume(const fs::path &a, const fs::path &b)
        {
            const fs::path first = existingAbove(a), second = existingAbove(b);
#if defined(_WIN32)
            wchar_t rootA[MAX_PATH + 1] = {}, rootB[MAX_PATH + 1] = {};
            if (!GetVolumePathNameW(first.c_str(), rootA, MAX_PATH) || !GetVolumePathNameW(second.c_str(), rootB, MAX_PATH))
                return false;
            return CompareStringOrdinal(rootA, -1, rootB, -1, TRUE) == CSTR_EQUAL;
#else
            struct stat statA = {}, statB = {};
            if (stat(first.c_str(), &statA) != 0 || stat(second.c_str(), &statB) != 0)
                return false;
            return statA.st_dev == statB.st_dev;
#endif
        }

        std::uintmax_t hostFreeBytes(const fs::path &folder)
        {
            std::error_code ec;
            const fs::space_info space = fs::space(existingAbove(folder), ec);
            return ec ? 0 : space.available;
        }

        // A link of any kind: a symbolic link, or on Windows a junction or
        // another reparse point (asked of the system: the library's
        // is_symlink does not name a junction one). What is behind a link
        // is not the app's to copy, hold for its own or remove: nothing
        // here goes through one.
        bool isLink(const fs::path &path)
        {
#if defined(_WIN32)
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
                return true;
#endif
            std::error_code ec;
            return fs::is_symlink(fs::symlink_status(path, ec));
        }

        // Whether anything but empty folders is in `folder` (none: free for a
        // setup to take its name).
        bool holdsFiles(const fs::path &folder)
        {
            std::error_code ec;
            if (isLink(folder))
                return true; // (a link: what it leads to is taken as in use, never as empty)
            if (!fs::is_directory(folder, ec))
                return fs::exists(folder, ec);
            for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                if (isLink(it->path()) || !it->is_directory(ec))
                    return true;
            return static_cast<bool>(ec); // (unreadable: taken as in use)
        }

        // A file made in `folder` and removed again.
        bool canWriteIn(const fs::path &folder)
        {
            std::error_code ec;
            if (!fs::is_directory(folder, ec))
                return false;
            const fs::path probe = folder / ".zx-write-probe";
            {
                std::ofstream out(probe, std::ios::binary | std::ios::trunc);
                if (!out)
                    return false;
                out << "probe";
                if (!out.good())
                {
                    out.close();
                    fs::remove(probe, ec);
                    return false;
                }
            }
            return fs::remove(probe, ec) && !ec;
        }

        // One thing in a tree, by its path from the tree's top.
        struct Entry
        {
            fs::path relative;
            bool folder = false;
            bool link = false;
            std::uintmax_t size = 0;
            fs::file_time_type written{};
        };

        // Everything below `top`, folders before what is in them; false
        // when part of it cannot be read (a copy of the rest is no copy).
        bool listTree(const fs::path &top, std::vector<Entry> &entries, std::string *error)
        {
            std::error_code ec;
            for (fs::recursive_directory_iterator it(top, ec), end; !ec && it != end; it.increment(ec))
            {
                Entry entry;
                entry.relative = it->path().lexically_relative(top);
                std::error_code at;
                entry.link = isLink(it->path());
                if (entry.link)
                    it.disable_recursion_pending();
                entry.folder = !entry.link && it->is_directory(at);
                if (!entry.folder && !entry.link)
                {
                    entry.size = it->file_size(at);
                    if (!at)
                        entry.written = it->last_write_time(at);
                }
                if (at)
                {
                    if (error)
                        *error = utf8Of(it->path()) + " cannot be read (" + at.message() + ").";
                    return false;
                }
                entries.push_back(std::move(entry));
            }
            if (ec)
            {
                if (error)
                    *error = utf8Of(top) + " cannot be read (" + ec.message() + ").";
                return false;
            }
            std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.relative < b.relative; });
            return true;
        }

        // A file's bytes out of the system's cache and onto its disk: a
        // write the disk refuses (full, failing) fails here, before the
        // copy is read back and long before the original goes.
        bool flushToDisk(const fs::path &file)
        {
#if defined(_WIN32)
            const HANDLE handle = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                return false;
            const bool flushed = FlushFileBuffers(handle) != 0;
            CloseHandle(handle);
            return flushed;
#else
            const int fd = ::open(file.c_str(), O_RDONLY);
            if (fd < 0)
                return false;
            const bool flushed = ::fsync(fd) == 0;
            ::close(fd);
            return flushed;
#endif
        }

        // The files a copy holds checked, each with the size and the time
        // its original had then: one whose original is as it was is not
        // copied again. (Kept in the journal, not read from the copy's own
        // times: a disk may round those.)
        struct Checked
        {
            std::uintmax_t size = 0;
            long long written = 0; // the original's time, in the file clock's own units
            bool operator==(const Checked &other) const { return size == other.size && written == other.written; }
        };
        using Manifest = std::map<std::string, Checked>; // by the path from the top, '/' between its parts

        std::string manifestName(const fs::path &relative)
        {
            const std::u8string name = relative.generic_u8string();
            return std::string(name.begin(), name.end());
        }

        Checked checkedOf(const Entry &entry)
        {
            return {entry.size, static_cast<long long>(entry.written.time_since_epoch().count())};
        }

        // `from` copied to `to` and checked: the bytes read are hashed as
        // they are written to "<to>.part", that file is read back and its
        // hash and size compared, and only then does it take `to`'s name
        // (with `from`'s time, as a renamed folder's files keep theirs).
        // `copiedSize` is how much that was: a file the app is still writing
        // (its log) may be longer by then than its folder said.
        bool copyFileChecked(const fs::path &from, const fs::path &to, const FilesSystem &system,
                             const std::function<bool(std::uintmax_t)> &wrote, bool &stopped, std::uintmax_t &copiedSize,
                             std::string *error)
        {
            auto fail = [&](const std::string &why)
            {
                if (error)
                    *error = why;
                return false;
            };
            std::error_code ec;
            fs::path part = to;
            part += ".part";
            std::vector<char> buffer(1u << 20);
            std::string read;
            std::uintmax_t size = 0;
            {
                std::ifstream in(from, std::ios::binary);
                if (!in)
                    return fail(utf8Of(from) + " cannot be read.");
                std::ofstream out(part, std::ios::binary | std::ios::trunc);
                if (!out)
                    return fail(utf8Of(part) + " cannot be written.");
                Sha256 hash;
                while (in)
                {
                    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                    const std::streamsize got = in.gcount();
                    if (got <= 0)
                        break;
                    hash.update(reinterpret_cast<const uint8_t *>(buffer.data()), static_cast<size_t>(got));
                    out.write(buffer.data(), got);
                    size += static_cast<std::uintmax_t>(got);
                    if (!out.good())
                        break;
                    if (wrote && !wrote(static_cast<std::uintmax_t>(got)))
                    {
                        stopped = true;
                        break;
                    }
                }
                const bool readAll = in.eof() && !in.bad();
                out.flush();
                const bool written = out.good();
                out.close();
                if (stopped)
                {
                    fs::remove(part, ec);
                    return false;
                }
                if (!readAll)
                {
                    fs::remove(part, ec);
                    return fail(utf8Of(from) + " could not be read to its end.");
                }
                if (!written)
                {
                    fs::remove(part, ec);
                    return fail(utf8Of(to) + " could not be written (the disk may be full).");
                }
                read = hash.finishHex();
            }
            if (!flushToDisk(part))
            {
                fs::remove(part, ec);
                return fail(utf8Of(to) + " could not be written to the disk.");
            }
            if (system.wrote)
                system.wrote(part);
            // Read back from the disk it was written to.
            std::string back;
            std::uintmax_t backSize = 0;
            bool backWhole = false;
            {
                std::ifstream in(part, std::ios::binary);
                if (!in)
                {
                    fs::remove(part, ec);
                    return fail(utf8Of(to) + " could not be read back.");
                }
                Sha256 hash;
                while (in)
                {
                    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                    const std::streamsize got = in.gcount();
                    if (got <= 0)
                        break;
                    hash.update(reinterpret_cast<const uint8_t *>(buffer.data()), static_cast<size_t>(got));
                    backSize += static_cast<std::uintmax_t>(got);
                }
                backWhole = in.eof() && !in.bad();
                back = hash.finishHex();
            }
            if (!backWhole || backSize != size || back != read)
            {
                fs::remove(part, ec);
                return fail(utf8Of(to) + " is not the file that was copied (" + std::to_string(backSize) + " bytes of " +
                            std::to_string(size) + ", SHA-256 " + back + ", not " + read + ").");
            }
            const fs::file_time_type written = fs::last_write_time(from, ec);
            if (!ec)
                fs::last_write_time(part, written, ec);
            fs::remove(to, ec);
            fs::rename(part, to, ec);
            if (ec)
            {
                fs::remove(part, ec);
                return fail(utf8Of(to) + " could not be put in place (" + ec.message() + ").");
            }
            copiedSize = size;
            return true;
        }

        // How a copy ended.
        enum class Copy
        {
            Done,
            Failed,  // `error` says why
            Stopped, // the report said stop (the player's Stop)
            Ended,   // a test ended the process there: everything as it lies
        };

        // `to` made a checked copy of `from`: every file is copied and
        // checked, but those `known` lists whose original is as it was then
        // (the first part's copy, at the next start); what `from` no longer
        // has is removed from `to`, and at the end every file is there with
        // its size. `made`: what the copy holds checked after it.
        Copy copyTreeChecked(const fs::path &from, const fs::path &to, const FilesSystem &system, const MoveReport &report,
                             const Manifest *known, Manifest *made, size_t *copied, std::string *error)
        {
            auto fail = [&](const std::string &why)
            {
                if (error)
                    *error = why;
                return Copy::Failed;
            };
            // (a file written in the last seconds before the listing is not `made`'s: on a disk that keeps times
            // to 2 s, a USB stick's FAT, one more write of the same length could leave it looking the same)
            const fs::file_time_type settled = fs::file_time_type::clock::now() - std::chrono::seconds(5);
            std::vector<Entry> entries;
            if (!listTree(from, entries, error))
                return Copy::Failed;
            MoveProgress progress;
            for (const Entry &entry : entries)
                progress.total += entry.size;
            std::error_code ec;
            fs::create_directories(to, ec);
            if (ec)
                return fail(utf8Of(to) + " cannot be made (" + ec.message() + ").");
            // The app runs while its files are copied (the Games page's job): a file it removes meanwhile (a
            // settings file's temporary one) is left out, and one it is writing (its log) is as long in the copy as it
            // was when read. Neither is `made`'s as listed for long: the next start's pass copies what changed since.
            std::set<fs::path> kept;
            std::map<fs::path, std::uintmax_t> sizes; // the files this pass copied, as long as they were
            std::set<fs::path> gone;
            for (const Entry &entry : entries)
            {
                const fs::path source = from / entry.relative, target = to / entry.relative;
                kept.insert(entry.relative);
                if (entry.folder)
                {
                    if (fs::exists(target, ec) && !fs::is_directory(target, ec))
                        fs::remove(target, ec);
                    fs::create_directories(target, ec);
                    if (ec)
                        return fail(utf8Of(target) + " cannot be made (" + ec.message() + ").");
                    continue;
                }
                if (entry.link)
                {
                    // (what a link leads to is not copied, and a link is not made anew on another drive: Windows asks
                    // a right for it that few have; planMove refuses before it comes to this)
                    return fail(utf8Of(source) + " is a link: files with a link among them are not copied to another drive.");
                }
                const std::string name = manifestName(entry.relative);
                if (made && entry.written < settled)
                    (*made)[name] = checkedOf(entry);
                std::error_code at;
                const auto listed = known ? known->find(name) : Manifest::const_iterator();
                // (the checked copy of it: the original as it was listed then, and the copy as it was left then, with
                // the length and the time the copy gave it, to the 2 s a disk may keep; a copy touched since is made again)
                bool have = known && listed != known->end() && listed->second == checkedOf(entry) && !isLink(target) &&
                            fs::is_regular_file(target, at) && fs::file_size(target, at) == entry.size && !at;
                if (have)
                {
                    const fs::file_time_type copyWritten = fs::last_write_time(target, at);
                    const auto apart = copyWritten > entry.written ? copyWritten - entry.written : entry.written - copyWritten;
                    have = !at && apart <= std::chrono::seconds(2);
                }
                if (have)
                {
                    progress.done += entry.size;
                    continue;
                }
                if (!reached(system, "copy"))
                    return Copy::Ended;
                if (fs::is_directory(target, ec))
                    fs::remove_all(target, ec);
                progress.file = utf8Of(entry.relative.filename());
                if (report && !report(progress))
                    return Copy::Stopped;
                const std::uintmax_t before = progress.done;
                bool stopped = false;
                std::uintmax_t copiedSize = 0;
                const bool ok = copyFileChecked(source, target, system, [&](std::uintmax_t bytes)
                {
                    progress.done += bytes;
                    return !report || report(progress);
                }, stopped, copiedSize, error);
                if (!ok && !stopped && !fs::exists(fs::symlink_status(source, at)))
                {
                    // (removed since it was listed)
                    if (made)
                        made->erase(name);
                    kept.erase(entry.relative);
                    gone.insert(entry.relative);
                    fs::remove(target, at);
                    if (error)
                        error->clear();
                    progress.done = before + entry.size;
                    continue;
                }
                if (!ok)
                    return stopped ? Copy::Stopped : Copy::Failed;
                sizes[entry.relative] = copiedSize;
                progress.done = before + entry.size;
                if (copied)
                    ++*copied;
            }
            // What the copy holds that the original does not (a file removed
            // since an earlier pass, a ".part" a stopped one left).
            std::vector<fs::path> extra;
            for (fs::recursive_directory_iterator it(to, ec), end; !ec && it != end; it.increment(ec))
                if (!kept.count(it->path().lexically_relative(to)))
                {
                    extra.push_back(it->path());
                    if (it->is_directory(ec) || isLink(it->path()))
                        it.disable_recursion_pending();
                }
            for (const fs::path &path : extra)
                fs::remove_all(path, ec);
            // Every file there, with its size.
            for (const Entry &entry : entries)
            {
                if (gone.count(entry.relative))
                    continue;
                const fs::path target = to / entry.relative;
                const auto copiedNow = sizes.find(entry.relative);
                const std::uintmax_t size = copiedNow != sizes.end() ? copiedNow->second : entry.size;
                std::error_code at;
                if (entry.folder ? !fs::is_directory(target, at)
                    : entry.link ? !fs::is_symlink(target, at)
                                 : !fs::is_regular_file(target, at) || fs::file_size(target, at) != size)
                    return fail(utf8Of(target) + " is missing from the copy or not whole.");
            }
            progress.file.clear();
            progress.done = progress.total;
            if (report)
                report(progress);
            return Copy::Done;
        }

        // The journal: what the player asked for and how far it got.
        struct Journal
        {
            FilesPlace to = FilesPlace::UserFolder;
            bool ready = false; // the app quit to have it carried out
            Manifest copied;    // across volumes: what the first part's copy holds
        };

        bool writeJournal(const FilesFolders &folders, const Journal &journal)
        {
            std::string text = std::string("# Your files are being moved (Settings > Games > Keep Files). The app's next start finishes it\n"
                                           "# or puts things back as they were: leave this file to it.\n") +
                               "to=" + (journal.to == FilesPlace::BesideApp ? "beside" : "user") + "\n" +
                               "state=" + (journal.ready ? "ready" : "copying") + "\n";
            for (const auto &[name, checked] : journal.copied)
                text += "copied=" + std::to_string(checked.size) + " " + std::to_string(checked.written) + " " + name + "\n";
            return writeTextFile(folders.journal(), text);
        }

        bool readJournal(const FilesFolders &folders, Journal &journal)
        {
            std::ifstream in(folders.journal(), std::ios::binary);
            if (!in)
                return false;
            bool haveTo = false;
            for (std::string line; std::getline(in, line);)
            {
                while (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line == "to=beside" || line == "to=user")
                {
                    journal.to = line == "to=beside" ? FilesPlace::BesideApp : FilesPlace::UserFolder;
                    haveTo = true;
                }
                else if (line == "state=ready")
                    journal.ready = true;
                else if (line.rfind("copied=", 0) == 0)
                {
                    Checked checked;
                    int at = 0;
                    if (std::sscanf(line.c_str(), "copied=%ju %lld %n", &checked.size, &checked.written, &at) == 2 && at > 0)
                        journal.copied[line.substr(static_cast<size_t>(at))] = checked;
                }
            }
            return haveTo;
        }

        // The mark made or removed for `place`.
        bool setMark(const FilesFolders &folders, FilesPlace place)
        {
            std::error_code ec;
            if (place == FilesPlace::BesideApp)
                return fs::is_regular_file(folders.mark(), ec) ||
                       writeTextFile(folders.mark(), "Portable mode: the app keeps its files in the folder beside it "
                                                     "(Settings > Games > Keep Files).\n");
            fs::remove(folders.mark(), ec);
            return !fs::exists(folders.mark(), ec);
        }

        // A folder of nothing but empty folders, or none: out of the way of
        // a rename to its name.
        void removeEmpty(const fs::path &folder)
        {
            std::error_code ec;
            if (fs::is_directory(folder, ec) && !holdsFiles(folder))
                fs::remove_all(folder, ec);
        }

        // Whether `path` is `folder` or below it.
        bool within(const fs::path &path, const fs::path &folder)
        {
            std::error_code ec;
            const fs::path relative = fs::weakly_canonical(path, ec).lexically_relative(fs::weakly_canonical(folder, ec));
            return !relative.empty() && *relative.begin() != "..";
        }

        // A folder renamed, or removed with all in it. Another process may
        // hold a file in it for a moment yet (the app that asked for the move
        // and is on its way out, a virus scanner): tried again for two
        // seconds before it counts as failed. A rename across volumes cannot
        // work and is not tried again.
        bool renameFolder(const FilesSystem &system, const fs::path &from, const fs::path &to)
        {
            if (system.rename)
                return system.rename(from, to);
            std::error_code ec;
            for (int tries = 0; tries < 20; ++tries)
            {
                fs::rename(from, to, ec);
                if (!ec || ec == std::errc::cross_device_link || !fs::exists(from))
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            return !ec;
        }

        bool removeFolder(const fs::path &folder)
        {
            std::error_code ec;
            for (int tries = 0; tries < 20; ++tries)
            {
                fs::remove_all(folder, ec);
                if (!fs::exists(folder, ec))
                    return true;
                // (a file marked read-only stops a removal on some systems: its owner may write it from here on)
                std::error_code at;
                for (fs::recursive_directory_iterator it(folder, at), end; !at && it != end; it.increment(at))
                {
                    std::error_code each;
                    if (isLink(it->path()))
                        it.disable_recursion_pending();
                    else
                        fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, each);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            return false;
        }

        bool hashOf(const fs::path &file, std::string &hex)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in)
                return false;
            std::vector<char> buffer(1u << 20);
            Sha256 hash;
            while (in)
            {
                in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                const std::streamsize got = in.gcount();
                if (got <= 0)
                    break;
                hash.update(reinterpret_cast<const uint8_t *>(buffer.data()), static_cast<size_t>(got));
            }
            if (!in.eof() || in.bad())
                return false;
            hex = hash.finishHex();
            return true;
        }

        // Whether everything in `from` is in `into` too, each file with the
        // same bytes (read and hashed, both), a link to the same place, a
        // folder as a folder; `exact`: and `into` holds nothing more. What
        // lets `from` be removed: nothing but this says that a folder found
        // under the target's name at a start is the copy that was checked
        // (the player, a sync tool or another copy of the app may have put
        // files there since).
        bool heldBy(const fs::path &from, const fs::path &into, bool exact, std::string *differs)
        {
            auto no = [&](const std::string &what)
            {
                if (differs)
                    *differs = what;
                return false;
            };
            std::vector<Entry> ours, theirs;
            std::string unread;
            if (!listTree(from, ours, &unread))
                return no(unread);
            std::error_code ec;
            for (const Entry &entry : ours)
            {
                const fs::path source = from / entry.relative, target = into / entry.relative;
                if (entry.folder)
                {
                    if (fs::is_symlink(target, ec) || !fs::is_directory(target, ec))
                        return no(utf8Of(target) + " is no folder");
                    continue;
                }
                // (a link is never taken for held: what it leads to is not read here, and a folder with one in it is
                // not removed on the app's own account)
                if (entry.link)
                    return no(utf8Of(source) + " is a link");
                std::string a, b;
                if (fs::is_symlink(target, ec) || !fs::is_regular_file(target, ec))
                    return no(utf8Of(target) + " is not there");
                if (!hashOf(source, a) || !hashOf(target, b) || a != b)
                    return no(utf8Of(target) + " is not the same file as " + utf8Of(source));
            }
            if (!exact)
                return true;
            if (!listTree(into, theirs, &unread))
                return no(unread);
            if (theirs.size() == ours.size())
                return true; // (each of ours is there, and as many: the same set)
            for (const Entry &entry : theirs)
                if (!std::binary_search(ours.begin(), ours.end(), entry, [](const Entry &x, const Entry &y) { return x.relative < y.relative; }))
                    return no(utf8Of(into / entry.relative) + " is not one of your files");
            return no(utf8Of(into) + " holds more than your files");
        }

        const char *placeName(FilesPlace place)
        {
            return place == FilesPlace::BesideApp ? "beside the app" : "in your user folder";
        }
    }

    fs::path besideFolderOf(const fs::path &appFolder, const std::string &appName)
    {
        return appFolder / (appName + " Data");
    }

    FilesPlace filesPlaceNow(const FilesFolders &folders)
    {
        std::error_code ec;
        return fs::is_regular_file(folders.mark(), ec) ? FilesPlace::BesideApp : FilesPlace::UserFolder;
    }

    fs::path movingFolderOf(const fs::path &target)
    {
        fs::path moving = target;
        moving += ".moving";
        return moving;
    }

    FilesSystem hostFilesSystem()
    {
        FilesSystem system;
        system.sameVolume = hostSameVolume;
        system.freeBytes = hostFreeBytes;
        return system;
    }

    MovePlan planMove(const FilesFolders &folders, FilesPlace to, const FilesSystem &system)
    {
        MovePlan plan;
        plan.to = to;
        // (each reason is one line of the page, 50 letters of the menu's font at most: the folders it is about are
        // `where`, for the log)
        auto refuse = [&plan](MovePlan::Refusal refusal, std::string why, std::string where = {})
        {
            plan.refusal = refusal;
            plan.why = std::move(why);
            plan.where = std::move(where);
            return plan;
        };
        const std::string kept = "Not moved: ";
        if (filesPlaceNow(folders) == to)
            return refuse(MovePlan::Refusal::AlreadyThere, std::string("Your files are ") + placeName(to) + " already.");
        if (folders.userFolder.empty())
            return refuse(MovePlan::Refusal::NoUserFolder, kept + "Windows names no user folder.");
        plan.from = folders.folderOf(to == FilesPlace::BesideApp ? FilesPlace::UserFolder : FilesPlace::BesideApp);
        plan.into = folders.folderOf(to);
        // (a folder is not moved into itself: the app unzipped inside its own user folder)
        if (within(plan.into, plan.from) || within(plan.from, plan.into))
            return refuse(MovePlan::Refusal::Nested, "Move the app out of its files' folder first.",
                          utf8Of(folders.appFolder) + " in " + utf8Of(folders.userFolder));
        // (the mark and the journal are written there, whichever way it goes)
        if (!canWriteIn(folders.appFolder))
            return refuse(MovePlan::Refusal::AppFolderLocked, kept + "the app's folder cannot be written.",
                          utf8Of(folders.appFolder));
        // (a folder that is a link, a junction to another drive: the player's own arrangement, left to them)
        if (isLink(plan.from) || isLink(plan.into))
            return refuse(MovePlan::Refusal::Linked, kept + "your files' folder is a link.", utf8Of(isLink(plan.from) ? plan.from : plan.into));
        if (holdsFiles(plan.into))
            return refuse(MovePlan::Refusal::TargetInUse,
                          kept + (to == FilesPlace::BesideApp ? "the folder beside the app holds files." : "your user folder holds files."),
                          utf8Of(plan.into));
        if (!canWriteIn(existingAbove(plan.into.parent_path())))
            return refuse(MovePlan::Refusal::TargetLocked,
                          kept + (to == FilesPlace::BesideApp ? "the app's folder" : "your user folder") + " cannot be written.",
                          utf8Of(plan.into.parent_path()));
        std::vector<Entry> entries;
        std::error_code ec;
        std::string unread;
        if (fs::is_directory(plan.from, ec) && !listTree(plan.from, entries, &unread))
            return refuse(MovePlan::Refusal::Unreadable, kept + "one of your files cannot be read.", unread);
        for (const Entry &entry : entries)
        {
            plan.bytes += entry.size;
            plan.files += entry.folder ? 0u : 1u;
        }
        plan.rename = system.sameVolume && system.sameVolume(plan.from, plan.into);
        // (a rename takes links along as they are; a copy would have to go through them or make them anew)
        if (!plan.rename)
            for (const Entry &entry : entries)
                if (entry.link)
                    return refuse(MovePlan::Refusal::Linked, kept + "a link is among your files.", utf8Of(plan.from / entry.relative));
        if (!plan.rename && plan.files > 0)
        {
            // (the copy and the original are both there until the copy is checked; some room over for what the
            // app writes while it quits)
            const std::uintmax_t free = system.freeBytes ? system.freeBytes(plan.into) : 0;
            const std::uintmax_t needed = plan.bytes + (16ull << 20);
            if (free < needed)
                return refuse(MovePlan::Refusal::NoRoom,
                              kept + sizeText(needed) + " needed, " + sizeText(free) + " free there.",
                              utf8Of(existingAbove(plan.into)));
        }
        return plan;
    }

    bool prepareMove(const FilesFolders &folders, const MovePlan &plan, const FilesSystem &system, const MoveReport &report,
                     std::string *error)
    {
        auto fail = [&](const std::string &why)
        {
            if (error)
                *error = why;
            return false;
        };
        if (!plan.ok())
            return fail(plan.why);
        if (!reached(system, "journal"))
            return false;
        Journal journal;
        journal.to = plan.to;
        if (!writeJournal(folders, journal))
            return fail("the app's folder cannot be written (" + utf8Of(folders.appFolder) + ").");
        std::error_code ec;
        const fs::path moving = movingFolderOf(plan.into);
        fs::remove_all(moving, ec); // (an earlier try's)
        if (!plan.rename && fs::is_directory(plan.from, ec))
        {
            std::string why;
            const Copy copy = copyTreeChecked(plan.from, moving, system, report, nullptr, &journal.copied, nullptr, &why);
            if (copy == Copy::Ended)
                return false;
            if (copy != Copy::Done)
            {
                fs::remove_all(moving, ec);
                fs::remove(folders.journal(), ec);
                return fail(copy == Copy::Stopped ? std::string() : why);
            }
        }
        if (!reached(system, "journal"))
            return false;
        journal.ready = true;
        if (!writeJournal(folders, journal))
        {
            fs::remove_all(moving, ec);
            fs::remove(folders.journal(), ec);
            return fail("the app's folder cannot be written (" + utf8Of(folders.appFolder) + ").");
        }
        return true;
    }

    MoveOutcome finishMove(const FilesFolders &folders, const FilesSystem &system)
    {
        MoveOutcome outcome;
        std::error_code ec;
        if (folders.appFolder.empty() || !fs::exists(folders.journal(), ec))
            return outcome;
        auto say = [&outcome](const std::string &line) { outcome.log.push_back(line); };
        Journal journal;
        const bool read = readJournal(folders, journal);
        outcome.to = journal.to;
        const FilesPlace other = journal.to == FilesPlace::BesideApp ? FilesPlace::UserFolder : FilesPlace::BesideApp;
        const fs::path from = folders.folderOf(other);
        const fs::path into = folders.folderOf(journal.to);
        const fs::path moving = movingFolderOf(into);
        // Not moved: the copy's leftovers and the journal go, the mark stays.
        auto keep = [&](const std::string &why)
        {
            if (!into.empty())
                fs::remove_all(moving, ec);
            fs::remove(folders.journal(), ec);
            outcome.kind = MoveOutcome::Kind::Kept;
            outcome.message = why;
            say(why.empty() ? "an unfinished copy removed; your files are where they were" : "not moved: " + why);
            return outcome;
        };
        // Not moved and nothing touched, the journal neither: the app's
        // folder cannot be written now (the mark and the journal are in it),
        // and a start that can write it carries the move out.
        auto wait = [&]()
        {
            outcome.kind = MoveOutcome::Kind::Kept;
            outcome.message = "The app's folder cannot be written (" + utf8Of(folders.appFolder) + "), so your files were not moved yet.";
            say("not moved yet: the app's folder cannot be written (" + utf8Of(folders.appFolder) + "); the next start tries again");
            return outcome;
        };
        // The files are in `place` and the mark cannot be made to say so:
        // the app uses `place` for this run, and the journal stays for the
        // next start to set the mark.
        auto unrecorded = [&](FilesPlace place)
        {
            outcome.kind = MoveOutcome::Kind::Unrecorded;
            outcome.to = place;
            outcome.message = "Your files are in " + utf8Of(folders.folderOf(place)) + ", and the app uses them there. It could not write that down (" +
                              utf8Of(folders.mark()) + "): make the app's folder writable and start the app again.";
            say("your files are in " + utf8Of(folders.folderOf(place)) + "; " + utf8Of(folders.mark()) +
                " could not be changed to say so: used there for this run, the next start tries again");
            return outcome;
        };
        if (!read || from.empty() || into.empty())
            return keep(read ? "Windows names no user folder for the app." : std::string());
        if (!journal.ready)
            return keep({}); // (the app ended while it copied: nothing was switched)
        if (isLink(from) || isLink(into))
            return keep(utf8Of(isLink(from) ? from : into) + " is a link.");

        const bool marked = filesPlaceNow(folders) == journal.to;
        const bool fromHolds = holdsFiles(from), intoHolds = holdsFiles(into);
        if (marked)
        {
            // The mark was the last thing set: what is left is the old folder's rest. (The mark set by other
            // hands and nothing in its place: the files are where they were, and the mark says so again.)
            if (!intoHolds && fromHolds)
            {
                if (!setMark(folders, other))
                    return unrecorded(other);
                return keep(utf8Of(into) + " holds no files.");
            }
            if (!reached(system, "remove"))
                return outcome;
            fs::remove_all(moving, ec);
            std::string differs;
            if (fromHolds && !heldBy(from, into, false, &differs))
                // (never removed on the mark's word alone: only what the new place holds too, byte for byte)
                say("the old folder is left as it is, it holds what the new one has not (" + differs + "): " + utf8Of(from));
            else if (fs::exists(from, ec))
                say(removeFolder(from) ? "the old folder's rest removed (" + utf8Of(from) + ")"
                                       : "the old folder could not be removed whole: remove " + utf8Of(from) + " yourself");
        }
        else if (!fromHolds)
        {
            // Nothing to move (a first start's switch, or the rename done and the mark not yet set).
            if (!reached(system, "mark"))
                return outcome;
            if (!setMark(folders, journal.to))
                return intoHolds ? unrecorded(journal.to) : keep("The app's folder cannot be written (" + utf8Of(folders.appFolder) + ").");
            removeEmpty(from);
            fs::remove_all(moving, ec);
            say(std::string("your files are kept ") + placeName(journal.to) + " from now on (" + utf8Of(into) + ")");
        }
        else
        {
            // (the mark and the journal are the last things written: with no way to write them nothing is begun)
            if (!canWriteIn(folders.appFolder))
                return wait();
            bool renamed = false;
            if (intoHolds)
            {
                // The checked copy may have the target's name already (the process ended before the mark was
                // set). Whether it is that copy is read from the files, both folders' whole: files anyone put
                // under that name since are no reason to remove the player's.
                std::string differs;
                if (!heldBy(from, into, true, &differs))
                {
                    fs::remove_all(moving, ec);
                    fs::remove(folders.journal(), ec);
                    outcome.kind = MoveOutcome::Kind::Kept;
                    outcome.message = utf8Of(into) + " holds other files than yours (" + differs + "). Nothing was removed there or here.";
                    say("not moved: " + utf8Of(into) + " holds other files than the copy (" + differs + "); nothing removed");
                    return outcome;
                }
                say("the copy was in place already, every file the same (" + utf8Of(into) + ")");
            }
            else
            {
                removeEmpty(into);
                fs::create_directories(into.parent_path(), ec);
                if (system.sameVolume && system.sameVolume(from, into))
                {
                    if (!reached(system, "rename"))
                        return outcome;
                    fs::remove_all(moving, ec);
                    renamed = renameFolder(system, from, into);
                    say(renamed ? "renamed " + utf8Of(from) + " to " + utf8Of(into) : "could not rename " + utf8Of(from) + ": copying");
                    if (!renamed)
                    {
                        // (a copy on the same disk after all: the room it takes, as planMove asks across volumes)
                        std::vector<Entry> entries;
                        std::string unread;
                        if (!listTree(from, entries, &unread))
                            return keep(unread);
                        std::uintmax_t bytes = 16ull << 20;
                        for (const Entry &entry : entries)
                            bytes += entry.size;
                        const std::uintmax_t free = system.freeBytes ? system.freeBytes(into) : 0;
                        if (free < bytes)
                            return keep(utf8Of(from) + " could not be renamed (a file in it is in use), and there is no room to copy it (" +
                                        sizeText(bytes) + " needed, " + sizeText(free) + " free).");
                    }
                }
                if (!renamed)
                {
                    std::string why;
                    size_t copied = 0;
                    const Copy copy = copyTreeChecked(from, moving, system, {}, &journal.copied, nullptr, &copied, &why);
                    if (copy == Copy::Ended)
                        return outcome;
                    if (copy != Copy::Done)
                        return keep(why);
                    say("copied and checked " + std::to_string(copied) + " files that were new or changed, into " + utf8Of(moving));
                    if (!reached(system, "rename"))
                        return outcome;
                    if (!renameFolder(system, moving, into))
                        return keep(utf8Of(into) + " could not be put in place.");
                }
            }
            if (!reached(system, "mark"))
                return outcome;
            if (!setMark(folders, journal.to))
            {
                // As it was: the renamed folder back; a copy stays beside the original (the journal too: nothing is
                // removed on the way out of a failure). A folder that cannot be renamed back is where the files are.
                if (renamed && !renameFolder(system, into, from))
                    return unrecorded(journal.to);
                if (!renamed)
                    fs::rename(into, moving, ec);
                return wait();
            }
            if (!renamed)
            {
                if (!reached(system, "remove"))
                    return outcome;
                say(removeFolder(from) ? "the old folder removed (" + utf8Of(from) + ")"
                                       : "the old folder could not be removed whole: remove " + utf8Of(from) + " yourself");
            }
            say(std::string("your files are kept ") + placeName(journal.to) + " now (" + utf8Of(into) + ")");
        }
        if (!reached(system, "done"))
            return outcome;
        fs::remove(folders.journal(), ec);
        outcome.kind = MoveOutcome::Kind::Moved;
        return outcome;
    }
}
