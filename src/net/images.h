// Remote artwork: downloaded and decoded (stb_image) on HTTP worker threads,
// uploaded as textures on the main thread, kept in an LRU cache.
#pragma once

#include "../render/renderer.h"

#include <cstddef>
#include <string>
#include <vector>

namespace images {

enum class State { LOADING, READY, FAILED };

// Returns the texture for `url` if it's ready; otherwise starts loading it
// (once) and returns an invalid texture. Call every frame for visible items.
// `max_bytes` (0 = default 16 MB): larger downloads fail, e.g. unscaled user avatars.
const Texture &get(const std::string &url, State *state = nullptr, size_t max_bytes = 0);

// First ready texture among `urls` (artwork fallbacks, best first); keeps
// loading the next candidate while earlier ones fail.
const Texture &first(const std::vector<std::string> &urls);

// Uploads decoded images (a few per frame) and evicts old ones. Main thread.
void update();

// Estimated poster/backdrop texture cache; excludes renderer and FFmpeg memory.
size_t cache_bytes();
size_t cache_count();

// Releases every cached texture and pending decoded image. Call on the main
// thread after a page transition, when no draw call is using a returned texture.
void clear_cache();

} // namespace images
