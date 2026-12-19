// PS2 saves from other programs (collection/card_import.h): reading a save
// out of a PCSX2 memory card image or a single-save file (.psu, .max, .cbs)
// and importing it into the app's card folder or a native save file.
#include "collection/card_import.h"
#include "strings.h"

#include "runtime/save_store.h"

#include <miniz.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <system_error>

namespace zx::app
{
    // ---- PCSX2 memory card images -----------------------------------------------
    // Layout as in tools/modding/ps2mc.py (mymc/PCSX2): 512-byte pages (+16 spare bytes
    // when the image has ECC), clusters of pagesPerCluster pages, a two-level
    // FAT, 512-byte directory entries.

    namespace
    {
        constexpr char kCardMagic[] = "Sony PS2 Memory Card Format ";
        constexpr uint32_t kFatEnd = 0xFFFFFFFFu;
        constexpr uint16_t kModeExists = 0x8000u;
        constexpr uint16_t kModeDir = 0x0020u;
        constexpr uint16_t kModeFile = 0x0010u;

        uint32_t u32At(const uint8_t *p)
        {
            return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        }

        struct CardEntry
        {
            uint16_t mode = 0;
            uint32_t length = 0;
            uint32_t cluster = 0;
            std::string name;
        };

        class CardImage
        {
        public:
            // (the image's bytes are the caller's, which outlive this)
            bool open(const std::vector<uint8_t> &image, std::string &error)
            {
                m_raw = image.data();
                m_size = image.size();
                if (m_size >= 528u && m_size % 528u == 0u)
                    m_rawPage = 528u;
                else if (m_size >= 512u && m_size % 512u == 0u)
                    m_rawPage = 512u;
                else
                {
                    error = "not a memory card image";
                    return false;
                }
                const uint8_t *sb = m_raw;
                if (std::memcmp(sb, kCardMagic, sizeof(kCardMagic) - 1) != 0)
                {
                    error = "the card image is not formatted";
                    return false;
                }
                m_pageLength = static_cast<uint32_t>(sb[0x28] | (sb[0x29] << 8));
                m_pagesPerCluster = static_cast<uint32_t>(sb[0x2A] | (sb[0x2B] << 8));
                m_allocOffset = u32At(sb + 0x34);
                m_root = u32At(sb + 0x3C);
                for (int i = 0; i < 32; ++i)
                    if (const uint32_t ifc = u32At(sb + 0x50 + i * 4))
                        m_ifc.push_back(ifc);
                if (m_pageLength != 512u || m_pagesPerCluster == 0u || m_pagesPerCluster > 16u || m_ifc.empty())
                {
                    error = "unsupported card geometry";
                    return false;
                }
                m_clusterSize = m_pageLength * m_pagesPerCluster;
                return true;
            }

            bool cluster(uint32_t n, std::vector<uint8_t> &out) const
            {
                out.resize(m_clusterSize);
                for (uint32_t i = 0; i < m_pagesPerCluster; ++i)
                {
                    const uint64_t offset = (static_cast<uint64_t>(n) * m_pagesPerCluster + i) * m_rawPage;
                    if (offset + 512u > m_size)
                        return false;
                    std::memcpy(out.data() + i * 512u, m_raw + offset, 512u);
                }
                return true;
            }

            bool fat(uint32_t n, uint32_t &value) const
            {
                const uint32_t perCluster = m_clusterSize / 4u;
                const uint32_t indirect = n / (perCluster * perCluster);
                if (indirect >= m_ifc.size())
                    return false;
                std::vector<uint8_t> data;
                if (!cluster(m_ifc[indirect], data))
                    return false;
                const uint32_t fatCluster = u32At(data.data() + ((n / perCluster) % perCluster) * 4u);
                if (!cluster(fatCluster, data))
                    return false;
                value = u32At(data.data() + (n % perCluster) * 4u);
                return true;
            }

            bool readChain(uint32_t first, uint32_t size, std::vector<uint8_t> &out) const
            {
                out.clear();
                uint32_t n = first;
                std::vector<uint8_t> data;
                for (uint32_t guard = 0; guard < 16384u && out.size() < size; ++guard)
                {
                    if (!cluster(m_allocOffset + n, data))
                        return false;
                    out.insert(out.end(), data.begin(), data.end());
                    uint32_t next = 0;
                    if (!fat(n, next))
                        return false;
                    if (next == kFatEnd)
                        break;
                    if ((next & 0x80000000u) == 0u)
                        return false;
                    n = next & 0x7FFFFFFFu;
                }
                if (out.size() < size)
                    return false;
                out.resize(size);
                return true;
            }

