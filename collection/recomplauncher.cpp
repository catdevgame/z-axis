// The app under RecompLauncher (collection/recomplauncher.h).
#include "collection/recomplauncher.h"

#include "collection/extras/setup.h"

#include <algorithm>
#include <cstdio>

namespace zx::app
{
    namespace
    {
        std::string valueOf(const GetEnv &getEnv, const char *name)
        {
            const char *value = getEnv ? getEnv(name) : nullptr;
            return value ? value : "";
        }

        // On one line, as the launcher reads them.
        std::string oneLine(std::string text)
        {
            std::replace_if(text.begin(), text.end(), [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
            return text;
        }
    }

    bool startedByRecompLauncher(const GetEnv &getEnv)
    {
        const std::string value = valueOf(getEnv, "RECOMPLAUNCHER");
        return !value.empty() && value != "0";
    }

    std::string recompLauncherData(const GetEnv &getEnv)
    {
        return valueOf(getEnv, "RECOMPLAUNCHER_DATA");
    }

    std::optional<LauncherPick> launcherPick(std::string_view argument, const std::vector<std::string> &games)
    {
        const size_t equals = argument.find('=');
        if (argument.substr(0, 2) != "--" || equals == std::string_view::npos)
            return std::nullopt;
        LauncherPick pick;
        pick.id = std::string(argument.substr(2, equals - 2));
        pick.path = std::string(argument.substr(equals + 1));
        const size_t dash = pick.id.find('-');
        pick.game = pick.id.substr(0, dash);
        if (std::find(games.begin(), games.end(), pick.game) == games.end())
            return std::nullopt;
        if (dash == std::string::npos)
            return pick;
        pick.release = pick.id.substr(dash + 1);
        for (const extras::ExtrasDisc *disc : extras::extrasDiscsOf(pick.game))
            if (pick.release == disc->release)
                return pick;
        return std::nullopt;
    }

    std::string wrongInputLine(const std::string &id, const std::string &reason)
    {
        return "wrong-input " + id + " " + oneLine(reason);
    }

    void LauncherProgress::nextGame(const std::string &title)
    {
        ++m_game;
        m_title = title;
        m_stage.clear();
        m_from = m_to = m_reached = 0.0;
    }

    std::string LauncherProgress::line(const SetupProgress &progress)
    {
        // The disc's copy names each file it copies: one stage whatever the
        // file. The code's step names its own part there.
        const bool copying = progress.step == "Copying files";
        const std::string stage = copying || progress.file.empty() ? progress.step : progress.step + ": " + progress.file;
        if (stage != m_stage)
        {
            m_stage = stage;
            m_from = m_reached;
            // (the compile is most of a setup; what comes after it, or has no share of its own, a part of what is left)
            const double end = copying ? 0.2 : progress.file == "Compiling" ? 0.9 : 0.0;
            m_to = end > m_from ? end : m_from + (1.0 - m_from) * 0.1;
        }
        const double part = progress.total ? std::min(1.0, static_cast<double>(progress.done) / static_cast<double>(progress.total)) : 0.0;
        m_reached = std::max(m_reached, m_from + (m_to - m_from) * part);
        const double before = static_cast<double>(m_game ? std::min(m_game, m_games) - 1u : 0u);
        char number[32];
        std::snprintf(number, sizeof(number), "%.2f", (before + m_reached) / static_cast<double>(m_games));
        std::string out = std::string("progress ") + number + " " + (m_title.empty() ? "" : m_title + ": ") + oneLine(m_stage);
        if (out == m_last)
            return {};
        m_last = out;
        return out;
    }
}
