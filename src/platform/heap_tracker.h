#pragma once

#include <cstddef>

namespace heap_tracker {

// Bytes requested through C++ global new/new[] in this process. This is a
// useful lower-bound diagnostic, not total RSS: C malloc users (including
// FFmpeg and FreeType) and GPU textures are accounted for separately or not
// included. The debug overlay labels it accordingly.
std::size_t cxx_bytes() noexcept;

} // namespace heap_tracker