            bool entries(uint32_t first, uint32_t count, std::vector<CardEntry> &out) const
            {
                std::vector<uint8_t> data;
                if (count > 4096u || !readChain(first, count * 512u, data))
                    return false;
                out.clear();
                for (uint32_t i = 0; i < count; ++i)
                {
                    const uint8_t *e = data.data() + i * 512u;
                    CardEntry entry;
                    entry.mode = static_cast<uint16_t>(e[0] | (e[1] << 8));
                    entry.length = u32At(e + 4);
                    entry.cluster = u32At(e + 0x10);
                    const char *name = reinterpret_cast<const char *>(e + 0x40);
                    entry.name.assign(name, strnlen(name, 32));
                    out.push_back(std::move(entry));
                }
                return true;
            }

            bool rootEntries(std::vector<CardEntry> &out) const
            {
                std::vector<CardEntry> self;
                if (!entries(m_root, 1u, self) || self.empty())
                    return false;
                return entries(m_root, self[0].length, out);
            }

        private:
            const uint8_t *m_raw = nullptr;
            size_t m_size = 0;
            uint32_t m_rawPage = 528u;
            uint32_t m_pageLength = 512u;
            uint32_t m_pagesPerCluster = 2u;
            uint32_t m_clusterSize = 1024u;
            uint32_t m_allocOffset = 0u;
            uint32_t m_root = 0u;
            std::vector<uint32_t> m_ifc;
        };

        bool safeCardName(const std::string &name)
        {
            return !name.empty() && name != "." && name != ".." && name.find('/') == std::string::npos &&
                   name.find('\\') == std::string::npos;
        }

        std::string nameAt(const uint8_t *text, size_t room)
        {
            const char *name = reinterpret_cast<const char *>(text);
            return std::string(name, strnlen(name, room));
        }

        // No file of a save, and no save unpacked, is larger than a card.
        constexpr size_t kMostSaveBytes = 64u * 1024u * 1024u;
        constexpr uint32_t kMostSaveFiles = 4096u;

        // ---- a card image's saves ---------------------------------------------

        bool cardRoot(const std::vector<uint8_t> &image, CardImage &card, std::vector<CardEntry> &root, std::string &error)
        {
            if (!card.open(image, error))
                return false;
            if (card.rootEntries(root))
                return true;
            error = "the card's root directory cannot be read";
            return false;
        }

        bool isSaveFolder(const CardEntry &entry)
        {
            return (entry.mode & kModeExists) && (entry.mode & kModeDir) && safeCardName(entry.name);
        }

        bool readFromCard(const std::vector<uint8_t> &image, const std::string &saveDir, CardSave &save, std::string &error)
        {
            CardImage card;
            std::vector<CardEntry> root;
            if (!cardRoot(image, card, root, error))
                return false;
            const auto dir = std::find_if(root.begin(), root.end(), [&](const CardEntry &entry)
                                          { return isSaveFolder(entry) && entry.name == saveDir; });
            if (dir == root.end())
            {
                error = "no " + saveDir + " save on this card";
                return false;
            }
            std::vector<CardEntry> files;
            if (!card.entries(dir->cluster, dir->length, files))
            {
                error = "the save's directory cannot be read";
                return false;
            }
            save = {};
            save.name = saveDir;
            for (const CardEntry &file : files)
            {
                if (!(file.mode & kModeExists) || !(file.mode & kModeFile) || !safeCardName(file.name))
                    continue;
                std::vector<uint8_t> bytes;
                if (!card.readChain(file.cluster, file.length, bytes))
                {
                    error = "cannot read " + file.name + " from the card";
                    return false;
                }
                save.files.emplace_back(file.name, std::move(bytes));
            }
            return true;
        }

        // ---- single-save files -------------------------------------------------
        // One save folder each, as the programs that move saves between a
        // console's card and a computer write them. Each reader gives the
        // folder's name and its files; a file that is not whole is refused.

        // EMS adapter (.psu): the card's own 512-byte directory entries, as
        // they are on a card: the folder's (its length the count of the
        // entries below it), "." and "..", then for each file its entry and
        // its bytes, filled with zeros to a 1024-byte cluster. No magic: told
        // by the three leading entries.
        constexpr size_t kPsuEntry = 512u;
        constexpr size_t kPsuCluster = 1024u;

