// PS4 HTTP backend: libSceHttp (+ SSL). Must run on a thread with a large
// stack (see http.cpp).
#include "http.h"

#include "../platform/platform.h"
#include "urls.h"

#include <stdint.h>
#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// The OpenOrbis headers only declare these as `void f()`; real signatures:
extern "C" int32_t http_set_auto_redirect(int32_t id, int32_t enable) __asm__("sceHttpSetAutoRedirect");
extern "C" int32_t http_set_recv_timeout(int32_t id, uint32_t usec) __asm__("sceHttpSetRecvTimeOut");

namespace http {

namespace {
int g_http_ctx = -1;
const char *USER_AGENT = "JellyfinPS4/" APP_VERSION " (PlayStation 4)";
const size_t MAX_RESPONSE_HEADERS = 64 * 1024;

std::string describe(int32_t code) {
	char buf[96];
	switch ((uint32_t)code) {
		case 0x80431075: return "secure connection failed (TLS/certificate)";
		case 0x80431076: return "HTTP worker stack too small";
		case 0x80431022: return "out of HTTP memory";
		default: snprintf(buf, sizeof(buf), "network error 0x%08X", (uint32_t)code); return buf;
	}
}

bool configure_template(int32_t id, int redirects, uint32_t connect_usec, uint32_t recv_usec) {
	const int32_t redirect_rc = http_set_auto_redirect(id, redirects);
	const int32_t connect_rc = sceHttpSetConnectTimeOut(id, connect_usec);
	const int32_t recv_rc = http_set_recv_timeout(id, recv_usec);
	if (redirect_rc < 0 || connect_rc < 0 || recv_rc < 0) {
		platform::log("http: timeout/redirect configuration failed (redirect 0x%08X, connect 0x%08X, receive 0x%08X)",
				(uint32_t)redirect_rc, (uint32_t)connect_rc, (uint32_t)recv_rc);
		return false;
	}
	return true;
}

bool redirect_status(int status) {
	return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

std::string response_header(const char *headers, size_t len, const char *name) {
	if (!headers || len == 0 || !name || !name[0]) return "";
	std::string raw = "\n";
	raw.append(headers, len);
	std::string lowered = raw;
	for (char &c : lowered) c = (char)tolower((unsigned char)c);
	std::string key = "\n";
	key += name;
	key += ':';
	for (char &c : key) c = (char)tolower((unsigned char)c);
	const size_t at = lowered.find(key);
	if (at == std::string::npos) return "";
	size_t from = at + key.size();
	while (from < raw.size() && (raw[from] == ' ' || raw[from] == '\t')) from++;
	const size_t end = raw.find_first_of("\r\n", from);
	return raw.substr(from, end == std::string::npos ? std::string::npos : end - from);
}

} // namespace

bool backend_init() {
	const int32_t net_module = (int32_t)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
	const int32_t ssl_module = (int32_t)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
	const int32_t http_module = (int32_t)sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
	if (net_module < 0 || ssl_module < 0 || http_module < 0) {
		platform::log("http: module load failed (NET 0x%08X, SSL 0x%08X, HTTP 0x%08X)",
				(uint32_t)net_module, (uint32_t)ssl_module, (uint32_t)http_module);
		return false;
	}
	const int net_rc = sceNetInit();
	if (net_rc < 0) {
		platform::log("http: sceNetInit failed 0x%08X", (uint32_t)net_rc);
		return false;
	}
	const int net_pool = sceNetPoolCreate("jellyfin_net", 256 * 1024, 0);
	if (net_pool < 0) {
		platform::log("http: sceNetPoolCreate failed 0x%08X", (uint32_t)net_pool);
		sceNetTerm();
		return false;
	}
	const int ssl = sceSslInit(1024 * 1024);
	if (ssl < 0) {
		platform::log("http: sceSslInit failed 0x%08X", (uint32_t)ssl);
		sceNetPoolDestroy(net_pool);
		sceNetTerm();
		return false;
	}
	g_http_ctx = sceHttpInit(net_pool, ssl, 2 * 1024 * 1024);
	if (g_http_ctx < 0) {
		platform::log("http: sceHttpInit failed 0x%08X", (uint32_t)g_http_ctx);
		sceSslTerm();
		sceNetPoolDestroy(net_pool);
		sceNetTerm();
		return false;
	}
	platform::log("http: net pool %d, ssl %d, http ctx %d", net_pool, ssl, g_http_ctx);
	return true;
}

Response perform(const Request &request) {
	Response res;
	if (g_http_ctx < 0 || request.url.empty() || request.url.size() > 4096 || !urls::is_http_url(request.url)) {
		res.error = "Invalid HTTP context or URL";
		return res;
	}
	if (request.method != "GET" && request.method != "POST" && request.method != "DELETE") {
		res.error = "Unsupported HTTP method";
		return res;
	}
	std::string current_url = request.url;
	std::string current_method = request.method;
	std::string body = request.body;
	std::vector<std::string> headers = request.headers;

	for (int hop = 0; hop <= 8; hop++) {
		const bool post = current_method == "POST";
		const int method = post ? ORBIS_METHOD_POST : current_method == "DELETE" ? ORBIS_METHOD_DELETE : ORBIS_METHOD_GET;
		const int tpl = sceHttpCreateTemplate(g_http_ctx, USER_AGENT, ORBIS_HTTP_VERSION_1_1, 1);
		if (tpl < 0) {
			res.error = describe(tpl);
			return res;
		}
		if (!configure_template(tpl, 0, 10 * 1000 * 1000, 30 * 1000 * 1000)) {
			const int del_tpl_rc = sceHttpDeleteTemplate(tpl);
			if (del_tpl_rc < 0) platform::log("http: delete template failed 0x%08X", (uint32_t)del_tpl_rc);
			res.error = "Could not configure HTTP timeouts";
			return res;
		}
		const int conn = sceHttpCreateConnectionWithURL(tpl, current_url.c_str(), 1);
		if (conn < 0) {
			res.error = describe(conn);
			const int del_tpl_rc = sceHttpDeleteTemplate(tpl);
			if (del_tpl_rc < 0) platform::log("http: delete template failed 0x%08X", (uint32_t)del_tpl_rc);
			return res;
		}
		const int req = sceHttpCreateRequestWithURL(conn, method, current_url.c_str(), post ? body.size() : 0);
		if (req < 0) {
			res.error = describe(req);
			const int del_conn_rc = sceHttpDeleteConnection(conn);
			const int del_tpl_rc = sceHttpDeleteTemplate(tpl);
			if (del_conn_rc < 0) platform::log("http: delete connection failed 0x%08X", (uint32_t)del_conn_rc);
			if (del_tpl_rc < 0) platform::log("http: delete template failed 0x%08X", (uint32_t)del_tpl_rc);
			return res;
		}

		int32_t rc = 0;
		for (const std::string &h : headers) {
			const size_t colon = h.find(':');
			if (colon == std::string::npos) continue;
			std::string name = h.substr(0, colon);
			std::string value = h.substr(colon + 1);
			const size_t first = value.find_first_not_of(" \t");
			value = first == std::string::npos ? "" : value.substr(first);
			rc = sceHttpAddRequestHeader(req, name.c_str(), value.c_str(), 0);
			if (rc < 0) break;
		}
		int32_t status = 0;
		if (rc >= 0) rc = sceHttpSendRequest(req, post ? body.data() : nullptr, post ? body.size() : 0);
		if (rc >= 0) rc = sceHttpGetStatusCode(req, &status);
		if (rc < 0) {
			res.error = describe(rc);
		} else {
			res.status = status;
		}

		if (rc >= 0 && redirect_status(status)) {
			char *response_headers = nullptr;
			size_t response_headers_len = 0;
			const int header_rc = sceHttpGetAllResponseHeaders(req, &response_headers, &response_headers_len);
			const bool have_headers = header_rc >= 0 && response_headers && response_headers_len <= MAX_RESPONSE_HEADERS;
			const std::string location = have_headers ? response_header(response_headers, response_headers_len, "location") : "";
			const int del_req_rc = sceHttpDeleteRequest(req);
			const int del_conn_rc = sceHttpDeleteConnection(conn);
			const int del_tpl_rc = sceHttpDeleteTemplate(tpl);
			if (del_req_rc < 0) platform::log("http: delete request failed 0x%08X", (uint32_t)del_req_rc);
			if (del_conn_rc < 0) platform::log("http: delete connection failed 0x%08X", (uint32_t)del_conn_rc);
			if (del_tpl_rc < 0) platform::log("http: delete template failed 0x%08X", (uint32_t)del_tpl_rc);
			if (!have_headers || location.empty()) {
				res.error = "Redirect response had no readable Location header";
				return res;
			}
			const std::string next_url = urls::resolve_redirect(current_url, location);
			if (!urls::is_http_url(next_url)) {
				res.error = "Redirect URL is invalid or uses an unsupported scheme";
				return res;
			}
			const bool cross_origin = urls::origin(current_url) != urls::origin(next_url);
			if (cross_origin && current_method == "POST") {
				res.error = "Refusing to forward a POST body to another origin";
				return res;
			}
			if (cross_origin) headers = urls::redirect_headers(current_url, next_url, headers);
			if (status == 303 || ((status == 301 || status == 302) && current_method == "POST")) {
				current_method = "GET";
				body.clear();
				headers.erase(std::remove_if(headers.begin(), headers.end(), [](const std::string &h) {
					const size_t colon = h.find(':');
					if (colon == std::string::npos) return false;
					std::string name = h.substr(0, colon);
					for (char &c : name) c = (char)tolower((unsigned char)c);
					return name == "content-type" || name == "content-length";
				}), headers.end());
			}
			current_url = next_url;
			continue;
		}

		if (rc >= 0) {
			std::vector<char> buf(64 * 1024); // heap: keep big buffers off thread stacks
			for (;;) {
				const int n = sceHttpReadData(req, buf.data(), (uint32_t)buf.size());
				if (n < 0) {
					res.error = describe(n);
					break;
				}
				if (n == 0) break;
				if (res.body.size() > request.max_body || (size_t)n > request.max_body - res.body.size()) {
					res.error = "Response too large";
					res.body.clear();
					break;
				}
				res.body.append(buf.data(), (size_t)n);
			}
		}
		const int del_req_rc = sceHttpDeleteRequest(req);
		const int del_conn_rc = sceHttpDeleteConnection(conn);
		const int del_tpl_rc = sceHttpDeleteTemplate(tpl);
		if (del_req_rc < 0) platform::log("http: delete request failed 0x%08X", (uint32_t)del_req_rc);
		if (del_conn_rc < 0) platform::log("http: delete connection failed 0x%08X", (uint32_t)del_conn_rc);
		if (del_tpl_rc < 0) platform::log("http: delete template failed 0x%08X", (uint32_t)del_tpl_rc);
		return res;
	}
	res.error = "Too many HTTP redirects";
	return res;
}

namespace {

uint64_t content_range_total(const char *headers, size_t len) {
	std::string h(headers, len);
	for (char &c : h) c = (char)tolower((unsigned char)c);
	const size_t at = h.find("content-range:");
	if (at == std::string::npos) return 0;
	const size_t slash = h.find('/', at);
	const size_t eol = h.find('\n', at);
	if (slash == std::string::npos || (eol != std::string::npos && slash > eol)) return 0;
	return strtoull(h.c_str() + slash + 1, nullptr, 10);
}

// One template + connection per stream, a request per range.
class SceRange : public RangeConnection {
public:
	SceRange(const std::string &url, const std::vector<std::string> &headers) : url_(url), headers_(headers) {
		if (!urls::is_http_url(url_)) return;
		tpl_ = sceHttpCreateTemplate(g_http_ctx, USER_AGENT, ORBIS_HTTP_VERSION_1_1, 1);
		if (tpl_ < 0) return;
		// Redirects are followed by hand so Authorization is stripped on a
		// different origin.
		if (!configure_template(tpl_, 0, 15 * 1000 * 1000, 30 * 1000 * 1000)) {
			const int rc = sceHttpDeleteTemplate(tpl_);
			if (rc < 0) platform::log("range: delete template failed 0x%08X", (uint32_t)rc);
			tpl_ = -1;
			return;
		}
		conn_ = sceHttpCreateConnectionWithURL(tpl_, url.c_str(), 1);
	}
	~SceRange() override {
		if (conn_ >= 0) {
			const int rc = sceHttpDeleteConnection(conn_);
			if (rc < 0) platform::log("range: delete connection failed 0x%08X", (uint32_t)rc);
		}
		if (tpl_ >= 0) {
			const int rc = sceHttpDeleteTemplate(tpl_);
			if (rc < 0) platform::log("range: delete template failed 0x%08X", (uint32_t)rc);
		}
	}

