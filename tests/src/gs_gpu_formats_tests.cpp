#include "MiniTest.h"
#include "gs/gs_gpu_formats.h"
#include "runtime/texture_dds.h"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

// Replacement pictures on a GPU that samples no block formats
// (gs/gs_gpu_formats.h): what is uploaded there, what it costs, and that the
// decoded picture is the block picture texel for texel.

namespace
{
    namespace gg = zx::gs_gpu;
    namespace tr = zx::texture_replace;
    namespace dds = zx::texture_dds;

    const bool kAll[gg::kBlockFormats] = {true, true, true, true};
    const bool kNone[gg::kBlockFormats] = {false, false, false, false};

    // A picture of `format` with every level down to 1 x 1, its blocks all `block`.
    tr::PicturePtr picture(tr::Format format, uint32_t size, const std::vector<uint8_t> &block)
    {
        auto p = std::make_shared<tr::Picture>();
        p->width = p->height = size;
        p->format = format;
        p->mips = 1;
        while ((size >> p->mips) >= 1u)
            ++p->mips;
        const size_t bytes = p->levelOffset(p->mips);
        p->data.resize(bytes);
        for (size_t at = 0; at + block.size() <= bytes; at += block.size())
            std::memcpy(p->data.data() + at, block.data(), block.size());
        return p;
    }

    uint32_t texel(const tr::Picture &p, uint32_t level, uint32_t x, uint32_t y)
    {
        uint32_t v;
        std::memcpy(&v, p.data.data() + p.levelOffset(level) + (static_cast<size_t>(y) * p.levelWidth(level) + x) * 4u, 4);
        return v;
    }

    // BC1's colour half: endpoints (5:6:5) and sixteen 2-bit indices.
    std::vector<uint8_t> colourBlock(uint16_t c0, uint16_t c1, uint32_t indices)
    {
        std::vector<uint8_t> b(8);
        std::memcpy(b.data(), &c0, 2);
        std::memcpy(b.data() + 2, &c1, 2);
        std::memcpy(b.data() + 4, &indices, 4);
        return b;
    }
}