        bool isPsu(const std::vector<uint8_t> &file)
        {
            if (file.size() < 3u * kPsuEntry)
                return false;
            const uint16_t mode = static_cast<uint16_t>(file[0] | (file[1] << 8));
            return (mode & kModeDir) && (mode & kModeExists) && nameAt(file.data() + kPsuEntry + 0x40u, 32u) == "." &&
                   nameAt(file.data() + 2u * kPsuEntry + 0x40u, 32u) == "..";
        }

        bool readPsu(const std::vector<uint8_t> &file, CardSave &save, std::string &error)
        {
            save = {};
            save.name = nameAt(file.data() + 0x40u, 32u);
            const uint32_t entries = u32At(file.data() + 4u);
            if (entries < 2u || entries - 2u > kMostSaveFiles)
            {
                error = "the .psu file's directory cannot be read";
                return false;
            }
            size_t at = 3u * kPsuEntry;
            for (uint32_t i = 0; i < entries - 2u; ++i)
            {
                if (file.size() - at < kPsuEntry)
                {
                    error = "the .psu file is cut short";
                    return false;
                }
                const uint8_t *entry = file.data() + at;
                const uint16_t mode = static_cast<uint16_t>(entry[0] | (entry[1] << 8));
                const uint32_t length = u32At(entry + 4u);
                const std::string name = nameAt(entry + 0x40u, 32u);
                at += kPsuEntry;
                if (length > file.size() - at)
                {
                    error = "the .psu file is cut short";
                    return false;
                }
                if ((mode & kModeFile) && safeCardName(name))
                    save.files.emplace_back(name, std::vector<uint8_t>(file.begin() + static_cast<std::ptrdiff_t>(at),
                                                                       file.begin() + static_cast<std::ptrdiff_t>(at + length)));
                // (the last file's fill may be missing: some writers leave it out)
                at = std::min(file.size(), at + (length + kPsuCluster - 1u) / kPsuCluster * kPsuCluster);
            }
            return true;
        }

        // LZARI (Haruhiko Okumura, 1989: LZSS with a 4096-byte window and
        // matches of 3 to 60 bytes, its literals, lengths and positions
        // arithmetic-coded with an adaptive model): the stream MAX Drive
        // packs a save with. This is the decoder alone, for `size` bytes
        // out; the stream carries no length of its own here.
        class Lzari
        {
        public:
            Lzari(const uint8_t *in, size_t inSize) : m_in(in), m_inSize(inSize) {}

            bool decode(size_t size, std::vector<uint8_t> &out)
            {
                out.clear();
                out.reserve(size);
                for (int i = 0; i < kCodeBits + 2; ++i)
                    m_value = 2u * m_value + bit();
                startModel();
                std::array<uint8_t, kWindow> window;
                window.fill(' ');
                uint32_t r = kWindow - kLongest;
                while (out.size() < size)
                {
                    // (a stream that ends early would decode zeros for ever)
                    if (m_pastEnd > 64u)
                        return false;
                    const uint32_t c = decodeSymbol();
                    if (c < 256u)
                    {
                        out.push_back(static_cast<uint8_t>(c));
                        window[r] = static_cast<uint8_t>(c);
                        r = (r + 1u) & (kWindow - 1u);
                        continue;
                    }
                    const uint32_t from = (r - decodePosition() - 1u) & (kWindow - 1u);
                    const uint32_t count = c - 255u + kThreshold;
                    for (uint32_t k = 0; k < count && out.size() < size; ++k)
                    {
                        const uint8_t byte = window[(from + k) & (kWindow - 1u)];
                        out.push_back(byte);
                        window[r] = byte;
                        r = (r + 1u) & (kWindow - 1u);
                    }
                }
                return true;
            }

        private:
            static constexpr uint32_t kWindow = 4096u, kLongest = 60u, kThreshold = 2u;
            static constexpr int kCodeBits = 15;
            static constexpr uint64_t kQ1 = 1u << kCodeBits, kQ2 = 2u * kQ1, kQ3 = 3u * kQ1, kQ4 = 4u * kQ1;
            static constexpr uint32_t kMostCum = kQ1 - 1u;
            static constexpr uint32_t kSymbols = 256u - kThreshold + kLongest; // literals, then the match lengths

            uint32_t bit()
            {
                if ((m_mask >>= 1) == 0u)
                {
                    if (m_at < m_inSize)
                        m_byte = m_in[m_at++];
                    else
                    {
                        m_byte = 0u;
                        ++m_pastEnd;
                    }
                    m_mask = 128u;
                }
                return (m_byte & m_mask) ? 1u : 0u;
            }

