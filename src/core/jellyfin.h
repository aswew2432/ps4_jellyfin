// Jellyfin API client: session (login, persisted token), library queries,
// playback decisions and progress reporting. All network calls are async
// (net/http.h); callbacks run on the main thread.
//
// Auth (Jellyfin 10.10+/12.x): every request carries
//   Authorization: MediaBrowser Client="..", Device="..", DeviceId="..", Version="..", Token=".."
// (the legacy X-Emby-Token header is rejected by this server version).
#pragma once

#include "json.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace jf {

// An audio or subtitle stream of an item's first media source.
struct Stream {
	int index = -1;          // Jellyfin MediaStream Index (= the file's stream index when embedded)
	std::string type;        // "Audio" or "Subtitle"
	std::string codec;       // e.g. "ac3", "subrip", "ass", "PGSSUB", "dvdsub"
	std::string language;    // ISO 639-2, may be empty
	std::string title;       // DisplayTitle from the server
	bool is_default = false, is_forced = false, is_external = false;
	bool is_text = false;    // text subtitle (SRT/ASS/VTT/mov_text...)
	int channels = 0;
};

struct Chapter {
	std::string name;
	double start = 0; // seconds
};

struct Person {
	std::string id, name, role, type; // type: Actor, Director, Writer...
	std::string image_tag;
};

// Trickplay (scrubbing thumbnails) for one resolution of one media source.
struct Trickplay {
	int width = 0, height = 0;    // one thumbnail
	int tile_w = 0, tile_h = 0;   // thumbnails per tile image (columns x rows)
	int count = 0;                // total thumbnails
	int interval_ms = 0;          // time between thumbnails
	bool valid() const { return width > 0 && interval_ms > 0 && tile_w > 0 && tile_h > 0; }
};

struct Item {
	std::string id, name, type; // type: Movie, Series, Episode, Season...
	std::string overview, series_name, series_id, container;
	int year = 0;
	int season = -1, episode = -1;
	int64_t runtime_ticks = 0, position_ticks = 0;
	bool played = false, favorite = false;
	double rating = 0;     // CommunityRating
	std::string sort_name;
	std::string image_tag;    // Primary image tag ("" = none)
	std::string backdrop_tag; // first Backdrop image tag ("" = none)
	std::string media_source_id;
	std::string video_codec, audio_codec;
	int width = 0, height = 0, audio_channels = 0;
	int64_t bitrate = 0;
	std::vector<Stream> streams; // audio + subtitles of the first media source
	std::vector<Chapter> chapters;
	std::vector<Person> people;
	Trickplay trickplay;         // empty unless the detail fetch requested it

	std::vector<Stream> audio_streams() const;
	std::vector<Stream> subtitle_streams() const;
	const Stream *stream(int index) const;

	static Item from_json(const Json &j);
	double runtime_seconds() const { return runtime_ticks / 1e7; }
	double position_seconds() const { return position_ticks / 1e7; }
	bool has_quality_metadata() const { return height > 0 && bitrate > 0; }
	bool exceeds_quality_target(int max_bitrate, int max_height) const {
		return (max_bitrate > 0 && bitrate > max_bitrate) || (max_height > 0 && height > max_height);
	}
	bool needs_transcode_for_quality(int max_bitrate, int max_height, bool current_transcode) const {
		if (max_bitrate <= 0) return false; // Original / direct play.
		if (exceeds_quality_target(max_bitrate, max_height)) return true;
		return !has_quality_metadata() && current_transcode;
	}
	// "S1 E3 · Title" for episodes, else the name.
	std::string display_name() const;
	// "2019 · 1 h 52 min · HEVC 1920x1080 · AC3 5.1"
	std::string info_line() const;
};

// A media segment (needs a server plugin such as Intro Skipper).
struct Segment {
	std::string type; // Intro, Outro, Recap, Preview, Commercial
	double start = 0, end = 0; // seconds
};
using SegmentsCallback = std::function<void(const std::vector<Segment> &segments)>;

// How a title is going to be played.
struct PlayPlan {
	std::string url;
	std::vector<std::string> headers;
	std::string play_method; // "DirectPlay" or "Transcode"
	std::string play_session_id;
	std::string media_source_id;
	bool transcode = false;
	double start_seconds = 0; // transcode: the server starts the stream here
};

using ItemsCallback = std::function<void(bool ok, const std::string &error, const std::vector<Item> &items)>;
using DoneCallback = std::function<void(bool ok, const std::string &error)>;
using PlanCallback = std::function<void(bool ok, const std::string &error, const PlayPlan &plan)>;

struct ServerInfo {
	std::string url;     // normalised
	std::string name, version;
	bool quick_connect = false;
};
struct UserEntry {
	std::string id, name, image_tag;
	bool has_password = true;
	bool signed_in = false; // a saved session (token) exists on this console
};
using UsersCallback = std::function<void(bool ok, const std::vector<UserEntry> &users)>;
using ServerCallback = std::function<void(bool ok, const std::string &error, const ServerInfo &info)>;
using CodeCallback = std::function<void(bool ok, const std::string &error, const std::string &code)>;
// state: 0 waiting, 1 signed in, -1 failed (error set)
using QuickPollCallback = std::function<void(int state, const std::string &error)>;

class Client {
public:
	// Loads the saved session (if any) from /data/jellyfin/session.json.
	void init();
	bool logged_in() const { return !token_.empty(); }
	int auth_rev = 0;    // bumped on login / logout
	int library_rev = 0; // bumped when playback stops (positions changed)

	const std::string &server() const { return server_; }
	const std::string &user_name() const { return user_name_; }
	// Remembered from the last sign-in (kept after signing out); never the password.
	const std::string &saved_server() const { return server_; }
	const std::string &saved_user() const { return user_name_; }

