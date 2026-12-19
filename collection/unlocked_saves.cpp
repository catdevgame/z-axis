// The Everything Unlocked profile's saves (collection/unlocked_saves.h).
#include "collection/unlocked_saves.h"

#include "collection/unlocked_saves_data.h"

#include "runtime/save_store.h"

#include <miniz.h>

#include <cstring>

namespace zx::collection
{
    namespace
    {
        // One file of a game's profile: <profile><kind>, as a zlib stream.
        struct UnlockedFile
        {
            const char *game;
            const char *kind; // ".sav": the game save
            const unsigned char *packed;
            size_t packedBytes;
        };
        namespace data = unlocked_data;
        const UnlockedFile kUnlockedFiles[] = {
            {"ai", ".sav", data::kAiSave, sizeof(data::kAiSave)},
            {"dm2", ".sav", data::kDm2Save, sizeof(data::kDm2Save)},
            {"bmx", ".sav", data::kBmxSave, sizeof(data::kBmxSave)},
        };
        constexpr size_t kUnlockedFileCount = sizeof(kUnlockedFiles) / sizeof(kUnlockedFiles[0]);

        // No save is larger than a memory card.
        constexpr size_t kMostBytes = 8u * 1024u * 1024u;

        std::vector<uint8_t> unpacked(const UnlockedFile &file)
        {
            std::vector<uint8_t> out;
            mz_stream stream{};
            if (mz_inflateInit(&stream) != MZ_OK)
                return out;
            stream.next_in = file.packed;
            stream.avail_in = static_cast<unsigned int>(file.packedBytes);
            std::vector<uint8_t> chunk(64u * 1024u);
            int status = MZ_OK;
            while (status == MZ_OK && out.size() <= kMostBytes)
            {
                stream.next_out = chunk.data();
                stream.avail_out = static_cast<unsigned int>(chunk.size());
                status = mz_inflate(&stream, MZ_NO_FLUSH);
                out.insert(out.end(), chunk.begin(), chunk.end() - stream.avail_out);
            }
            mz_inflateEnd(&stream);
            if (status != MZ_STREAM_END)
                out.clear();
            return out;
        }

        bool isGameSave(const UnlockedFile &file, std::string_view game)
        {
            return game == file.game && std::strcmp(file.kind, ".sav") == 0;
        }
    }

    bool hasUnlockedSave(std::string_view game)
    {
        for (size_t i = 0; i < kUnlockedFileCount; ++i)
            if (isGameSave(kUnlockedFiles[i], game))
                return true;
        return false;
    }

    std::vector<uint8_t> unlockedSave(std::string_view game)
    {
        for (size_t i = 0; i < kUnlockedFileCount; ++i)
            if (isGameSave(kUnlockedFiles[i], game))
                return unpacked(kUnlockedFiles[i]);
        return {};
    }

    bool writeUnlockedSave(std::string_view game, const std::filesystem::path &savesDir, const std::string &profile, std::string *error)
    {
        const auto fail = [error](const std::string &why)
        {
            if (error)
                *error = why;
            return false;
        };
        if (!hasUnlockedSave(game))
            return fail("the app has no such save of this game");
        const std::string stem = zx::saves::safeFileName(profile, kUnlockedProfile);
        std::error_code ec;
        std::filesystem::create_directories(savesDir, ec);
        // (the game save last: a profile has a save once its .sav is there)
        for (const bool gameSave : {false, true})
            for (size_t i = 0; i < kUnlockedFileCount; ++i)
            {
                const UnlockedFile &file = kUnlockedFiles[i];
                if (game != file.game || isGameSave(file, game) != gameSave)
                    continue;
                const std::filesystem::path path = savesDir / (stem + file.kind);
                if (std::filesystem::exists(path, ec))
                    continue;
                const std::vector<uint8_t> bytes = unpacked(file);
                std::string why;
                if (bytes.empty())
                    return fail(std::string("the app's ") + file.game + file.kind + " does not unpack");
                if (!zx::saves::writeFileAtomic(path, bytes.data(), bytes.size(), &why))
                    return fail(why);
            }
        return true;
    }
}
