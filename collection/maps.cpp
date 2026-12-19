// Custom maps (collection/maps.h): a map folder's description, the maps of
// the maps folder, the slot each game lends, a map converted for another
// game and the folders a boot into a map reads.
#include "collection/maps.h"

#include "collection/disc_check.h"
#include "collection/levels/export.h"
#include "collection/mods.h"
#include "runtime/game_files.h"
#include "runtime/zip_archive.h"
#include "strings.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

namespace zx::app
{
    namespace
    {
        std::string upper(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return text;
        }

        // The slots lent, by game, each with the game's own start into it
        // (its devstart override reads ZX_DEV_START_LEVEL); a game's first
        // that the setup starts takes the maps converted for it.
        // - AI's Tutorial (folder TUT, level 7) is reached in free skate
        //   only through the Estate's entry (aggressive_inline_estate.cpp:
        //   on with ZX_ESTATE=1 and the Estate made from the GameCube
        //   disc; a mod's TUT files are read before the Estate's provider).
        //   Its free skate runs the map's TUTT.BIN (the Estate's has its
        //   lessons). The Movie Lot (MOVIE, free skate's first entry) is
        //   open from the start and needs nothing: the slot without the
        //   GameCube disc. A level's records (top speed and the rest) are
        //   in the career save: the start keeps the slot level's as they
        //   were (ZX_AI_KEEP_LEVEL_RECORDS; the Estate's own records file
        //   too, as its row is the one in RAM).
        // - DM2's FREERIDE reaches every level row (level select values 0 to
        //   7); the devstart opens the row for the pick and puts the
        //   riders' progress back once the level has begun. Woodward Camp
        //   (WOODWARD, value 0) is first: the one row open from the start,
        //   with the fewest extras of its own in the executable's tables. A
        //   FREERIDE level has no NPCs (those are ProQuest's: npcsInit) and
        //   no goals (ProQuest's); its gaps are the row's table's, found by
        //   its faces' tag words (a map's faces carry those its maker gave
        //   them); the rows differ in the tree fade (setupTreeFade: session
        //   levels 0 and 6, Swampy Trails and Galloon) and the far clip
        //   (g_levelFarClips: Woodward 187 m, Commercial 331 m). The
        //   level-point camera takes the map's own camera points
        //   (ZX_DM2_LEVEL_CAMERA_POINTS), not the row's in the
        //   executable's table. A FREERIDE ride sets none of the level's
        //   saved records (its bests: measured with them zeroed first); the
        //   start keeps the row's as they were all the same, should one ever
        //   be set (ZX_DM2_KEEP_LEVEL_RECORDS). The park slot (FREERIDE's value 8) is a
        //   park saved in the park editor over its theme
        //   (ZX_DM2_PARK_FILE): a converted level there would also hold
        //   the theme's editor objects, 4.6 MB of geometry (Woodward with
        //   them ran DM2's heap out), so it takes DM2's own parks only.
        // - BMX XXX's HARDCORE TOUR reaches every level row (the devstart
        //   opens the row for the pick and puts the bits back); The Bronx
        //   (CHL_MULY, the first row, open from the start) is first. A
        //   challenge row is ridden with no clock, a competition row's run
        //   (CMP_RMPG, CMP_ROOT) is two minutes. The tour reads the slot
        //   folder's OBJCTV.TXT (the map's own goals; none in a converted
        //   map's) and counts and marks its goals into the player's record
        //   of the row's level: the start keeps that record and puts it
        //   back when the ride is over (ZX_BMX_KEEP_LEVEL_GOALS). A row's
        //   NPC riders are the level number's, not its folder's: they stay
        //   out unless the map keeps them (ZX_BMX_LEVEL_NPCS).
        constexpr const char *kDm2Camera = "ZX_DM2_LEVEL_CAMERA_POINTS";
        constexpr const char *kBmxGoals = "ZX_BMX_KEEP_LEVEL_GOALS";
        constexpr const char *kBmxNpcs = "ZX_BMX_LEVEL_NPCS";
        constexpr const char *kAiRecords = "ZX_AI_KEEP_LEVEL_RECORDS";
        constexpr const char *kDm2Records = "ZX_DM2_KEEP_LEVEL_RECORDS";
        const std::vector<MapSlot> kMapSlots = {
            {"ai", "TUT", "ASSETS/LEVELS", "ESTATE", "ZX_ESTATE", kAiRecords, "", "ESTATE", Need::Estate},
            {"ai", "MOVIE", "ASSETS/LEVELS", "0", "", kAiRecords, "", "MOVIE"},
            // AI's other free skate levels (the select's entries 1 .. 6):
            // started as the game's own, lent to no map.
            {"ai", "CIVIC", "ASSETS/LEVELS", "1", "", kAiRecords, "", "CIVIC", Need::Nothing, false, false},
            {"ai", "INDUST", "ASSETS/LEVELS", "2", "", kAiRecords, "", "INDUST", Need::Nothing, false, false},
            {"ai", "BRDWLK", "ASSETS/LEVELS", "3", "", kAiRecords, "", "BRDWLK", Need::Nothing, false, false},
            {"ai", "CANNERY", "ASSETS/LEVELS", "4", "", kAiRecords, "", "CANNERY", Need::Nothing, false, false},
            {"ai", "HANGER", "ASSETS/LEVELS", "5", "", kAiRecords, "", "HANGER", Need::Nothing, false, false},
            {"ai", "MUSEUM", "ASSETS/LEVELS", "6", "", kAiRecords, "", "MUSEUM", Need::Nothing, false, false},
            {"dm2", "WOODWARD", "ASSETS/LEVELS", "0", kDm2Camera, kDm2Records, "", "WOODWARD"},
            {"dm2", "TRAINYAR", "ASSETS/LEVELS", "1", kDm2Camera, kDm2Records, "", "TRAINYAR"},
            {"dm2", "SWAMPYTR", "ASSETS/LEVELS", "2", kDm2Camera, kDm2Records, "", "SWAMPYTR"},
            {"dm2", "COMMERCI", "ASSETS/LEVELS", "3", kDm2Camera, kDm2Records, "", "COMMERCI"},
            {"dm2", "GALLOON", "ASSETS/LEVELS", "4", kDm2Camera, kDm2Records, "", "GALLOON"},
            {"dm2", "CLOVERLE", "ASSETS/LEVELS", "5", kDm2Camera, kDm2Records, "", "CLOVERLE"},
            {"dm2", "DEVILSPE", "ASSETS/LEVELS", "6", kDm2Camera, kDm2Records, "", "DEVILSPE"},
            {"dm2", "AIRPORT", "ASSETS/LEVELS", "7", kDm2Camera, kDm2Records, "", "AIRPORT"},
            {"dm2", "PARK", "ASSETS/EDITOR", "PARK", "", "", "", "", Need::Nothing, true},
            {"bmx", "CHL_MULY", "ASSETS/LEVELS", "CHL_MULY", "", kBmxGoals, kBmxNpcs, "CHL_MULY"},
            {"bmx", "CHL_DAM", "ASSETS/LEVELS", "CHL_DAM", "", kBmxGoals, kBmxNpcs, "CHL_DAM"},
            {"bmx", "CHL_MNCO", "ASSETS/LEVELS", "CHL_MNCO", "", kBmxGoals, kBmxNpcs, "CHL_MNCO"},
            {"bmx", "CHL_NASA", "ASSETS/LEVELS", "CHL_NASA", "", kBmxGoals, kBmxNpcs, "CHL_NASA"},
            {"bmx", "CHL_SHEP", "ASSETS/LEVELS", "CHL_SHEP", "", kBmxGoals, kBmxNpcs, "CHL_SHEP"},
            {"bmx", "CHL_SYRA", "ASSETS/LEVELS", "CHL_SYRA", "", kBmxGoals, kBmxNpcs, "CHL_SYRA"},
            {"bmx", "CMP_RMPG", "ASSETS/LEVELS", "CMP_RMPG", "", kBmxGoals, kBmxNpcs, "CMP_RMPG"},
            {"bmx", "CMP_ROOT", "ASSETS/LEVELS", "CMP_ROOT", "", kBmxGoals, kBmxNpcs, "CMP_ROOT"},
        };
        constexpr const char *kParkFile = "park.dat";