            void startModel()
            {
                m_symCum[kSymbols] = 0u;
                for (uint32_t sym = kSymbols; sym >= 1u; --sym)
                {
                    m_symToChar[sym] = sym - 1u;
                    m_symFreq[sym] = 1u;
                    m_symCum[sym - 1u] = m_symCum[sym] + m_symFreq[sym];
                }
                m_symFreq[0] = 0u; // (never equal to the next: the search below stops there)
                m_positionCum[kWindow] = 0u;
                for (uint32_t i = kWindow; i >= 1u; --i)
                    m_positionCum[i - 1u] = m_positionCum[i] + 10000u / (i + 200u);
            }

            void updateModel(uint32_t sym)
            {
                if (m_symCum[0] >= kMostCum)
                {
                    uint32_t c = 0u;
                    for (uint32_t i = kSymbols; i > 0u; --i)
                    {
                        m_symCum[i] = c;
                        c += (m_symFreq[i] = (m_symFreq[i] + 1u) >> 1);
                    }
                    m_symCum[0] = c;
                }
                uint32_t i = sym;
                while (m_symFreq[i] == m_symFreq[i - 1u])
                    --i;
                if (i < sym)
                    std::swap(m_symToChar[i], m_symToChar[sym]);
                ++m_symFreq[i];
                while (i-- > 0u)
                    ++m_symCum[i];
            }

            // The code's range narrowed to [low, high) of `total`, and the
            // bits it then shares shifted out.
            void narrow(uint64_t range, uint32_t cumHigh, uint32_t cumLow, uint32_t total)
            {
                m_high = m_low + range * cumHigh / total;
                m_low += range * cumLow / total;
                for (;;)
                {
                    if (m_low >= kQ2)
                    {
                        m_value -= kQ2;
                        m_low -= kQ2;
                        m_high -= kQ2;
                    }
                    else if (m_low >= kQ1 && m_high <= kQ3)
                    {
                        m_value -= kQ1;
                        m_low -= kQ1;
                        m_high -= kQ1;
                    }
                    else if (m_high > kQ2)
                        break;
                    m_low += m_low;
                    m_high += m_high;
                    m_value = 2u * m_value + bit();
                }
            }

            uint32_t decodeSymbol()
            {
                const uint64_t range = m_high - m_low;
                const uint64_t x = ((m_value - m_low + 1u) * m_symCum[0] - 1u) / range;
                // The symbol whose share of the counts holds x: cum[i - 1] > x >= cum[i].
                uint32_t i = 1u, j = kSymbols;
                while (i < j)
                {
                    const uint32_t k = (i + j) / 2u;
                    if (m_symCum[k] > x)
                        i = k + 1u;
                    else
                        j = k;
                }
                narrow(range, m_symCum[i - 1u], m_symCum[i], m_symCum[0]);
                const uint32_t c = m_symToChar[i];
                updateModel(i);
                return c;
            }

            uint32_t decodePosition()
            {
                const uint64_t range = m_high - m_low;
                const uint64_t x = ((m_value - m_low + 1u) * m_positionCum[0] - 1u) / range;
                uint32_t i = 1u, j = kWindow;
                while (i < j)
                {
                    const uint32_t k = (i + j) / 2u;
                    if (m_positionCum[k] > x)
                        i = k + 1u;
                    else
                        j = k;
                }
                const uint32_t position = i - 1u;
                narrow(range, m_positionCum[position], m_positionCum[position + 1u], m_positionCum[0]);
                return position;
            }

            const uint8_t *m_in;
            size_t m_inSize;
            size_t m_at = 0;
            uint32_t m_byte = 0u, m_mask = 0u, m_pastEnd = 0u;
            uint64_t m_low = 0u, m_high = kQ4, m_value = 0u;
            std::array<uint32_t, kSymbols + 1u> m_symToChar{}, m_symFreq{}, m_symCum{};
            std::array<uint32_t, kWindow + 1u> m_positionCum{};
        };

        // MAX Drive (.max): "Ps2PowerSave", a CRC, the folder's name (32
        // bytes), the title (32), the packed length (with the next word's
        // four bytes), the count of files and the unpacked length; then the
        // LZARI stream of, for each file, its length, its name (32 bytes) and
        // its bytes, the next file's place rounded up to 16 bytes less 8.
        constexpr char kMaxMagic[] = "Ps2PowerSave";
        constexpr size_t kMaxHeader = 0x5Cu;

