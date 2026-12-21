#include "heap_tracker.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>

namespace {

struct AllocationHeader {
	void *base;
	std::size_t requested;
};

std::atomic<std::size_t> g_cxx_bytes{0};

void *allocate(std::size_t size, std::size_t alignment) noexcept {
	if (size == 0) size = 1;
	if (alignment < alignof(AllocationHeader)) alignment = alignof(AllocationHeader);
	if ((alignment & (alignment - 1)) != 0) return nullptr;
	const std::size_t overhead = sizeof(AllocationHeader) + alignment - 1;
	if (size > std::numeric_limits<std::size_t>::max() - overhead) return nullptr;

	void *base = std::malloc(size + overhead);
	if (!base) return nullptr;
	const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(base) + sizeof(AllocationHeader);
	const std::uintptr_t aligned = (begin + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
	AllocationHeader *header = reinterpret_cast<AllocationHeader *>(aligned - sizeof(AllocationHeader));
	header->base = base;
	header->requested = size;
	g_cxx_bytes.fetch_add(size, std::memory_order_relaxed);
	return reinterpret_cast<void *>(aligned);
}

void deallocate(void *ptr) noexcept {
	if (!ptr) return;
	AllocationHeader *header = reinterpret_cast<AllocationHeader *>(
			reinterpret_cast<std::uintptr_t>(ptr) - sizeof(AllocationHeader));
	void *base = header->base;
	const std::size_t requested = header->requested;
	g_cxx_bytes.fetch_sub(requested, std::memory_order_relaxed);
	std::free(base);
}

void *new_or_throw(std::size_t size, std::size_t alignment) {
	void *ptr = allocate(size, alignment);
	if (!ptr) throw std::bad_alloc();
	return ptr;
}

} // namespace

namespace heap_tracker {

std::size_t cxx_bytes() noexcept {
	return g_cxx_bytes.load(std::memory_order_relaxed);
}

} // namespace heap_tracker

void *operator new(std::size_t size) {
	return new_or_throw(size, alignof(std::max_align_t));
}

void *operator new[](std::size_t size) {
	return new_or_throw(size, alignof(std::max_align_t));
}

void *operator new(std::size_t size, std::align_val_t alignment) {
	return new_or_throw(size, static_cast<std::size_t>(alignment));
}

void *operator new[](std::size_t size, std::align_val_t alignment) {
	return new_or_throw(size, static_cast<std::size_t>(alignment));
}

void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
	return allocate(size, alignof(std::max_align_t));
}

void *operator new[](std::size_t size, const std::nothrow_t &) noexcept {
	return allocate(size, alignof(std::max_align_t));
}

void *operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept {
	return allocate(size, static_cast<std::size_t>(alignment));
}

void *operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept {
	return allocate(size, static_cast<std::size_t>(alignment));
}

void operator delete(void *ptr) noexcept { deallocate(ptr); }
void operator delete[](void *ptr) noexcept { deallocate(ptr); }
void operator delete(void *ptr, std::size_t) noexcept { deallocate(ptr); }
void operator delete[](void *ptr, std::size_t) noexcept { deallocate(ptr); }
void operator delete(void *ptr, std::align_val_t) noexcept { deallocate(ptr); }
void operator delete[](void *ptr, std::align_val_t) noexcept { deallocate(ptr); }
void operator delete(void *ptr, std::size_t, std::align_val_t) noexcept { deallocate(ptr); }
void operator delete[](void *ptr, std::size_t, std::align_val_t) noexcept { deallocate(ptr); }
void operator delete(void *ptr, const std::nothrow_t &) noexcept { deallocate(ptr); }
void operator delete[](void *ptr, const std::nothrow_t &) noexcept { deallocate(ptr); }
void operator delete(void *ptr, std::align_val_t, const std::nothrow_t &) noexcept { deallocate(ptr); }
void operator delete[](void *ptr, std::align_val_t, const std::nothrow_t &) noexcept { deallocate(ptr); }
