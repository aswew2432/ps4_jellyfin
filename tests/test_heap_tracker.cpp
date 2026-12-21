#include "../src/platform/heap_tracker.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <new>
#include <vector>

int main() {
	const std::size_t baseline = heap_tracker::cxx_bytes();
	void *plain = ::operator new(128);
	assert(plain != nullptr);
	assert(reinterpret_cast<std::uintptr_t>(plain) % alignof(std::max_align_t) == 0);
	assert(heap_tracker::cxx_bytes() >= baseline + 128);
	::operator delete(plain);
	assert(heap_tracker::cxx_bytes() == baseline);

	void *aligned = ::operator new(257, std::align_val_t(64));
	assert(aligned != nullptr);
	assert(reinterpret_cast<std::uintptr_t>(aligned) % 64 == 0);
	assert(heap_tracker::cxx_bytes() >= baseline + 257);
	::operator delete(aligned, std::align_val_t(64));
	assert(heap_tracker::cxx_bytes() == baseline);

	{
		std::vector<unsigned char> bytes(4096, 0x5a);
		assert(bytes.front() == 0x5a && heap_tracker::cxx_bytes() > baseline);
	}
	assert(heap_tracker::cxx_bytes() == baseline);

	void *optional = ::operator new(64, std::nothrow);
	assert(optional != nullptr);
	::operator delete(optional, std::nothrow);
	assert(heap_tracker::cxx_bytes() == baseline);
	std::fprintf(stderr, "heap tracker host test passed\n");
	return 0;
}