void register_gs_gpu_formats_tests()
{
    MiniTest::Case("GsGpuFormats", [](TestCase &tc)
    {
        tc.Run("a block format the device does not sample is uploaded as RGBA8", [](TestCase &t)
        {
            for (tr::Format f : {tr::Format::BC1, tr::Format::BC2, tr::Format::BC3, tr::Format::BC7})
            {
                t.IsTrue(gg::uploadFormat(f, kAll) == f, "sampled: its own format");
                t.IsTrue(gg::uploadFormat(f, kNone) == tr::Format::RGBA8, "not sampled: RGBA8");
            }
            t.IsTrue(gg::uploadFormat(tr::Format::RGBA8, kNone) == tr::Format::RGBA8, "RGBA8 stays RGBA8");
            // One format alone missing (a device with BC1 to BC3 and no BC7).
            const bool noBc7[gg::kBlockFormats] = {true, true, true, false};
            t.IsTrue(gg::uploadFormat(tr::Format::BC7, noBc7) == tr::Format::RGBA8, "BC7 alone missing: decoded");
            t.IsTrue(gg::uploadFormat(tr::Format::BC2, noBc7) == tr::Format::BC2, "BC7 alone missing: BC2 kept");
            t.Equals(gg::blockFormatSlot(tr::Format::BC1), 0u, "BC1's slot");
            t.Equals(gg::blockFormatSlot(tr::Format::BC2), 1u, "BC2's slot");
            t.Equals(gg::blockFormatSlot(tr::Format::BC3), 2u, "BC3's slot");
            t.Equals(gg::blockFormatSlot(tr::Format::BC7), 3u, "BC7's slot");
        });

        tc.Run("what a decoded picture holds on the GPU: 4 times BC2, BC3 and BC7, 8 times BC1", [](TestCase &t)
        {
            const std::vector<uint8_t> zero16(16, 0), zero8(8, 0);
            // 256 x 256 with its nine levels: 256 .. 4 are whole blocks.
            const tr::PicturePtr bc2 = picture(tr::Format::BC2, 256, zero16), bc1 = picture(tr::Format::BC1, 256, zero8);
            const tr::PicturePtr bc3 = picture(tr::Format::BC3, 256, zero16), bc7 = picture(tr::Format::BC7, 256, zero16);
            t.Equals(bc2->mips, 9u, "nine levels");
            t.Equals(gg::uploadBytes(*bc2, kAll), size_t{87408}, "BC2 as it is: 87,360 of blocks and two levels of one block");
            t.Equals(gg::uploadBytes(*bc2, kAll), bc2->data.size(), "BC2 as it is: the picture's bytes");
            t.Equals(gg::uploadBytes(*bc2, kNone), size_t{349524}, "BC2 decoded: 4 bytes a texel, 349,524");
            t.Equals(gg::uploadBytes(*bc3, kNone), size_t{349524}, "BC3 decoded: the same");
            t.Equals(gg::uploadBytes(*bc7, kNone), size_t{349524}, "BC7 decoded: the same");
            t.Equals(gg::uploadBytes(*bc1, kAll), size_t{43704}, "BC1 as it is: half of BC2");
            t.Equals(gg::uploadBytes(*bc1, kNone), size_t{349524}, "BC1 decoded: the same RGBA8");
            // Level 0 alone: exactly 4 and 8 times.
            auto top = std::make_shared<tr::Picture>(*bc2);
            top->mips = 1;
            t.Equals(gg::uploadBytes(*top, kNone), 4u * gg::uploadBytes(*top, kAll), "level 0: 4 times BC2");
            top->format = tr::Format::BC1;
            t.Equals(gg::uploadBytes(*top, kNone), 8u * gg::uploadBytes(*top, kAll), "level 0: 8 times BC1");
            // What is uploaded is what asRgba8 makes.
            t.Equals(dds::asRgba8(bc2)->data.size(), gg::uploadBytes(*bc2, kNone), "the decoded picture's bytes are the upload's");
            t.Equals(dds::asRgba8(bc1)->data.size(), gg::uploadBytes(*bc1, kNone), "BC1's too");
        });

        tc.Run("the decoded picture is the block picture: BC2's alpha, BC3's alpha, the small levels", [](TestCase &t)
        {
            // BC2: sixteen 4-bit alphas (texel i: i), then colours: c0 red, c1 blue, indices 0, 1, 2, 3 across a row.
            std::vector<uint8_t> bc2Block(16, 0);
            for (uint32_t i = 0; i < 8; ++i)
                bc2Block[i] = static_cast<uint8_t>((2u * i) | ((2u * i + 1u) << 4));
            const std::vector<uint8_t> colours = colourBlock(0xF800, 0x001F, 0xE4E4E4E4u);
            std::memcpy(bc2Block.data() + 8, colours.data(), 8);
            const tr::PicturePtr bc2 = dds::asRgba8(picture(tr::Format::BC2, 8, bc2Block));
            t.IsTrue(bc2 && bc2->format == tr::Format::RGBA8 && bc2->mips == 4u && bc2->valid(), "RGBA8 with the four levels");
            t.Equals(texel(*bc2, 0, 0, 0), 0x000000FFu, "texel 0: red, alpha 0");
            t.Equals(texel(*bc2, 0, 1, 0), 0x11FF0000u, "texel 1: blue, alpha 0x11");
            t.Equals(texel(*bc2, 0, 2, 0), 0x225500AAu, "texel 2: two thirds red, alpha 0x22");
            t.Equals(texel(*bc2, 0, 3, 0), 0x33AA0055u, "texel 3: two thirds blue, alpha 0x33");
            t.Equals(texel(*bc2, 0, 3, 3), 0xFFAA0055u, "texel 15: alpha 0xFF");
            t.Equals(texel(*bc2, 0, 4, 4), 0x000000FFu, "the next block the same");
            // Levels smaller than a block keep the block's top left texels.
            t.Equals(texel(*bc2, 2, 1, 0), 0x11FF0000u, "the 2 x 2 level: the block's texel 1");
            t.Equals(texel(*bc2, 2, 1, 1), 0x55FF0000u, "the 2 x 2 level: the block's texel 5");
            t.Equals(texel(*bc2, 3, 0, 0), 0x000000FFu, "the 1 x 1 level: the block's texel 0");

            // BC3: alpha endpoints 255 and 0 (eight-alpha mode), indices 0 then 1 then 2..7 repeating; colour as above.
            std::vector<uint8_t> bc3Block(16, 0);
            bc3Block[0] = 255, bc3Block[1] = 0;
            uint64_t alphaIndices = 0;
            for (uint32_t i = 0; i < 16; ++i)
                alphaIndices |= static_cast<uint64_t>(i % 8u) << (3u * i);
            for (uint32_t i = 0; i < 6; ++i)
                bc3Block[2 + i] = static_cast<uint8_t>(alphaIndices >> (8u * i));
            std::memcpy(bc3Block.data() + 8, colours.data(), 8);
            const tr::PicturePtr bc3 = dds::asRgba8(picture(tr::Format::BC3, 4, bc3Block));
            t.Equals(texel(*bc3, 0, 0, 0) >> 24, 255u, "alpha index 0: endpoint 0");
            t.Equals(texel(*bc3, 0, 1, 0) >> 24, 0u, "alpha index 1: endpoint 1");
            t.Equals(texel(*bc3, 0, 2, 0) >> 24, 218u, "alpha index 2: 6/7 of the way to endpoint 0 (218)");
            t.Equals(texel(*bc3, 0, 3, 1) >> 24, 36u, "alpha index 7: 1/7 (36)");
            t.Equals(texel(*bc3, 0, 2, 0) & 0xFFFFFFu, 0x5500AAu, "its colour as BC1's");
        });

        tc.Run("the device's log line and the developer switch's value", [](TestCase &t)
        {
            t.Equals(gg::missingBlockFormats(kAll), std::string(), "all sampled: none missing");
            t.Equals(gg::missingBlockFormats(kNone), std::string("BC1, BC2, BC3 and BC7"), "none sampled");
            const bool noBc7[gg::kBlockFormats] = {true, true, true, false};
            t.Equals(gg::missingBlockFormats(noBc7), std::string("BC7"), "one missing");
            const bool two[gg::kBlockFormats] = {false, true, true, false};
            t.Equals(gg::missingBlockFormats(two), std::string("BC1 and BC7"), "two missing");
            t.IsFalse(gg::bareGpuValue(nullptr), "ZX_GPU_BARE unset: off");
            t.IsFalse(gg::bareGpuValue(""), "empty: off");
            t.IsFalse(gg::bareGpuValue("0"), "0: off");
            t.IsTrue(gg::bareGpuValue("1"), "1: on");
        });
    });
}