        bool isMax(const std::vector<uint8_t> &file)
        {
            return file.size() >= kMaxHeader && std::memcmp(file.data(), kMaxMagic, sizeof(kMaxMagic) - 1) == 0;
        }

        bool readMax(const std::vector<uint8_t> &file, CardSave &save, std::string &error)
        {
            save = {};
            save.name = nameAt(file.data() + 0x10u, 32u);
            const uint32_t files = u32At(file.data() + 0x54u);
            const uint32_t size = u32At(file.data() + 0x58u);
            std::vector<uint8_t> data;
            if (files > kMostSaveFiles || size > kMostSaveBytes ||
                !Lzari(file.data() + kMaxHeader, file.size() - kMaxHeader).decode(size, data))
            {
                error = "the .max file cannot be unpacked";
                return false;
            }
            size_t at = 0;
            for (uint32_t i = 0; i < files; ++i)
            {
                if (data.size() - at < 36u)
                {
                    error = "the .max file is cut short";
                    return false;
                }
                const uint32_t length = u32At(data.data() + at);
                const std::string name = nameAt(data.data() + at + 4u, 32u);
                at += 36u;
                if (length > data.size() - at)
                {
                    error = "the .max file is cut short";
                    return false;
                }
                if (safeCardName(name))
                    save.files.emplace_back(name, std::vector<uint8_t>(data.begin() + static_cast<std::ptrdiff_t>(at),
                                                                       data.begin() + static_cast<std::ptrdiff_t>(at + length)));
                at = std::min(data.size(), (at + length + 8u + 15u) / 16u * 16u - 8u);
            }
            return true;
        }

        // CodeBreaker (.cbs): "CFU\0", a word, the header's length, the
        // unpacked and packed lengths, the folder's name (32 bytes) and the
        // rest of the header (dates, mode, title); then the body, RC4 with
        // CodeBreaker's own starting permutation over a zlib stream of, for
        // each file, a 64-byte header (two dates, its length, its mode, eight
        // bytes, its name in 32) and its bytes.
        constexpr char kCbsMagic[] = "CFU";
        constexpr size_t kCbsLeastHeader = 92u + 32u;
        constexpr uint8_t kCbsPermutation[256] = {
            0x5f, 0x1f, 0x85, 0x6f, 0x31, 0xaa, 0x3b, 0x18, 0x21, 0xb9, 0xce, 0x1c, 0x07, 0x4c, 0x9c, 0xb4, 0x81, 0xb8, 0xef, 0x98,
            0x59, 0xae, 0xf9, 0x26, 0xe3, 0x80, 0xa3, 0x29, 0x2d, 0x73, 0x51, 0x62, 0x7c, 0x64, 0x46, 0xf4, 0x34, 0x1a, 0xf6, 0xe1,
            0xba, 0x3a, 0x0d, 0x82, 0x79, 0x0a, 0x5c, 0x16, 0x71, 0x49, 0x8e, 0xac, 0x8c, 0x9f, 0x35, 0x19, 0x45, 0x94, 0x3f, 0x56,
            0x0c, 0x91, 0x00, 0x0b, 0xd7, 0xb0, 0xdd, 0x39, 0x66, 0xa1, 0x76, 0x52, 0x13, 0x57, 0xf3, 0xbb, 0x4e, 0xe5, 0xdc, 0xf0,
            0x65, 0x84, 0xb2, 0xd6, 0xdf, 0x15, 0x3c, 0x63, 0x1d, 0x89, 0x14, 0xbd, 0xd2, 0x36, 0xfe, 0xb1, 0xca, 0x8b, 0xa4, 0xc6,
            0x9e, 0x67, 0x47, 0x37, 0x42, 0x6d, 0x6a, 0x03, 0x92, 0x70, 0x05, 0x7d, 0x96, 0x2f, 0x40, 0x90, 0xc4, 0xf1, 0x3e, 0x3d,
            0x01, 0xf7, 0x68, 0x1e, 0xc3, 0xfc, 0x72, 0xb5, 0x54, 0xcf, 0xe7, 0x41, 0xe4, 0x4d, 0x83, 0x55, 0x12, 0x22, 0x09, 0x78,
            0xfa, 0xde, 0xa7, 0x06, 0x08, 0x23, 0xbf, 0x0f, 0xcc, 0xc1, 0x97, 0x61, 0xc5, 0x4a, 0xe6, 0xa0, 0x11, 0xc2, 0xea, 0x74,
            0x02, 0x87, 0xd5, 0xd1, 0x9d, 0xb7, 0x7e, 0x38, 0x60, 0x53, 0x95, 0x8d, 0x25, 0x77, 0x10, 0x5e, 0x9b, 0x7f, 0xd8, 0x6e,
            0xda, 0xa2, 0x2e, 0x20, 0x4f, 0xcd, 0x8f, 0xcb, 0xbe, 0x5a, 0xe0, 0xed, 0x2c, 0x9a, 0xd4, 0xe2, 0xaf, 0xd0, 0xa9, 0xe8,
            0xad, 0x7a, 0xbc, 0xa8, 0xf2, 0xee, 0xeb, 0xf5, 0xa6, 0x99, 0x28, 0x24, 0x6c, 0x2b, 0x75, 0x5d, 0xf8, 0xd3, 0x86, 0x17,
            0xfb, 0xc0, 0x7b, 0xb3, 0x58, 0xdb, 0xc7, 0x4b, 0xff, 0x04, 0x50, 0xe9, 0x88, 0x69, 0xc9, 0x2a, 0xab, 0xfd, 0x5b, 0x1b,
            0x8a, 0xd9, 0xec, 0x27, 0x44, 0x0e, 0x33, 0xc8, 0x6b, 0x93, 0x32, 0x48, 0xb6, 0x30, 0x43, 0xa5};

