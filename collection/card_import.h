#pragma once

// A PS2 save imported from another program's file into the app's card folder
// (the HLE card layout) or a native save file. The files, told by their
// bytes, whatever their names:
//   a memory card image (PCSX2's .ps2: 8 MB and larger, with or without the
//   ECC spare bytes), which holds many saves;
//   one save's file: EMS adapter (.psu), MAX Drive (.max), CodeBreaker (.cbs).
// Every function that takes a card image takes any of them.

#include "collection/settings.h" // GetEnv

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace zx::app
{
    // A save folder: its name on the card (BASLUS-20327CEAIGAME) and its files.
    struct CardSave
    {
        std::string name;
        std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
    };
    // The save folder saveDir of the file (a single-save file's one save
    // must be it). The second form: the file's bytes read already (a
    // document picked on Android has no path).
    bool readCardSave(const std::filesystem::path &cardImage, const std::string &saveDir, CardSave &save, std::string *error = nullptr);
    bool readCardSave(const std::vector<uint8_t> &cardImage, const std::string &saveDir, CardSave &save, std::string *error = nullptr);
    // The save folders the file holds (a card's, in its order; a single-save
    // file's one); none for a file that is none of the above.
    std::vector<std::string> cardSaveNames(const std::vector<uint8_t> &cardImage);
    // Copies saveDir from the card image into slotFolder/saveDir (the HLE card
    // layout). An existing save there is kept unless overwrite is set.
    bool importCardSave(const std::filesystem::path &cardImage, const std::string &saveDir,
                        const std::filesystem::path &slotFolder, bool overwrite, std::string *error = nullptr);
    // Copies the data file of saveDir (dataFile; empty: the file named like
    // the folder, e.g. BASLUS-20327CEAIGAME/BASLUS-20327CEAIGAME) from the
    // card image to a native save file, written atomically
    // (runtime/save_store.h). An existing file is kept unless overwrite
    // is set (then it becomes .bak).
    bool importCardSaveToFile(const std::filesystem::path &cardImage, const std::string &saveDir,
                              const std::filesystem::path &file, bool overwrite, std::string *error = nullptr,
                              const std::string &dataFile = {});
    bool importCardSaveToFile(const std::vector<uint8_t> &cardImage, const std::string &saveDir,
                              const std::filesystem::path &file, bool overwrite, std::string *error = nullptr,
                              const std::string &dataFile = {});
    // The card's other save folders of a game (DM2's park and replay
    // libraries), each that the card has copied into cardFolder/<folder> as
    // importCardSave does (an earlier copy there replaced only with
    // overwrite): the game's own import brings them in from there. The
    // folders copied; error says why one could not be.
    std::vector<std::string> importCardFolders(const std::filesystem::path &cardImage, const std::vector<std::string> &folders,
                                               const std::filesystem::path &cardFolder, bool overwrite,
                                               std::string *error = nullptr);
    std::vector<std::string> importCardFolders(const std::vector<uint8_t> &cardImage, const std::vector<std::string> &folders,
                                               const std::filesystem::path &cardFolder, bool overwrite,
                                               std::string *error = nullptr);
    // Card images under PCSX2's usual memcards folders that hold saveDir.
    std::vector<std::filesystem::path> findPcsx2CardsWithSave(const std::string &saveDir, const GetEnv &getEnv);
}
