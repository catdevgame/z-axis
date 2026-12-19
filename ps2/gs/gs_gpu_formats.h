#pragma once

// Replacement pictures on a GPU that samples no block formats, and the
// developer switch that makes any GPU behave as one.
//
// The Xbox pictures are BC2 and a texture pack's DDS pictures BC1, BC2, BC3
// or BC7 (runtime/texture_replace.h). Desktop GPUs, Apple's and Qualcomm's
// sample them; ARM's Mali samples none (its compressed formats are ETC2 and
// ASTC). There a block picture is decoded when it is uploaded
// (texture_dds::asRgba8, bcdec: the texels Direct3D specifies) and drawn
// as RGBA8:
//   - the same picture: RGBA8 holds every decoded texel exactly. A 16-bit
//     format (half the memory) does not hold BC's interpolated colours, and
//     ETC2 or ASTC would need an encoder (seconds a picture, and another
//     picture).
//   - memory on the GPU: 4 bytes a texel against BC2, BC3 and BC7's 1 and
//     BC1's half: 4 and 8 times, what the same pack costs as PNG pictures
//     on any device. The picture kept in memory stays compressed; the
//     decoded copy lives from the upload's making to its copy pass.
//   - time: the decode, on the GS worker at the picture's first draw, under
//     the same bytes-per-frame budgets as every upload (counted decoded, so
//     a quarter or an eighth of the texels a frame).
//
// ZX_GPU_BARE=1 (docs/GPU_BACKEND.md) is that device on any GPU, for
// checks where no Mali is at hand: no block format sampled, and a Vulkan
// device made without shaderClipDistance (ps2_host::createGpuDevice: the
// SPIR-V shaders' GS_PLAIN_VARYINGS copies). Metal and Direct3D 12 have
// no such copies: there the switch decodes the pictures only.

#include "runtime/texture_replace.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace zx::gs_gpu
{
    // A block format's place in a device's table of the block formats it
    // samples (BC1, BC2, BC3, BC7).
    constexpr uint32_t kBlockFormats = 4;
    constexpr uint32_t blockFormatSlot(texture_replace::Format format)
    {
        switch (format)
        {
        case texture_replace::Format::BC1: return 0;
        case texture_replace::Format::BC2: return 1;
        case texture_replace::Format::BC3: return 2;
        default: return 3; // BC7
        }
    }

    // The format a picture is uploaded in on a device that samples the
    // block formats `sampled` says: its own, or RGBA8 for a block format the
    // device does not sample.
    inline texture_replace::Format uploadFormat(texture_replace::Format format, const bool sampled[kBlockFormats])
    {
        if (texture_replace::isBlockFormat(format) && !sampled[blockFormatSlot(format)])
            return texture_replace::Format::RGBA8;
        return format;
    }

    // The bytes of a picture's levels as uploaded there (what it holds on
    // the GPU, and what an upload counts against a frame's budget).
    inline size_t uploadBytes(const texture_replace::Picture &picture, const bool sampled[kBlockFormats])
    {
        texture_replace::Picture shape; // the levels as uploaded (no texels)
        shape.width = picture.width;
        shape.height = picture.height;
        shape.mips = picture.mips;
        shape.format = uploadFormat(picture.format, sampled);
        return shape.levelOffset(shape.mips);
    }

    // The block formats a device does not sample, for its log line ("BC1,
    // BC2, BC3 and BC7"); "" when it samples them all.
    inline std::string missingBlockFormats(const bool sampled[kBlockFormats])
    {
        static constexpr const char *kNames[kBlockFormats] = {"BC1", "BC2", "BC3", "BC7"};
        uint32_t missing = 0, left = 0;
        for (uint32_t i = 0; i < kBlockFormats; ++i)
            missing += sampled[i] ? 0u : 1u;
        std::string out;
        left = missing;
        for (uint32_t i = 0; i < kBlockFormats; ++i)
        {
            if (sampled[i])
                continue;
            if (!out.empty())
                out += left == 1u ? " and " : ", ";
            out += kNames[i];
            --left;
        }
        return out;
    }

    // ZX_GPU_BARE's value asks for the bare device ("", "0": no).
    constexpr bool bareGpuValue(const char *value) { return value && value[0] && value[0] != '0'; }
    // The process asked for it (the process's switch: read from the
    // environment, on Android from files/zx-env.txt).
    inline bool bareGpuAsked() { return bareGpuValue(std::getenv("ZX_GPU_BARE")); }
}