        levels::Engine engineOf(std::string_view game)
        {
            if (game == "dm2")
                return levels::Engine::Zge2;
            if (game == "bmx")
                return levels::Engine::Zge4;
            return levels::Engine::Zge3;
        }
    }

    namespace
    {
        // The stock levels, each game's in its level select's order, named
        // as the select shows them (DM2's are all capitals there). AI's
        // Tutorial and Zoo are on its PS2 disc though its free skate lists
        // neither: other games' players get them like the rest.
        constexpr const char *kStockLevelsFolder = "ASSETS/LEVELS";
        const std::vector<StockLevel> kStockLevels = {
            {"ai", "MOVIE", "Movie Lot"},
            {"ai", "CIVIC", "Civic Center"},
            {"ai", "INDUST", "Industrial"},
            {"ai", "BRDWLK", "Boardwalk"},
            {"ai", "CANNERY", "Cannery"},
            {"ai", "HANGER", "Airfield"},
            {"ai", "MUSEUM", "Museum"},
            {"ai", "TUT", "Tutorial"},
            {"ai", "ZOO", "Zoo"},
            {"dm2", "WOODWARD", "Woodward Camp"},
            {"dm2", "TRAINYAR", "Trainyards"},
            {"dm2", "SWAMPYTR", "Swamp Trails"},
            {"dm2", "COMMERCI", "Commercial District"},
            {"dm2", "GALLOON", "Galloon Water Park"},
            {"dm2", "CLOVERLE", "Hwy 47 Cloverleaf"},
            {"dm2", "DEVILSPE", "Devil's Peak"},
            {"dm2", "AIRPORT", "Airport Garage"},
            {"bmx", "CHL_MULY", "The Bronx, NYC"},
            {"bmx", "CHL_DAM", "The Dam"},
            {"bmx", "CHL_MNCO", "Las Vegas"},
            {"bmx", "CHL_NASA", "Launch Pad 69"},
            {"bmx", "CHL_SHEP", "Sheep Hills"},
            {"bmx", "CHL_SYRA", "Syracuse"},
            {"bmx", "CMP_RMPG", "Rampage Skatepark"},
            {"bmx", "CMP_ROOT", "UGP Roots Jam"},
        };

