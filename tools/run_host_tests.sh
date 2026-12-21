#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

c++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc/core \
  tests/test_json.cpp src/core/json.cpp -o "$work/test_json"
"$work/test_json"

c++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc/net \
  tests/test_urls.cpp src/net/urls.cpp -o "$work/test_urls"
"$work/test_urls"

echo "URL/redirect host test passed"

c++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc \
  tests/test_quality.cpp -o "$work/test_quality"
"$work/test_quality"

c++ -std=c++17 -Wall -Wextra -Wpedantic -Isrc/platform \
  tests/test_heap_tracker.cpp src/platform/heap_tracker.cpp -o "$work/test_heap_tracker"
"$work/test_heap_tracker"

echo "Host tests passed. (This does not build or validate the PS4 package.)"