	int fetch(uint64_t start, uint64_t end, std::vector<uint8_t> &out, uint64_t *total, const std::atomic<bool> &cancel,
			std::string &error) override {
		if (!urls::is_http_url(url_)) {
			error = "Invalid range URL";
			return -1;
		}
		if (end < start || end - start >= 8 * 1024 * 1024) {
			error = "Invalid or oversized byte range";
			return -1;
		}
		for (int hops = 0; hops <= 8; hops++) {
			std::string location;
			const int rc = fetch_once(start, end, out, total, cancel, error, location);
			if (location.empty()) return rc;
			const std::string next = urls::resolve_redirect(url_, location);
			if (!urls::is_http_url(next)) {
				error = "Redirect URL is invalid or uses an unsupported scheme";
				return -1;
			}
			headers_ = urls::redirect_headers(url_, next, headers_);
			url_ = next;
			platform::log("range: redirected to %s", urls::for_log(url_).c_str());
			if (conn_ >= 0) {
				const int del_rc = sceHttpDeleteConnection(conn_);
				if (del_rc < 0) platform::log("range: delete redirected connection failed 0x%08X", (uint32_t)del_rc);
			}
			conn_ = sceHttpCreateConnectionWithURL(tpl_, url_.c_str(), 1);
			if (conn_ < 0) {
				error = describe(conn_);
				return conn_;
			}
		}
		error = "Too many redirects";
		return -1;
	}