        // The measured fit table (tools/modding/stock_fit.py measure).
        struct StockFit
        {
            const char *game, *folder, *player;
            bool fits;
            size_t bytes;
            const char *why;
        };
#define STOCK_FIT_DIGEST(digest)
#define STOCK_FIT(game, folder, player, fits, bytes, why) {game, folder, player, fits, bytes, why},
        const StockFit kStockFit[] = {
#include "collection/stock_fit.inc"
        };
#undef STOCK_FIT_DIGEST
#undef STOCK_FIT
#define STOCK_FIT_DIGEST(digest) digest
#define STOCK_FIT(game, folder, player, fits, bytes, why)
        constexpr const char *kStockFitDigest =
#include "collection/stock_fit.inc"
            ;
#undef STOCK_FIT_DIGEST
#undef STOCK_FIT

        // The levels left out of the list by name, whatever the converter
        // says of them: what the play test found unfit (lane astra1's
        // grades, 1.5.0 item 20: $ZAXIS_SCRATCH/astra/levels.md), each with
        // its reason. `player` "": every player, the level's own game's too.
        // A row comes off this table when its fault is fixed and the level
        // played again.
        struct StockLeftOut
        {
            const char *game, *folder, *player, *why;
        };
        constexpr StockLeftOut kStockLeftOut[] = {
            // AI's Tutorial: its lessons' objects are its script's, shown a lesson at a time; without them it is an
            // empty square, with them all (as converted) every lesson stands at once. Out for good (2026-12-18).
            {"ai", "TUT", "", "the Tutorial is an empty square without its lessons"},
            // AI's Zoo: the PS2 disc's folder is the level the game never finished (it converts, with no textures:
            // a grey world); the Zoo the collection plays is made from the Xbox release, and that one is over both
            // games' budgets (859 parts for DM2's 682 and 10.8 MB for its 10.1; 10.2 MB for BMX XXX's 8.7).
            {"ai", "ZOO", "dm2", "the disc's Zoo is unfinished (no textures), the finished one over Dave Mirra BMX 2's budget"},
            {"ai", "ZOO", "bmx", "the disc's Zoo is unfinished (no textures), the finished one over BMX XXX's budget"},
        };

