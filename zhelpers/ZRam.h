#pragma once

// Over-aligned contiguous storage.
//
// aligned_vector<T, A> is std::vector<T> whose allocations start on an A-byte boundary. Useful for SIMD
// loads/stores and for unbuffered (FILE_FLAG_NO_BUFFERING / O_DIRECT) file I/O, where the destination
// buffer must be sector-aligned.
//
// clear() retains capacity, as std::vector does. To release memory, swap with an empty instance:
// aligned_vector<T,A>().swap(v);

#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

namespace ZRam
{

    // Forwards to std::align
    inline void* align(size_t alignment, size_t size, void*& ptr, size_t& space) noexcept
    {
        return std::align(alignment, size, ptr, space);
    }

    /**
     * Stateless allocator that over-aligns the base address of every allocation.
     * Template parameters: T element type, A alignment in bytes (power of two, >= alignof(T)).
     */
    template <typename T, size_t A>
    struct aligned_allocator
    {
        static_assert(A >= alignof(T), "alignment must be at least alignof(T)");
        static_assert((A & (A - 1)) == 0, "alignment must be a power of two");

        using value_type = T;
        using is_always_equal = std::true_type;
        using propagate_on_container_move_assignment = std::true_type;

        // Required explicitly: allocator_traits only auto-derives rebind for allocators whose template
        // parameters are all types. MSVC's debug vector rebinds to allocate its container proxy.
        template <typename U>
        struct rebind { using other = aligned_allocator<U, A>; };

        aligned_allocator() noexcept = default;

        template <typename U>
        aligned_allocator(const aligned_allocator<U, A>&) noexcept {}

        T* allocate(size_t n)
        {
            if (n > std::numeric_limits<size_t>::max() / sizeof(T))
                throw std::bad_array_new_length();

            return static_cast<T*>(::operator new(n * sizeof(T), std::align_val_t(A)));
        }

        void deallocate(T* p, size_t n) noexcept
        {
            // Pairs with the aligned operator new above. Not the sized form (p, n * sizeof(T),
            // align_val_t): that overload is only declared when the compiler enables sized deallocation,
            // which clang does not do by default.
            (void)n;
            ::operator delete(p, std::align_val_t(A));
        }
    };

    template <typename T, typename U, size_t A>
    inline bool operator==(const aligned_allocator<T, A>&, const aligned_allocator<U, A>&) noexcept { return true; }

    template <typename T, typename U, size_t A>
    inline bool operator!=(const aligned_allocator<T, A>&, const aligned_allocator<U, A>&) noexcept { return false; }

    /**
     * Template parameters: T class type, A alignment size in bytes.
     */
    template <typename T, size_t A>
    using aligned_vector = std::vector<T, aligned_allocator<T, A>>;
}
