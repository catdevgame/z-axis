// The app under RecompLauncher (collection/recomplauncher.h): what its
// environment says, a picked disc's argument, its progress and wrong-file
// lines; and the release's recomplauncher.json against the app: the rows it
// passes to the setup are ones the setup knows.
#include "MiniTest.h"

#include "collection/extras/setup.h"
#include "collection/recomplauncher.h"

#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    using namespace zx::app;

    const std::vector<std::string> kGames = {"ai", "dm2", "bmx"};

    GetEnv envOf(const std::map<std::string, std::string> &values)
    {
        return [values](const char *name) -> const char *
        {
            const auto it = values.find(name);
            return it == values.end() ? nullptr : it->second.c_str();
        };
    }

    double numberOf(const std::string &line) { return std::strtod(line.c_str() + std::string("progress ").size(), nullptr); }
}

void register_recomplauncher_tests()
{
    MiniTest::Case("RecompLauncher", [](TestCase &tc)
    {
        tc.Run("its environment", [](TestCase &t)
        {
            t.IsTrue(!startedByRecompLauncher(envOf({})), "a player's own start");
            t.IsTrue(!startedByRecompLauncher(envOf({{"RECOMPLAUNCHER", ""}})), "empty is not set");
            t.IsTrue(!startedByRecompLauncher(envOf({{"RECOMPLAUNCHER", "0"}})), "0 is off");
            t.IsTrue(startedByRecompLauncher(envOf({{"RECOMPLAUNCHER", "1"}})), "1 is the launcher");
            t.Equals(recompLauncherData(envOf({})), std::string(), "no data folder given");
            t.Equals(recompLauncherData(envOf({{"RECOMPLAUNCHER_DATA", "/games/z/recompdata"}})), std::string("/games/z/recompdata"), "its folder");
        });

        tc.Run("a picked disc's argument", [](TestCase &t)
        {
            const auto disc = launcherPick("--ai=/discs/A = B.iso", kGames);
            t.IsTrue(disc.has_value(), "a game's PS2 disc");
            t.Equals(disc ? disc->game : "", std::string("ai"), "its game");
            t.Equals(disc ? disc->release : "?", std::string(), "no release: the PS2 disc");
            t.Equals(disc ? disc->path : "", std::string("/discs/A = B.iso"), "the path whole, its own = kept");
            const auto cube = launcherPick("--bmx-gamecube=x.iso", kGames);
            t.IsTrue(cube && cube->id == "bmx-gamecube" && cube->game == "bmx" && cube->release == "gamecube", "an extras disc");
            t.IsTrue(!launcherPick("--dm2-gamecube=x.iso", kGames), "a disc the app makes nothing from");
            t.IsTrue(!launcherPick("--thps=x.iso", kGames), "no such game");
            t.IsTrue(!launcherPick("--ai", kGames) && !launcherPick("ai=x", kGames) && !launcherPick("/discs", kGames), "not a pick");
        });

        tc.Run("a wrong disc's line is one line", [](TestCase &t)
        {
            t.Equals(wrongInputLine("ai", "Not this disc.\nTry another."), std::string("wrong-input ai Not this disc. Try another."), "one line");
        });

        tc.Run("progress over two games goes from 0 to 1 and never back", [](TestCase &t)
        {
            LauncherProgress progress(2);
            const std::vector<SetupProgress> steps = {
                {"Copying files", "A.BIN", 0, 100}, {"Copying files", "B.BIN", 50, 100}, {"Copying files", "C.BIN", 100, 100},
                {"Preparing game code", "Translating", 0, 1}, {"Preparing game code", "Compiling", 0, 200},
                {"Preparing game code", "Compiling", 200, 200}, {"Preparing game code", "Linking", 0, 1},
                {"Making extras", "", 1, 2}, {"Making extras", "", 2, 2}};
            double last = 0.0;
            for (const char *title : {"AI", "DM2"})
            {
                progress.nextGame(title);
                for (const SetupProgress &step : steps)
                {
                    const std::string line = progress.line(step);
                    if (line.empty())
                        continue;
                    t.IsTrue(line.rfind("progress ", 0) == 0, line);
                    t.IsTrue(line.find(std::string(" ") + title + ": ") != std::string::npos, "names its game: " + line);
                    t.IsTrue(numberOf(line) >= last && numberOf(line) <= 1.0, "forward: " + line);
                    last = numberOf(line);
                }
                t.IsTrue(last >= (std::string(title) == "AI" ? 0.4 : 0.9), "each game its half");
            }
            t.Equals(progress.line(steps.back()), std::string(), "nothing new, no line");
        });

        tc.Run("every row recomplauncher.json passes to the setup is one it knows", [](TestCase &t)
        {
            std::ifstream in("recomplauncher.json"); // (the tests run from the tree's root)
            std::stringstream text;
            text << in.rdbuf();
            const std::string json = text.str();
            t.IsTrue(!json.empty(), "the file is at the tree's root");
            std::set<std::string> passed;
            for (size_t at = json.find("={input:"); at != std::string::npos; at = json.find("={input:", at + 1))
            {
                const size_t open = json.rfind('"', at), close = json.find('"', at);
                const std::string argument = json.substr(open + 1, close - open - 1);
                const auto pick = launcherPick(argument, kGames);
                t.IsTrue(pick.has_value(), "the setup knows " + argument);
                if (pick)
                {
                    t.Equals(pick->path, "{input:" + pick->id + "}", "its own row's file");
                    passed.insert(pick->id);
                }
            }
            t.Equals(passed.size(), kGames.size() + extras::extrasDiscs().size(), "each game's disc and each extras disc");
            t.IsTrue(json.find(kLauncherSetupMark) != std::string::npos, "prepare.done is the setup's mark");
        });
    });
}
