#pragma once

//////////////////////////////////////////////////////////////////////////////////////////
// The SSE intrinsics (up to SSE4.2) wherever this is built: the real ones on x86, sse2neon's
// NEON versions of them on ARM. AVX and the SHA extensions are x86 only; code using those goes
// in #ifdef ZSIMD_X86, beside a plain version.
//////////////////////////////////////////////////////////////////////////////////////////
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
    #define ZSIMD_X86
    #include <immintrin.h>
    #ifdef _MSC_VER
        #include <intrin.h>
    #endif
#else
    #include "../external/sse2neon/sse2neon.h"
#endif
