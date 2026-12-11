#include "core/memalloc.h"
#include "config/profile.h"
#include "core/tier0.h"
#include "core/allocator_fallback_policy.h"
#include "core/memory_guard_policy.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>

// TODO: rename to malloc and free after removing statically compiled .libs

namespace
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	static_assert(NS::MemAlloc::SelectAllocatorPath(true) == NS::MemAlloc::AllocatorPath::UwpProcessHeap);

	// The fallback adds a small aligned header so recalloc/msize never need to
	// call the CRT _msize symbol that this translation unit replaces.
	struct alignas(std::max_align_t) UwpAllocationHeader
	{
		size_t size;
	};

	bool CheckedSizeMultiply(size_t count, size_t size, size_t& result)
	{
		uint64_t bytes = 0;
		if (!NS::MemoryGuard::CheckedMultiply(static_cast<uint64_t>(count), static_cast<uint64_t>(size), bytes) ||
			bytes > static_cast<uint64_t>(SIZE_MAX))
			return false;
		result = static_cast<size_t>(bytes);
		return true;
	}

	UwpAllocationHeader* UwpHeader(void* pointer)
	{
		return static_cast<UwpAllocationHeader*>(pointer) - 1;
	}

	void* UwpMalloc(size_t size)
	{
		if (size > SIZE_MAX - sizeof(UwpAllocationHeader))
			return nullptr;
		auto* header = static_cast<UwpAllocationHeader*>(std::malloc(sizeof(UwpAllocationHeader) + size));
		if (!header)
			return nullptr;
		header->size = size;
		return header + 1;
	}

	void UwpFree(void* pointer)
	{
		if (pointer)
			std::free(UwpHeader(pointer));
	}

	size_t UwpSize(void* pointer)
	{
		return pointer ? UwpHeader(pointer)->size : 0;
	}

	void* UwpCalloc(size_t count, size_t size)
	{
		size_t bytes = 0;
		if (!CheckedSizeMultiply(count, size, bytes))
			return nullptr;
		void* memory = UwpMalloc(bytes);
		if (memory && bytes != 0)
			std::memset(memory, 0, bytes);
		return memory;
	}

	void* UwpRealloc(void* oldPointer, size_t newSize)
	{
		if (!oldPointer)
			return UwpMalloc(newSize);
		if (newSize == 0)
		{
			UwpFree(oldPointer);
			return nullptr;
		}

		void* newPointer = UwpMalloc(newSize);
		if (!newPointer)
			return nullptr; // oldPointer remains valid, matching realloc semantics
		std::memcpy(newPointer, oldPointer, NS::MemAlloc::BytesToPreserve(UwpSize(oldPointer), newSize));
		UwpFree(oldPointer);
		return newPointer;
	}

	void* UwpRecalloc(void* oldPointer, size_t count, size_t size)
	{
		if (!oldPointer)
			return UwpCalloc(count, size);

		size_t newSize = 0;
		if (!CheckedSizeMultiply(count, size, newSize))
			return nullptr; // oldPointer remains valid
		void* newPointer = UwpCalloc(count, size);
		if (!newPointer)
			return nullptr;
		std::memcpy(newPointer, oldPointer, NS::MemAlloc::BytesToPreserve(UwpSize(oldPointer), newSize));
		UwpFree(oldPointer);
		return newPointer;
	}
#else
	static_assert(NS::MemAlloc::SelectAllocatorPath(false) == NS::MemAlloc::AllocatorPath::DesktopTier0);
#endif
} // namespace

void* _malloc_base(size_t n)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return UwpMalloc(n);
#else
	if (!g_pMemAllocSingleton)
		TryCreateGlobalMemAlloc();
	return g_pMemAllocSingleton->m_vtable->Alloc(g_pMemAllocSingleton, n);
#endif
}

void _free_base(void* p)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	UwpFree(p);
#else
	if (!g_pMemAllocSingleton)
		TryCreateGlobalMemAlloc();
	g_pMemAllocSingleton->m_vtable->Free(g_pMemAllocSingleton, p);
#endif
}

void* _realloc_base(void* oldPtr, size_t size)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return UwpRealloc(oldPtr, size);
#else
	if (!g_pMemAllocSingleton)
		TryCreateGlobalMemAlloc();
	return g_pMemAllocSingleton->m_vtable->Realloc(g_pMemAllocSingleton, oldPtr, size);
#endif
}

void* _calloc_base(size_t n, size_t size)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return UwpCalloc(n, size);
#else
	size_t bytes = n * size;
	void* memory = _malloc_base(bytes);
	if (memory)
		memset(memory, 0, bytes);
	return memory;
#endif
}

void* _recalloc_base(void* const block, size_t const count, size_t const size)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return UwpRecalloc(block, count, size);
#else
	if (!block)
		return _calloc_base(count, size);
	const size_t new_size = count * size;
	const size_t old_size = _msize(block);
	void* const memory = _realloc_base(block, new_size);
	if (memory && old_size < new_size)
		memset(static_cast<char*>(memory) + old_size, 0, new_size - old_size);
	return memory;
#endif
}

size_t _msize(void* const block)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	return UwpSize(block);
#else
	if (!g_pMemAllocSingleton)
		TryCreateGlobalMemAlloc();
	return g_pMemAllocSingleton->m_vtable->GetSize(g_pMemAllocSingleton, block);
#endif
}

char* _strdup_base(const char* src)
{
	char* str;
	char* p;
	int len = 0;
	while (src[len])
		len++;
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	str = reinterpret_cast<char*>(UwpMalloc(static_cast<size_t>(len) + 1));
	if (!str)
		return nullptr;
#else
	str = reinterpret_cast<char*>(_malloc_base(static_cast<size_t>(len) + 1));
#endif
	p = str;
	while (*src)
		*p++ = *src++;
	*p = '\0';
	return str;
}

void* operator new(size_t n)
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	// Calling global ::operator new here would recurse into this replacement.
	if (void* memory = UwpMalloc(n))
		return memory;
	throw std::bad_alloc();
#else
	return _malloc_base(n);
#endif
}

void operator delete(void* p) noexcept
{
#ifdef NORTHSTAR_UWP_STORAGE_APPCONTAINER
	UwpFree(p);
#else
	_free_base(p);
#endif
} // /FORCE:MULTIPLE
