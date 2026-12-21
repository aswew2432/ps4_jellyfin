// Playback panel: Audio | Subtitles | Video quality. In the details screen
// the quality column is omitted. Left/Right switch column, Up/Down move, X
// selects, O or Triangle closes. Unsupported subtitles are listed but greyed out.
#pragma once

#include "../core/jellyfin.h"
#include "components.h"
#include "screen.h"

#include <vector>

class TrackMenu {
public:
	enum Result { NONE, CLOSED, AUDIO_CHANGED, SUBTITLE_CHANGED, QUALITY_CHANGED };

	// The detail-screen panel has audio and subtitles; the player variant adds quality.
	void open(const jf::Item &item, bool transcode, int audio, int subtitle, int column = 0);
	void open_quality(const jf::Item &item, bool transcode, int audio, int subtitle, int video_bitrate, int video_height,
			int column = 0);
	bool visible() const { return open_; }
	Result update(double dt, uint32_t pressed);
	void draw(Renderer &r, Fonts &fonts);
	int audio() const { return audio_; }
	int subtitle() const { return subtitle_; }
	int video_bitrate() const { return video_bitrate_; }
	int video_height() const { return video_height_; }

private:
	void open_internal(const jf::Item &item, bool transcode, int audio, int subtitle, int video_bitrate, int video_height, int column,
			bool include_quality);
	struct Row {
		int index;          // Jellyfin stream index (-1 = subtitles off)
		std::string label, detail;
		bool supported = true;
		int video_bitrate = 0, video_height = 0;
	};
	jf::Item item_;
	bool transcode_ = false;
	bool open_ = false, quality_enabled_ = false;
	int audio_ = -1, subtitle_ = -1;
	int video_bitrate_ = 0, video_height_ = 0;
	int column_ = 0;
	int selected_[3] = {};
	float scroll_[3] = {};
	std::vector<Row> rows_[3];
};