	std::string url() const override { return url_; }

private:
	int fetch_once(uint64_t start, uint64_t end, std::vector<uint8_t> &out, uint64_t *total,
			const std::atomic<bool> &cancel, std::string &error, std::string &location) {
		out.clear();
		if (tpl_ < 0 || conn_ < 0) {
			error = describe(tpl_ < 0 ? tpl_ : conn_);
			return -1;
		}
		const int req = sceHttpCreateRequestWithURL(conn_, ORBIS_METHOD_GET, url_.c_str(), 0);
		if (req < 0) {
			error = describe(req);
			return req;
		}
		for (const std::string &h : headers_) {
			const size_t colon = h.find(':');
			if (colon == std::string::npos) continue;
			std::string value = h.substr(colon + 1);
			value.erase(0, value.find_first_not_of(' '));
			const int header_rc = sceHttpAddRequestHeader(req, h.substr(0, colon).c_str(), value.c_str(), 0);
			if (header_rc < 0) {
				error = describe(header_rc);
				const int del_rc = sceHttpDeleteRequest(req);
				if (del_rc < 0) platform::log("range: delete request after header failure 0x%08X", (uint32_t)del_rc);
				return header_rc;
			}
		}
		char range[64];
		snprintf(range, sizeof(range), "bytes=%llu-%llu", (unsigned long long)start, (unsigned long long)end);
		const int range_rc = sceHttpAddRequestHeader(req, "Range", range, 0);
		if (range_rc < 0) {
			error = describe(range_rc);
			const int del_rc = sceHttpDeleteRequest(req);
			if (del_rc < 0) platform::log("range: delete request after Range header failure 0x%08X", (uint32_t)del_rc);
			return range_rc;
		}
		int rc = sceHttpSendRequest(req, nullptr, 0);
		int32_t status = 0;
		if (rc >= 0) rc = sceHttpGetStatusCode(req, &status);
		if (rc < 0) {
			error = describe(rc);
			sceHttpDeleteRequest(req);
			return rc;
		}
		char *headers = nullptr;
		size_t headers_len = 0;
		const int headers_rc = sceHttpGetAllResponseHeaders(req, &headers, &headers_len);
		const bool have_headers = headers_rc >= 0 && headers && headers_len <= MAX_RESPONSE_HEADERS;
		if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
			if (have_headers) location = response_header(headers, headers_len, "location");
			sceHttpDeleteRequest(req);
			if (location.empty()) {
				error = "Redirect without a location";
				return -1;
			}
			return status;
		}
		if (total) {
			*total = 0;
			if (have_headers) *total = content_range_total(headers, headers_len);
			if (*total == 0 && status == 200) {
				int32_t type = 0;
				size_t length = 0;
				if (sceHttpGetResponseContentLength(req, &type, &length) >= 0) *total = length;
			}
		}
		if (status == 206 || status == 200) {
			const uint64_t want = end - start + 1;
			out.reserve((size_t)want);
			chunk_.resize(64 * 1024);
			while (out.size() < want && !cancel) {
				const int n = sceHttpReadData(req, chunk_.data(), (uint32_t)chunk_.size());
				if (n < 0) {
					error = describe(n);
					rc = n;
					break;
				}
				if (n == 0) break;
				const size_t take = std::min<size_t>((size_t)n, (size_t)(want - out.size()));
				out.insert(out.end(), chunk_.data(), chunk_.data() + take);
			}
			if (cancel) {
				error = "cancelled";
				rc = -1;
			}
		}
		sceHttpDeleteRequest(req);
		return rc < 0 ? rc : status;
	}