	// A message for the sign-in screen (e.g. the saved session expired);
	// cleared once read.
	std::string take_notice();

	// Normalises the URL (adds http://), checks /System/Info/Public and
	// whether Quick Connect is enabled. On success the server becomes current.
	void check_server(const std::string &url, ServerCallback done);
	// POST /Users/AuthenticateByName on the checked server.
	void login(const std::string &user, const std::string &password, DoneCallback done);

	// Quick Connect: start() gets a code to show; poll() every few seconds
	// until it reports approval (then the session is created) or an error.
	void quick_connect_start(CodeCallback done);
	void quick_connect_poll(QuickPollCallback done);
	void quick_connect_cancel();

	// Signs the current user out (revokes the token on the server).
	void logout();
	// Leaves the current user without signing out (Switch user): the token
	// stays saved, so picking the user again needs no password.
	void leave();
	// Users with a saved session on the current server.
	std::vector<UserEntry> saved_users() const;
	// Resumes a saved session. False if there is none for that user.
	bool switch_to(const std::string &user_id);
	// /Users/Public (users shown on the server's login screen), merged with
	// this console's saved sessions.
	void public_users(UsersCallback done);
	std::string user_image_url(const UserEntry &user, int size) const;

	// /UserViews: top-level Jellyfin library folders (Movies, TV, mixed, etc.).
	void user_views(ItemsCallback done);
	void movies(ItemsCallback done);
	void series(ItemsCallback done);
	void resume(ItemsCallback done);
	void next_up(ItemsCallback done);
	// Any item query: /Items?userId=..&<params> with the list fields.
	void browse(const std::string &params, ItemsCallback done);
	void search(const std::string &term, ItemsCallback done);
	void genres(ItemsCallback done);
	// A random set of items that have backdrop art (for the screensaver).
	void random_backdrops(ItemsCallback done);
	std::string backdrop_url(const Item &item, int width) const;
	void collections(ItemsCallback done);
	void similar(const std::string &item_id, ItemsCallback done);
	void person_items(const std::string &person_id, ItemsCallback done);
	// URL of the trickplay tile image holding thumbnail index `tile_index`.
	std::string trickplay_tile_url(const Item &item, int tile_index) const;
	std::string person_image_url(const Person &person, int height) const;
	void favorites(ItemsCallback done);
	// Watchlist / play queue: stored locally per user (ids in settings.json).
	void watchlist_items(ItemsCallback done);
	std::vector<std::string> watchlist() const;
	bool in_watchlist(const std::string &id) const;
	void watchlist_add(const std::string &id);
	void watchlist_remove(const std::string &id);
	// Several items by id, preserving the given order.
	void items_by_ids(const std::vector<std::string> &ids, ItemsCallback done);
	void set_favorite(const std::string &id, bool favorite, DoneCallback done);
	void set_played(const std::string &id, bool played, DoneCallback done);
	// The episode after `episode` in its series (items empty if it's the last).
	void next_episode(const Item &episode, ItemsCallback done);
	// Intro / credits... segments of an item (empty on failure or none).
	void segments(const std::string &item_id, SegmentsCallback done);
	void episodes(const std::string &series_id, ItemsCallback done);
	void item(const std::string &id, ItemsCallback done); // one item, full fields

	// Poster URL (JPEG, scaled by the server). "" if the item has no image.
	std::string image_url(const Item &item, int height) const;

	// Direct play: the original file over HTTP (Range requests), decoded on
	// the PS4 by FFmpeg. Transcode: server-side H.264/AAC in MPEG-TS,
	// streamed progressively (fallback for files the PS4 can't keep up with).
	// `audio_index`: Jellyfin stream index for the transcode (-1 = default).
	// A positive `video_bitrate` requests a transcode capped at that bitrate
	// and `video_height`; zero keeps the server's direct-play source.
	void play_plan(const Item &item, bool transcode, double start_seconds, int audio_index, int video_bitrate, int video_height,
			PlanCallback done);

	// Text subtitles as SRT, converted by the server (external files, and
	// embedded text tracks when transcoding).
	std::string subtitle_url(const Item &item, const std::string &media_source_id, int index) const;
	// GET with the session's auth; the body as text.
	void get_text(const std::string &url, std::function<void(bool ok, const std::string &body)> done);

	const std::string &user_id() const { return user_id_; }

	// Session reporting so "Continue watching" and played state work.
	void report_start(const Item &item, const PlayPlan &plan, double position);
	void report_progress(const Item &item, const PlayPlan &plan, double position, bool paused);
	void report_stop(const Item &item, const PlayPlan &plan, double position);

	std::vector<std::string> auth_headers() const;
	// Remote control: the WebSocket target (host, port, "/socket?api_key=..").
	bool websocket_target(std::string &host, int &port, std::string &path) const;
	// Registers this session's remote-control capabilities with the server.
	void register_capabilities();

private:
	std::string auth_value() const;
	std::string url(const std::string &path) const;
	void get_items(const std::string &path, ItemsCallback done);
	void post_json(const std::string &path, const Json &body);
	struct Session {
		std::string server, user_id, user_name, token;
	};
	void save();
	void store_session();
	void drop_session(const std::string &user_id);
	void finish_auth(const Json &result, const std::string &fallback_user);
	// A request with the saved token got 401: the token expired or was revoked.
	void unauthorized();

	std::string server_, user_id_, user_name_, token_, device_id_;
	std::string notice_;
	std::vector<Session> sessions_;
	std::string qc_secret_;
	int qc_generation_ = 0;
};

Client &client();

// Percent-encodes a query parameter value.
std::string url_encode(const std::string &s);

} // namespace jf