        // The riders the map page's row offers a game's player: those every
        // save of the game has open, by the game's own number for each
        // (AI: the skater's record; DM2 and BMX XXX: the character) and
        // under the game's own name for each, in the order of its select.
        const std::vector<FreeplayRider> kAiRiders = {
            {7, "Jaren Grob"},     {3, "Taig Khris"},        {2, "Shane Yost"},  {4, "Franky Morales"},
            {11, "Chrissy"},       {5, "Matt Lindenmuth"},   {10, "Sam Fogarty"}, {12, "Jordan"},
            {6, "Sven Boekhorst"}, {8, "Matt Salerno"},      {9, "Eito Yasutoko"}, {1, "Chris Edwards"},
        };
        const std::vector<FreeplayRider> kDm2Riders = {
            {0, "Dave Mirra"},     {1, "Ryan Nyquist"},  {2, "Troy McMurray"},  {3, "Mike Laird"},  {4, "Tim Mirra"},
            {5, "Kenan Harkin"},   {6, "Leigh Ramsdell"}, {7, "Joey Garcia"},   {8, "Rick Moliterno"}, {9, "Todd Lyons"},
            {10, "Luc-E"},         {11, "Scott Wirch"},  {12, "Colin MacKay"},  {13, "Zach Shaw"},
        };
        const std::vector<FreeplayRider> kBmxRiders = {
            {0, "Twan"},   {1, "Mika"},      {2, "Rave"},      {3, "La'Tey"},  {4, "Itchi"},   {5, "Karma"},
            {6, "Manuel"}, {7, "Hellkitty"}, {8, "Tripledub"}, {9, "Joyride"}, {10, "Skeeter"}, {11, "Nutter"},
        };
        const std::vector<FreeplayRider> kNoRiders;
    }

    const std::vector<FreeplayRider> &freeplayRiders(std::string_view game)
    {
        return game == "ai" ? kAiRiders : game == "dm2" ? kDm2Riders : game == "bmx" ? kBmxRiders : kNoRiders;
    }

    int freeplayDefaultRider(std::string_view game)
    {
        // The game's own first choice: AI's "CE", the first character of the other two.
        return game == "ai" ? 1 : 0;
    }

    const char *freeplayRiderWord(std::string_view game)
    {
        return game == "ai" ? "Skater" : "Rider";
    }

    namespace
    {
        std::string trimmedText(const std::string &text)
        {
            const size_t first = text.find_first_not_of(" \t\r");
            const size_t last = text.find_last_not_of(" \t\r");
            return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
        }

        // The picks file's value for `key` ("" none): its last "key = value" line.
        std::string freeplayPick(const std::filesystem::path &file, const std::string &key)
        {
            std::string value;
            std::ifstream in(file);
            std::string line;
            while (std::getline(in, line))
                if (const size_t equals = line.find('='); equals != std::string::npos && trimmedText(line.substr(0, equals)) == key)
                    value = trimmedText(line.substr(equals + 1));
            return value;
        }

        // The key's line written (the other lines as they were). False: not written.
        bool setFreeplayPick(const std::filesystem::path &file, const std::string &key, const std::string &value)
        {
            std::vector<std::string> lines;
            {
                std::ifstream in(file);
                std::string line;
                while (std::getline(in, line))
                {
                    const size_t equals = line.find('=');
                    if (equals != std::string::npos && trimmedText(line.substr(0, equals)) == key)
                        continue;
                    if (!trimmedText(line).empty())
                        lines.push_back(trimmedText(line));
                }
            }
            lines.push_back(key + " = " + value);
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            const std::filesystem::path partial = file.parent_path() / (file.filename().string() + ".part");
            {
                std::ofstream out(partial, std::ios::trunc);
                for (const std::string &line : lines)
                    out << line << "\n";
                out.flush();
                if (!out)
                    return false;
            }
            std::filesystem::rename(partial, file, ec);
            return !ec;
        }

