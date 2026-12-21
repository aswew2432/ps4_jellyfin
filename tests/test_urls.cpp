#include "../src/net/urls.h"

#include <cassert>
#include <string>

int main() {
	assert(urls::is_http_url("http://jellyfin.local:8096"));
	assert(urls::is_http_url("https://media.example:8920/emby"));
	assert(urls::is_http_url("http://[::1]:8096/"));
	assert(!urls::is_http_url(""));
	assert(!urls::is_http_url("ftp://media.example/video"));
	assert(!urls::is_http_url("http:///video"));
	assert(!urls::is_http_url("http://user:secret@media.example/"));
	assert(!urls::is_http_url("https://media.example/a b"));
	assert(!urls::is_http_url("https://media.example/a\\b"));
	assert(!urls::is_http_url("https://media.example:service/video"));
	assert(!urls::is_http_url("https://media.example/\r\nInjected: yes"));
	assert(!urls::is_http_url("https://" + std::string(4090, 'a')));

	const std::string base = "https://media.example:8920/api/Movies/1/stream?static=1";
	assert(urls::resolve_redirect(base, "https://cdn.example/video?token=abc") == "https://cdn.example/video?token=abc");
	assert(urls::resolve_redirect(base, "//cdn.example/video") == "https://cdn.example/video");
	assert(urls::resolve_redirect(base, "/Videos/1/stream") == "https://media.example:8920/Videos/1/stream");
	assert(urls::resolve_redirect(base, "segment.ts") == "https://media.example:8920/api/Movies/1/segment.ts");
	assert(urls::resolve_redirect(base, "?ticket=2") == "https://media.example:8920/api/Movies/1/stream?ticket=2");
	assert(urls::resolve_redirect("https://media.example", "next") == "https://media.example/next");
	assert(urls::resolve_redirect(base, "ftp://cdn.example/video").empty());
	assert(urls::resolve_redirect(base, "https://user:secret@cdn.example/video").empty());
	assert(urls::resolve_redirect(base, "//cdn.example:bad/video").empty());
	assert(urls::resolve_redirect(base, "segment.ts#fragment").empty());
	assert(urls::resolve_redirect(base, "bad\\path").empty());
	assert(urls::resolve_redirect(base, "https://cdn.example/\r\nheader").empty());
	assert(urls::resolve_redirect("not a URL", "/video").empty());

	const std::vector<std::string> headers = {
		"Authorization: token", "Cookie: session=secret", "Proxy-Authorization: secret", "Accept: video/*"
	};
	const auto same_origin = urls::redirect_headers("https://media.example/a", "https://MEDIA.example/b", headers);
	assert(same_origin.size() == headers.size());
	const auto cross_origin = urls::redirect_headers("https://media.example/a", "https://cdn.example/b", headers);
	assert(cross_origin.size() == 1 && cross_origin[0] == "Accept: video/*");

	return 0;
}