        bool isCbs(const std::vector<uint8_t> &file)
        {
            return file.size() >= kCbsLeastHeader && std::memcmp(file.data(), kCbsMagic, sizeof(kCbsMagic)) == 0;
        }

        // A zlib stream's bytes, kMostSaveBytes at most.
        bool inflate(const std::vector<uint8_t> &packed, std::vector<uint8_t> &out)
        {
            mz_stream stream{};
            if (mz_inflateInit(&stream) != MZ_OK)
                return false;
            stream.next_in = packed.data();
            stream.avail_in = static_cast<unsigned int>(packed.size());
            std::vector<uint8_t> chunk(64u * 1024u);
            int status = MZ_OK;
            while (status == MZ_OK && out.size() <= kMostSaveBytes)
            {
                stream.next_out = chunk.data();
                stream.avail_out = static_cast<unsigned int>(chunk.size());
                status = mz_inflate(&stream, MZ_NO_FLUSH);
                out.insert(out.end(), chunk.begin(), chunk.end() - stream.avail_out);
            }
            mz_inflateEnd(&stream);
            return status == MZ_STREAM_END;
        }

        bool readCbs(const std::vector<uint8_t> &file, CardSave &save, std::string &error)
        {
            save = {};
            save.name = nameAt(file.data() + 20u, 32u);
            const size_t header = u32At(file.data() + 8u);
            if (header < kCbsLeastHeader || header > file.size())
            {
                error = "the .cbs file's header cannot be read";
                return false;
            }
            // (the packed length is the body's in some files and the whole file's in others: the body is what is there)
            std::vector<uint8_t> body(file.begin() + static_cast<std::ptrdiff_t>(header), file.end());
            std::array<uint8_t, 256> s;
            std::copy(std::begin(kCbsPermutation), std::end(kCbsPermutation), s.begin());
            uint8_t i = 0u, j = 0u;
            for (uint8_t &byte : body)
            {
                i = static_cast<uint8_t>(i + 1u);
                j = static_cast<uint8_t>(j + s[i]);
                std::swap(s[i], s[j]);
                byte ^= s[static_cast<uint8_t>(s[i] + s[j])];
            }
            std::vector<uint8_t> data;
            if (!inflate(body, data))
            {
                error = "the .cbs file cannot be unpacked";
                return false;
            }
            for (size_t at = 0; at < data.size();)
            {
                if (data.size() - at < 64u)
                {
                    error = "the .cbs file is cut short";
                    return false;
                }
                const uint32_t length = u32At(data.data() + at + 16u);
                const uint16_t mode = static_cast<uint16_t>(data[at + 20u] | (data[at + 21u] << 8));
                const std::string name = nameAt(data.data() + at + 32u, 32u);
                at += 64u;
                if (length > data.size() - at || save.files.size() >= kMostSaveFiles)
                {
                    error = "the .cbs file is cut short";
                    return false;
                }
                if ((mode & kModeFile) && safeCardName(name))
                    save.files.emplace_back(name, std::vector<uint8_t>(data.begin() + static_cast<std::ptrdiff_t>(at),
                                                                       data.begin() + static_cast<std::ptrdiff_t>(at + length)));
                at += length;
            }
            return true;
        }