	std::string url_;
	std::vector<std::string> headers_;
	int tpl_ = -1, conn_ = -1;
	std::vector<uint8_t> chunk_; // heap, not stack
};

} // namespace

std::unique_ptr<RangeConnection> open_range(const std::string &url, const std::vector<std::string> &headers) {
	return std::unique_ptr<RangeConnection>(new SceRange(url, headers));
}

namespace {

// A single GET read sequentially (Jellyfin transcodes). Redirects are handled
// manually so credentials are stripped before a cross-origin request.
class SceStream : public StreamConnection {
public:
	SceStream(const std::string &url, const std::vector<std::string> &headers) : url_(url), headers_(headers) {}
	~SceStream() override {
		if (req_ >= 0) {
			const int rc = sceHttpDeleteRequest(req_);
			if (rc < 0) platform::log("stream: delete request failed 0x%08X", (uint32_t)rc);
		}
		if (conn_ >= 0) {
			const int rc = sceHttpDeleteConnection(conn_);
			if (rc < 0) platform::log("stream: delete connection failed 0x%08X", (uint32_t)rc);
		}
		if (tpl_ >= 0) {
			const int rc = sceHttpDeleteTemplate(tpl_);
			if (rc < 0) platform::log("stream: delete template failed 0x%08X", (uint32_t)rc);
		}
	}

