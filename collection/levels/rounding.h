#pragma once

// Every product and every sum of the map converter is rounded on its own, as
// the tooling's Python converters compute: a*b+c made into one fused
// multiply-add keeps the product's lost bits, and a face normal's zero comes
// out as 1e-17 (seven of WOODWARD's: 84 bytes more in its .GEO). The app's
// build says so with a flag (ps2/CMakeLists.txt ZX_FP_NO_CONTRACT); here the
// sources say it themselves, for a build of them without it. The first
// include of every .cpp in this folder, before the headers' inline code;
// never of a header, whose other includers it would change.
//
// GCC has no such pragma: it needs the flag. -ffp-contract=fast overrides the
// pragma in clang; tools/modding/level_parity_test.py shows what that does.
#if defined(__FAST_MATH__)
#error "collection/levels: not with -ffast-math (its files are the Python converters' byte for byte)"
#endif
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif
