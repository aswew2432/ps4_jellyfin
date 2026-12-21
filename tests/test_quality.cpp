#include "core/jellyfin.h"

#include <cassert>
#include <iostream>

int main() {
	jf::Item source;
	source.width = 1920;
	source.height = 1080;
	source.bitrate = 7500000;
	assert(source.has_quality_metadata());

	// A target at or above the source does not require transcoding.
	assert(!source.exceeds_quality_target(8000000, 1080));
	assert(!source.exceeds_quality_target(12000000, 2160));
	assert(!source.needs_transcode_for_quality(8000000, 1080, false));
	assert(!source.needs_transcode_for_quality(8000000, 1080, true));

	// A lower bitrate or resolution requires the server to transcode.
	assert(source.exceeds_quality_target(4000000, 1080));
	assert(source.exceeds_quality_target(20000000, 720));
	assert(source.needs_transcode_for_quality(4000000, 1080, false));
	assert(source.needs_transcode_for_quality(20000000, 720, false));

	// With partial metadata, enforce only the dimensions/bitrate known to exceed.
	jf::Item partial;
	partial.height = 2160;
	assert(!partial.has_quality_metadata());
	assert(partial.exceeds_quality_target(40000000, 1080));
	assert(!partial.exceeds_quality_target(40000000, 2160));
	assert(partial.needs_transcode_for_quality(40000000, 1080, false));

	jf::Item unknown;
	assert(!unknown.has_quality_metadata());
	assert(!unknown.exceeds_quality_target(2000000, 480));
	assert(!unknown.needs_transcode_for_quality(2000000, 480, false));
	assert(unknown.needs_transcode_for_quality(2000000, 480, true));
	assert(!source.needs_transcode_for_quality(0, 0, true));

	std::cout << "Quality target host test passed\n";
	return 0;
}