	int open(std::string &error) override {
		if (!urls::is_http_url(url_)) {
			error = "Invalid stream URL";
			return -1;
		}
		tpl_ = sceHttpCreateTemplate(g_http_ctx, USER_AGENT, ORBIS_HTTP_VERSION_1_1, 1);
		if (tpl_ < 0) {
			error = describe(tpl_);
			return tpl_;
		}
		// A transcode can take a while to produce its first bytes on a slow server.
		if (!configure_template(tpl_, 0, 15 * 1000 * 1000, 120 * 1000 * 1000)) {
			error = "Could not configure stream HTTP timeouts";
			return -1;
		}
		for (int hop = 0; hop <= 8; ++hop) {
			conn_ = sceHttpCreateConnectionWithURL(tpl_, url_.c_str(), 1);
			if (conn_ < 0) {
				error = describe(conn_);
				return conn_;
			}
			req_ = sceHttpCreateRequestWithURL(conn_, ORBIS_METHOD_GET, url_.c_str(), 0);
			if (req_ < 0) {
				error = describe(req_);
				return req_;
			}
			int rc = 0;
			for (const std::string &h : headers_) {
				const size_t colon = h.find(':');
				if (colon == std::string::npos) continue;
				std::string value = h.substr(colon + 1);
				const size_t first = value.find_first_not_of(" \\t");
				value = first == std::string::npos ? "" : value.substr(first);
				rc = sceHttpAddRequestHeader(req_, h.substr(0, colon).c_str(), value.c_str(), 0);
				if (rc < 0) break;
			}
			int32_t status = 0;
			if (rc >= 0) rc = sceHttpSendRequest(req_, nullptr, 0);
			if (rc >= 0) rc = sceHttpGetStatusCode(req_, &status);
			if (rc < 0) {
				error = describe(rc);
				return rc;
			}
			if (!redirect_status(status)) return status;

			char *response_headers = nullptr;
			size_t response_headers_len = 0;
			const int header_rc = sceHttpGetAllResponseHeaders(req_, &response_headers, &response_headers_len);
			const bool have_headers = header_rc >= 0 && response_headers && response_headers_len <= MAX_RESPONSE_HEADERS;
			const std::string location = have_headers ? response_header(response_headers, response_headers_len, "location") : "";
			if (!have_headers || location.empty()) {
				error = "Stream redirect had no readable Location header";
				return -1;
			}
			const std::string next = urls::resolve_redirect(url_, location);
			if (!urls::is_http_url(next)) {
				error = "Stream redirect URL is invalid or uses an unsupported scheme";
				return -1;
			}
			if (urls::origin(url_) != urls::origin(next)) headers_ = urls::redirect_headers(url_, next, headers_);
			url_ = next;

			const int del_req_rc = sceHttpDeleteRequest(req_);
			req_ = -1;
			if (del_req_rc < 0) platform::log("stream: delete redirected request failed 0x%08X", (uint32_t)del_req_rc);
			const int del_conn_rc = sceHttpDeleteConnection(conn_);
			conn_ = -1;
			if (del_conn_rc < 0) platform::log("stream: delete redirected connection failed 0x%08X", (uint32_t)del_conn_rc);
		}
		error = "Too many stream redirects";
		return -1;
	}

	int read(uint8_t *buf, int len) override {
		if (req_ < 0) return -1;
		return sceHttpReadData(req_, buf, (uint32_t)len);
	}

private:
	std::string url_;
	std::vector<std::string> headers_;
	int tpl_ = -1, conn_ = -1, req_ = -1;
};

} // namespace

std::unique_ptr<StreamConnection> open_stream(const std::string &url, const std::vector<std::string> &headers) {
	return std::unique_ptr<StreamConnection>(new SceStream(url, headers));
}

} // namespace http