        enum class Kind
        {
            Card,
            Psu,
            Max,
            Cbs,
            Unknown,
        };

        Kind kindOf(const std::vector<uint8_t> &file)
        {
            if (file.size() >= sizeof(kCardMagic) - 1 && std::memcmp(file.data(), kCardMagic, sizeof(kCardMagic) - 1) == 0)
                return Kind::Card;
            return isMax(file) ? Kind::Max : isCbs(file) ? Kind::Cbs : isPsu(file) ? Kind::Psu : Kind::Unknown;
        }

        constexpr const char *kNotASaveFile = "not a PS2 card or save (.ps2, .psu, .max, .cbs)";

        // A single-save file's one save.
        bool readSingle(Kind kind, const std::vector<uint8_t> &file, CardSave &save, std::string &error)
        {
            const bool read = kind == Kind::Psu ? readPsu(file, save, error) : kind == Kind::Max ? readMax(file, save, error)
                                                                                                 : readCbs(file, save, error);
            if (read && !safeCardName(save.name))
            {
                error = "the file names no save folder";
                return false;
            }
            return read;
        }

        bool readWholeFile(const std::filesystem::path &file, std::vector<uint8_t> &bytes, std::string &error)
        {
            std::error_code ec;
            const std::uintmax_t size = std::filesystem::file_size(file, ec);
            std::ifstream in(file, std::ios::binary);
            if (ec || !in)
            {
                error = "cannot open the file";
                return false;
            }
            // (a 64 MB card with its spare bytes is the largest there is)
            if (size > 2u * kMostSaveBytes)
            {
                error = kNotASaveFile;
                return false;
            }
            bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            return true;
        }

        bool fail(std::string *error, const std::string &text)
        {
            if (error)
                *error = text;
            return false;
        }

        // The save's files written to slotFolder/<its name>: beside the
        // target first, then swapped in.
        bool storeSaveFolder(const CardSave &save, const std::filesystem::path &slotFolder, bool overwrite, std::string *error)
        {
            const std::filesystem::path target = slotFolder / save.name;
            std::error_code ec;
            if (std::filesystem::exists(target, ec) && !overwrite)
                return fail(error, "slot already has a " + save.name + " save");
            const std::filesystem::path staging = slotFolder / (save.name + ".import");
            std::filesystem::remove_all(staging, ec);
            std::filesystem::create_directories(staging, ec);
            if (ec)
                return fail(error, "cannot create " + staging.string());
            for (const auto &[name, bytes] : save.files)
            {
                std::ofstream out(staging / name, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                if (!out.good())
                {
                    std::filesystem::remove_all(staging, ec);
                    return fail(error, "cannot write " + (staging / name).string());
                }
            }
            std::filesystem::remove_all(target, ec);
            std::filesystem::rename(staging, target, ec);
            return ec ? fail(error, "cannot move the save into place: " + ec.message()) : true;
        }
    }

    bool readCardSave(const std::vector<uint8_t> &file, const std::string &saveDir, CardSave &save, std::string *error)
    {
        std::string message;
        const Kind kind = kindOf(file);
        if (kind == Kind::Unknown)
            return fail(error, kNotASaveFile);
        if (kind == Kind::Card)
        {
            if (!readFromCard(file, saveDir, save, message))
                return fail(error, message);
        }
        else
        {
            if (!readSingle(kind, file, save, message))
                return fail(error, message);
            if (save.name != saveDir)
                return fail(error, "the file's save is " + save.name + ", not " + saveDir);
        }
        return save.files.empty() ? fail(error, "the " + saveDir + " save in this file is empty") : true;
    }

    bool readCardSave(const std::filesystem::path &file, const std::string &saveDir, CardSave &save, std::string *error)
    {
        std::vector<uint8_t> bytes;
        std::string message;
        if (!readWholeFile(file, bytes, message))
            return fail(error, message);
        return readCardSave(bytes, saveDir, save, error);
    }

    std::vector<std::string> cardSaveNames(const std::vector<uint8_t> &file)
    {
        std::vector<std::string> names;
        std::string error;
        const Kind kind = kindOf(file);
        if (kind == Kind::Card)
        {
            CardImage card;
            std::vector<CardEntry> root;
            if (cardRoot(file, card, root, error))
                for (const CardEntry &entry : root)
                    if (isSaveFolder(entry))
                        names.push_back(entry.name);
        }
        else if (CardSave save; kind != Kind::Unknown && readSingle(kind, file, save, error))
            names.push_back(save.name);
        return names;
    }

