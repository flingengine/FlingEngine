#include "Profiling/ProfilerBackend.h"

#include <cstddef>
#include <cstdlib>
#include <new>

// The global operator new and delete of a game, for the allocation numbers of profile captures.
// Off, each costs one relaxed atomic load. fling_profile_memory (CMake) compiles this file into
// the executable. The tests have their own (FlingTests/Common/CountingNew.h).
//
// The sanitizers have an operator new of their own, which finds errors, so their builds leave
// this one out.

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define FLING_PROFILE_MEMORY 0
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer) || __has_feature(memory_sanitizer)
#define FLING_PROFILE_MEMORY 0
#endif
#endif
#ifndef FLING_PROFILE_MEMORY
#define FLING_PROFILE_MEMORY WITH_PROFILER
#endif

#if FLING_PROFILE_MEMORY
namespace
{
    /** One try to allocate, or null. */
    void* TryAllocate(const size_t bytes)
    {
        return std::malloc(bytes == 0 ? 1 : bytes);
    }

    void* TryAllocate(const size_t bytes, const std::align_val_t alignment)
    {
        const size_t align = static_cast<size_t>(alignment);
#if defined(_WIN32)
        return _aligned_malloc(bytes == 0 ? align : bytes, align);
#else
        // aligned_alloc needs a multiple of the alignment
        const size_t rounded = (bytes + align - 1) / align * align;
        return rounded < bytes ? nullptr : std::aligned_alloc(align, rounded == 0 ? align : rounded);
#endif
    }

    template <typename... Alignment>
    void* Allocate(const size_t bytes, const Alignment... alignment)
    {
        void* memory = TryAllocate(bytes, alignment...);
        while (memory == nullptr)
        {
            // As the standard asks: the handler frees memory, throws, or ends the program
            const std::new_handler handler = std::get_new_handler();
            if (handler == nullptr)
            {
                throw std::bad_alloc();
            }
            handler();
            memory = TryAllocate(bytes, alignment...);
        }
        Fling::ProfilerBackend::OnAllocate(bytes);
        return memory;
    }

    void Free(void* memory)
    {
        if (memory != nullptr)
        {
            Fling::ProfilerBackend::OnFree();
            std::free(memory);
        }
    }

    void FreeAligned(void* memory)
    {
        if (memory != nullptr)
        {
            Fling::ProfilerBackend::OnFree();
#if defined(_WIN32)
            _aligned_free(memory);
#else
            std::free(memory);
#endif
        }
    }
} // namespace

void* operator new(size_t bytes)
{
    return Allocate(bytes);
}
void* operator new[](size_t bytes)
{
    return Allocate(bytes);
}
void* operator new(size_t bytes, std::align_val_t alignment)
{
    return Allocate(bytes, alignment);
}
void* operator new[](size_t bytes, std::align_val_t alignment)
{
    return Allocate(bytes, alignment);
}
void* operator new(size_t bytes, const std::nothrow_t&) noexcept
{
    try
    {
        return Allocate(bytes);
    }
    catch (...)
    {
        return nullptr;
    }
}
void* operator new[](size_t bytes, const std::nothrow_t& tag) noexcept
{
    return operator new(bytes, tag);
}
void* operator new(size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    try
    {
        return Allocate(bytes, alignment);
    }
    catch (...)
    {
        return nullptr;
    }
}
void* operator new[](size_t bytes, std::align_val_t alignment, const std::nothrow_t& tag) noexcept
{
    return operator new(bytes, alignment, tag);
}
void operator delete(void* memory) noexcept
{
    Free(memory);
}
void operator delete[](void* memory) noexcept
{
    Free(memory);
}
void operator delete(void* memory, size_t) noexcept
{
    Free(memory);
}
void operator delete[](void* memory, size_t) noexcept
{
    Free(memory);
}
void operator delete(void* memory, std::align_val_t) noexcept
{
    FreeAligned(memory);
}
void operator delete[](void* memory, std::align_val_t) noexcept
{
    FreeAligned(memory);
}
void operator delete(void* memory, size_t, std::align_val_t) noexcept
{
    FreeAligned(memory);
}
void operator delete[](void* memory, size_t, std::align_val_t) noexcept
{
    FreeAligned(memory);
}
void operator delete(void* memory, const std::nothrow_t&) noexcept
{
    Free(memory);
}
void operator delete[](void* memory, const std::nothrow_t&) noexcept
{
    Free(memory);
}
void operator delete(void* memory, std::align_val_t, const std::nothrow_t&) noexcept
{
    FreeAligned(memory);
}
void operator delete[](void* memory, std::align_val_t, const std::nothrow_t&) noexcept
{
    FreeAligned(memory);
}
#endif // FLING_PROFILE_MEMORY