        constexpr const char *kTileDefaultKey = "tile.on_by_default";
    }

    int freeplayRider(const std::filesystem::path &file, std::string_view game)
    {
        const std::string value = freeplayPick(file, std::string(game) + ".rider");
        if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos || value.size() > 3)
            return freeplayDefaultRider(game);
        const int number = std::atoi(value.c_str());
        for (const FreeplayRider &each : freeplayRiders(game))
            if (each.number == number)
                return number;
        return freeplayDefaultRider(game);
    }

    bool setFreeplayRider(const std::filesystem::path &file, std::string_view game, int rider)
    {
        return setFreeplayPick(file, std::string(game) + ".rider", std::to_string(rider));
    }

    bool freeplayTileDefaultApplied(const std::filesystem::path &file)
    {
        return freeplayPick(file, kTileDefaultKey) == "applied";
    }

    bool markFreeplayTileDefaultApplied(const std::filesystem::path &file)
    {
        return setFreeplayPick(file, kTileDefaultKey, "applied");
    }

    const std::vector<StockLevel> &stockLevels() { return kStockLevels; }

    const char *stockFitDigest() { return kStockFitDigest; }

    size_t stockFitPairs() { return std::size(kStockFit); }

    std::string levelSourcesDigest(const std::filesystem::path &levelsDir)
    {
        std::vector<std::filesystem::path> files;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(levelsDir, ec), last; !ec && it != last; it.increment(ec))
            if (it->is_regular_file(ec))
                files.push_back(it->path());
        std::sort(files.begin(), files.end(),
                  [](const std::filesystem::path &a, const std::filesystem::path &b) { return a.filename().string() < b.filename().string(); });
        Sha256 hash;
        for (const std::filesystem::path &file : files)
        {
            std::ifstream in(file, std::ios::binary);
            std::string bytes = file.filename().string();
            bytes.push_back('\0');
            for (std::istreambuf_iterator<char> it(in), end; it != end; ++it)
                if (*it != '\r')
                    bytes.push_back(*it);
            hash.update(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
        }
        return hash.finishHex();
    }

    StockListing stockListing(const StockLevel &level, std::string_view player)
    {
        StockListing listing;
        for (const StockLeftOut &out : kStockLeftOut)
            if (std::string_view(out.game) == level.game && std::string_view(out.folder) == level.folder &&
                (!out.player[0] || player == out.player))
            {
                listing.why = out.why;
                return listing;
            }
        if (player == level.game)
        {
            // As the disc has it: when the game's own free play starts it.
            const MapSlot *own = mapSlot(level.game, level.folder);
            listing.listed = own && !own->park;
            if (!listing.listed)
                listing.why = "its own game's free play does not start it";
            return listing;
        }
        for (const StockFit &fit : kStockFit)
            if (std::string_view(fit.game) == level.game && std::string_view(fit.folder) == level.folder && player == fit.player)
            {
                listing.listed = fit.fits;
                listing.why = fit.fits ? "" : fit.why;
                return listing;
            }
        listing.why = "not measured";
        return listing;
    }

    std::vector<CustomMap> listStockMaps(const std::map<std::string, std::filesystem::path> &discs)
    {
        std::vector<CustomMap> maps;
        for (const StockLevel &level : kStockLevels)
        {
            const auto disc = discs.find(level.game);
            if (disc == discs.end() || disc->second.empty())
                continue;
            // (any case, as the game's file system reads the disc's folder)
            zx::game_files::GameFileRoots roots;
            roots.mods = {disc->second};
            zx::game_files::GameFileSystem folder(std::move(roots));
            if (!folder.exists(std::string(kStockLevelsFolder) + "/" + level.folder + "/" + level.folder + ".GEO"))
                continue;
            CustomMap map;
            map.name = level.name;
            map.game = level.game;
            map.slot = level.folder;
            map.folder = disc->second;
            map.folderName = level.folder;
            map.where = std::string(level.game) + "/" + level.folder;
            map.stock = true;
            maps.push_back(std::move(map));
        }
        return maps;
    }

    bool parseMapDescription(std::string_view text, CustomMap &out, std::string *error, std::string_view game)
    {
        CustomMap map;
        std::string section;
        std::string npcs;
        bool inMap = false;
        std::istringstream in{std::string(text)};
        std::string line;
        while (std::getline(in, line))
        {
            std::string content = trim(line);
            // A comment after the value too (; ...).
            if (const size_t semicolon = content.find(';'); semicolon != std::string::npos)
                content = trim(std::string_view(content).substr(0, semicolon));
            if (content.empty() || content[0] == '#')
                continue;
            if (content.front() == '[' && content.back() == ']')
            {
                section = lower(trim(std::string_view(content).substr(1, content.size() - 2)));
                inMap = inMap || section == "map";
                continue;
            }
            if (section != "map")
                continue;
            const size_t equals = content.find('=');
            if (equals == std::string::npos)
                continue;
            const std::string key = lower(trim(std::string_view(content).substr(0, equals)));
            const std::string value = trim(std::string_view(content).substr(equals + 1));
            if (key == "name")
                map.name = value;
            else if (key == "game")
                map.game = lower(value);
            else if (key == "slot")
                map.slot = upper(value);
            else if (key.rfind("slot.", 0) == 0 && key.size() > 5)
                map.targets[key.substr(5)] = upper(value);
            else if (key == "park")
                map.park = value;
            else if (key == "preview")
                map.preview = value;
            else if (key == "author")
                map.author = value;
            else if (key == "npcs")
            {
                npcs = lower(value);
                map.slotNpcs = npcs == "slot";
            }
        }
        auto fail = [&](const char *why)
        {
            if (error)
                *error = why;
            return false;
        };
        if (!inMap)
            return fail("no [map] section");
        if (map.game.empty())
            map.game = lower(std::string(game));
        if (map.name.empty())
            return fail("[map] has no name");
        if (map.game.empty())
            return fail("[map] has no game (ai, dm2, bmx)");
        if (map.slot.empty())
            return fail("[map] has no slot (the level folder its files replace)");
        if (map.preview.find('/') != std::string::npos || map.preview.find('\\') != std::string::npos || map.preview == "..")
            return fail("[map] preview must be a file in the map's folder");
        if (!npcs.empty() && npcs != "none" && npcs != "slot")
            return fail("[map] npcs must be none or slot");
        if (map.park.find('/') != std::string::npos || map.park.find('\\') != std::string::npos || map.park == "..")
            return fail("[map] park must be a file in the map's folder");
        if (const MapSlot *own = mapSlot(map.game, map.slot); own && own->park && map.park.empty())
            map.park = kParkFile;
        out = std::move(map);
        return true;
    }

    bool isMapFolder(const std::filesystem::path &folder)
    {
        if (const zx::game_files::ZipPath zip = zx::game_files::zipPathOf(folder); zip.zip)
            return zip.zip->hasFile(zip.inside.empty() ? std::string("MAP.INI") : zip.inside + "/MAP.INI");
        std::error_code ec;
        return std::filesystem::is_regular_file(folder / kMapDescriptionFile, ec);
    }

    bool CustomMap::readPreview(std::vector<uint8_t> &out) const
    {
        return !preview.empty() && zx::game_files::readFileBelow(folder, preview, out);
    }

    std::vector<CustomMap> listAllMaps(const std::vector<Mod> &sharedMods, const std::filesystem::path &mapsRoot,
                                       const std::vector<CustomMap> &gameMaps)
    {
        std::vector<CustomMap> maps;
        for (const Mod &mod : sharedMods)
            if (mod.isMap() && mod.problem.empty())
            {
                CustomMap map = mod.map;
                map.where = mod.orderKey();
                maps.push_back(std::move(map));
            }
        maps.insert(maps.end(), gameMaps.begin(), gameMaps.end());
        for (CustomMap &map : listCustomMaps(mapsRoot))
            maps.push_back(std::move(map));
        return maps;
    }

    std::vector<CustomMap> listCustomMaps(const std::filesystem::path &mapsRoot)
    {
        std::vector<CustomMap> maps;
        std::vector<std::filesystem::path> folders;
        std::error_code ec;
        if (!mapsRoot.empty() && std::filesystem::is_directory(mapsRoot, ec))
            for (std::filesystem::directory_iterator it(mapsRoot, ec), last; !ec && it != last; it.increment(ec))
                if (it->is_directory(ec) && isMapFolder(it->path()))
                    folders.push_back(it->path());
        std::sort(folders.begin(), folders.end(),
                  [](const std::filesystem::path &a, const std::filesystem::path &b) { return a.filename().string() < b.filename().string(); });
        for (const std::filesystem::path &folder : folders)
        {
            std::ifstream in(folder / kMapDescriptionFile, std::ios::binary);
            if (!in)
                continue;
            const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            CustomMap map;
            if (!parseMapDescription(text, map))
                continue;
            map.folder = folder;
            map.folderName = folder.filename().string();
            map.where = std::string(kMapsFolder) + "/" + map.folderName;
            maps.push_back(std::move(map));
        }
        return maps;
    }

    const std::vector<MapSlot> &mapSlots()
    {
        return kMapSlots;
    }

    const MapSlot *mapSlot(std::string_view game, std::string_view slot)
    {
        for (const MapSlot &lent : kMapSlots)
            if (game == lent.game && slot == lent.slot)
                return &lent;
        return nullptr;
    }

    std::vector<const MapSlot *> mapSlotsOf(std::string_view game)
    {
        std::vector<const MapSlot *> slots;
        for (const MapSlot &lent : kMapSlots)
            if (game == lent.game)
                slots.push_back(&lent);
        return slots;
    }

    const MapSlot *mapSlotOf(std::string_view game)
    {
        const std::vector<const MapSlot *> slots = mapSlotsOf(game);
        return slots.empty() ? nullptr : slots.front();
    }

    const MapSlot *mapSlotFor(const CustomMap &map, std::string_view player, const SlotStartable &startable)
    {
        const auto starts = [&startable](const MapSlot *slot) { return slot && (!startable || startable(*slot)); };
        const auto firstLent = [&]() -> const MapSlot *
        {
            for (const MapSlot *slot : mapSlotsOf(player))
                if (!slot->park && slot->lent && starts(slot))
                    return slot;
            return nullptr;
        };
        const MapSlot *own = mapSlot(map.game, map.slot);
        if (map.stock)
        {
            // A stock level: its own game's player starts the level itself;
            // another game's gets it converted into that game's first slot.
            if (map.game == player)
                return own && !own->park && starts(own) ? own : nullptr;
            return firstLent();
        }
        if (!own || !own->lent)
            return nullptr;
        if (own->park)
            return map.game == player && starts(own) ? own : nullptr; // a park is built by DM2's own park code
        if (map.game == player)
            return starts(own) ? own : firstLent(); // (its own game's other slot: the map converted with its goals)
        if (const auto named = map.targets.find(std::string(player)); named != map.targets.end())
            if (const MapSlot *slot = mapSlot(player, named->second); slot && !slot->park && slot->lent && starts(slot))
                return slot;
        return firstLent();
    }

    bool mapPlayableIn(const CustomMap &map, std::string_view player, const SlotStartable &startable)
    {
        return mapSlotFor(map, player, startable) != nullptr;
    }

    bool mapNeedsConversion(const CustomMap &map, const MapSlot &slot) { return &slot != mapSlot(map.game, map.slot); }

    bool mapReadsFolder(const CustomMap &map, const MapSlot &slot) { return !map.stock && !mapNeedsConversion(map, slot); }

    namespace
    {
        // A map moved into another slot of its own game keeps the files its
        // goals are in (convertMap), each read from its own slot's folder
        // and written under the target slot's name, in place of the
        // converter's empty one; a file the map lacks stays the converter's.
        void keepGoalFiles(const CustomMap &map, const MapSlot &target, levels::Converted &converted)
        {
            const MapSlot *own = mapSlot(map.game, map.slot);
            if (!own)
                return;
            // {the file in the map's slot folder, its name in the target's} ("*": the slot's name)
            std::vector<std::pair<std::string, std::string>> files;
            if (map.game == "ai")
                files = {{"*.BIN", "*.BIN"}, {"*T.BIN", "*T.BIN"}, {"MOTIONS.ZAL", "MOTIONS.ZAL"}};
            else if (map.game == "bmx")
                files = {{"OBJCTV.TXT", "OBJCTV.TXT"}, {"ANIMS.ZAL", "ANIMS.ZAL"}, {"CUTCOMP.ZAL", "CUTCOMP.ZAL"},
                         {"CUTSCENE.ZAL", "CUTSCENE.ZAL"}, {"MODELS.ZAL", "MODELS.ZAL"}};
            const auto named = [](const std::string &pattern, const char *slot)
            { return pattern[0] == '*' ? std::string(slot) + pattern.substr(1) : pattern; };
            zx::game_files::GameFileRoots roots;
            roots.mods = {map.folder};
            zx::game_files::GameFileSystem folder(std::move(roots));
            for (const auto &[from, to] : files)
            {
                const std::string source = std::string(own->folder) + "/" + own->slot + "/" + named(from, own->slot);
                levels::Bytes bytes;
                std::shared_ptr<zx::game_files::GameFile> file = folder.open(source);
                if (!file || !zx::game_files::readAll(*file, bytes))
                    continue;
                const std::string path = std::string(target.folder) + "/" + target.slot + "/" + named(to, target.slot);
                converted.files[path] = std::move(bytes);
                converted.report.push_back("its own " + named(from, own->slot) + " kept as " + named(to, target.slot) + " (its goals)");
            }
        }
    }

    levels::LevelFiles readMapLevelFiles(const CustomMap &map)
    {
        const MapSlot *own = mapSlot(map.game, map.slot);
        if (!map.stock && (!own || own->park))
            throw levels::LevelError("the map's files are in no level slot of " + map.game);
        // The map's level files where its own game's slot has them (any
        // case; the folder read as a mod's, so a zip is read in place); a
        // stock level's where its disc has them.
        zx::game_files::GameFileRoots roots;
        roots.mods = {map.folder};
        zx::game_files::GameFileSystem folder(std::move(roots));
        levels::LevelFiles files;
        const std::string levelFolder = (map.stock ? std::string(kStockLevelsFolder) : std::string(own->folder)) + "/" + map.slot + "/" + map.slot + ".";
        for (const char *ext : {"GEO", "INS", "DAT", "TXR"})
        {
            const std::string path = levelFolder + ext;
            std::shared_ptr<zx::game_files::GameFile> file = folder.open(path);
            if (!file || !zx::game_files::readAll(*file, files[ext]))
                throw levels::LevelError("the map has no " + path);
        }
        return files;
    }

    ConvertedMap convertMap(const CustomMap &map, const MapSlot &target)
    {
        const auto start = std::chrono::steady_clock::now();
        const levels::LevelFiles files = readMapLevelFiles(map);
        const levels::Model model = levels::exportLevel(engineOf(map.game), files);
        levels::Converted converted = levels::convertModel(model, engineOf(target.game), target.slot);
        if (map.game == target.game && !map.stock)
            keepGoalFiles(map, target, converted);
        ConvertedMap out;
        out.slot = &target;
        out.files = std::move(converted.files);
        out.report = std::move(converted.report);
        for (const auto &[path, data] : out.files)
            out.bytes += data.size();
        out.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        return out;
    }

    std::vector<std::filesystem::path> freeplayModsRoots(const std::filesystem::path &modsRoot, const std::vector<Mod> &mods,
                                                         const CustomMap &map, bool converted)
    {
        std::vector<std::filesystem::path> roots;
        roots.push_back(modsRoot);
        for (const Mod &mod : mods)
            if (mod.read && !mod.isMap())
                roots.push_back(mod.folder);
        if (!converted)
            roots.push_back(map.folder);
        return roots;
    }
}