    bool importCardSave(const std::filesystem::path &cardImage, const std::string &saveDir,
                        const std::filesystem::path &slotFolder, bool overwrite, std::string *error)
    {
        CardSave save;
        return readCardSave(cardImage, saveDir, save, error) && storeSaveFolder(save, slotFolder, overwrite, error);
    }

    bool importCardSaveToFile(const std::vector<uint8_t> &cardImage, const std::string &saveDir,
                              const std::filesystem::path &file, bool overwrite, std::string *error,
                              const std::string &dataFile)
    {
        CardSave save;
        if (!readCardSave(cardImage, saveDir, save, error))
            return false;
        const std::string name = dataFile.empty() ? saveDir : dataFile;
        const auto data = std::find_if(save.files.begin(), save.files.end(), [&](const auto &entry)
                                       { return entry.first == name; });
        if (data == save.files.end())
            return fail(error, "the " + saveDir + " save in this file has no " + name + " file");
        std::error_code ec;
        if (std::filesystem::exists(file, ec) && !overwrite)
            return fail(error, file.string() + " already exists");
        return zx::saves::writeFileAtomic(file, data->second.data(), data->second.size(), error);
    }

    bool importCardSaveToFile(const std::filesystem::path &cardImage, const std::string &saveDir,
                              const std::filesystem::path &file, bool overwrite, std::string *error,
                              const std::string &dataFile)
    {
        std::vector<uint8_t> bytes;
        std::string message;
        if (!readWholeFile(cardImage, bytes, message))
            return fail(error, message);
        return importCardSaveToFile(bytes, saveDir, file, overwrite, error, dataFile);
    }

    std::vector<std::string> importCardFolders(const std::vector<uint8_t> &cardImage, const std::vector<std::string> &folders,
                                               const std::filesystem::path &cardFolder, bool overwrite, std::string *error)
    {
        std::vector<std::string> copied;
        for (const std::string &folder : folders)
        {
            CardSave save;
            if (!readCardSave(cardImage, folder, save)) // (a folder the file has not got)
                continue;
            std::error_code ec;
            std::filesystem::create_directories(cardFolder, ec);
            std::string why;
            if (storeSaveFolder(save, cardFolder, overwrite, &why))
                copied.push_back(folder);
            else if (error)
                *error += (error->empty() ? "" : "; ") + folder + ": " + why;
        }
        return copied;
    }

    std::vector<std::string> importCardFolders(const std::filesystem::path &cardImage, const std::vector<std::string> &folders,
                                               const std::filesystem::path &cardFolder, bool overwrite, std::string *error)
    {
        std::vector<uint8_t> bytes;
        std::string message;
        if (!readWholeFile(cardImage, bytes, message))
            return {};
        return importCardFolders(bytes, folders, cardFolder, overwrite, error);
    }

    std::vector<std::filesystem::path> findPcsx2CardsWithSave(const std::string &saveDir, const GetEnv &getEnv)
    {
        std::vector<std::filesystem::path> folders;
        const std::string home = envString(getEnv, "HOME");
#if defined(__APPLE__)
        if (!home.empty())
            folders.push_back(std::filesystem::path(home) / "Library" / "Application Support" / "PCSX2" / "memcards");
#elif defined(_WIN32)
        if (const std::string profile = envString(getEnv, "USERPROFILE"); !profile.empty())
            folders.push_back(std::filesystem::path(profile) / "Documents" / "PCSX2" / "memcards");
#else
        const std::string xdg = envString(getEnv, "XDG_CONFIG_HOME");
        folders.push_back((xdg.empty() ? std::filesystem::path(home) / ".config" : std::filesystem::path(xdg)) / "PCSX2" / "memcards");
#endif
        std::vector<std::filesystem::path> cards;
        for (const auto &folder : folders)
        {
            std::error_code ec;
            for (const auto &entry : std::filesystem::directory_iterator(folder, ec))
            {
                if (lower(entry.path().extension().string()) != ".ps2" || !entry.is_regular_file(ec))
                    continue;
                CardSave save;
                if (readCardSave(entry.path(), saveDir, save))
                    cards.push_back(entry.path());
            }
        }
        std::sort(cards.begin(), cards.end());
        return cards;
    }

}
