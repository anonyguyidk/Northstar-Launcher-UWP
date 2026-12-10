#include <cstddef>
#pragma once

// Host-testable allocator selection seam. Desktop/server retains tier0; only
// the packaged AppContainer build uses the private process-heap fallback.

namespace NS::MemAlloc
{
	enum class AllocatorPath
	{
		DesktopTier0,
		UwpProcessHeap,
	};

	inline constexpr AllocatorPath SelectAllocatorPath(bool appContainer)
	{
		return appContainer ? AllocatorPath::UwpProcessHeap : AllocatorPath::DesktopTier0;
	}

	inline constexpr size_t BytesToPreserve(size_t oldSize, size_t newSize)
	{
		return oldSize < newSize ? oldSize : newSize;
	}
} // namespace NS::MemAlloc
