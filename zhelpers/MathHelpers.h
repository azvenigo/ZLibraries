//////////////////////////////////////////////////////////////////////////////////////////////////
// MathHelpers: arithmetic utilities the standard library doesn't cover.
//
// Max/Min take any number of arguments, all of the same type.
//
// The alignment pair rounds an offset down to, or up to, a multiple of a boundary, for sector-aligned
// unbuffered I/O (see ZFileLocal) and SIMD-friendly buffer sizes. Both assume alignment is a positive power
// of two and do not check it.
//////////////////////////////////////////////////////////////////////////////////////////////////
#pragma once

namespace MH
{
    // Variadic MAX
    template<typename T>
    T Max(T arg) { return arg; }

    template<typename T, typename... Args>
    T Max(T first, Args... args)
    {
        T maxRest = Max(args...);
        return first > maxRest ? first : maxRest;
    }

    // Variadic MIN
    template<typename T>
    T Min(T arg) { return arg; }

    template<typename T, typename... Args>
    T Min(T first, Args... args)
    {
        T minRest = Min(args...);
        return first < minRest ? first : minRest;
    }


    // Largest multiple of alignment at or below offset
    template<typename T>
    T aligned_floor(T offset, T alignment)
    {
        return (offset / alignment) * alignment;
    }

    // Smallest multiple of alignment at or above offset. Watch for overflow near the top of T's
    // range - the (offset + alignment - 1) can wrap.
    template<typename T>
    T  aligned_next(T offset, T alignment)
    {
        return ((offset + alignment - 1) / alignment) * alignment;
    }


};