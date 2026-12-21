#include "urls.h"

#include <cctype>

namespace urls {
namespace {

std::string lower(std::string s) {
	for (char &c : s) c = (char)tolower((unsigned char)c);
	return s;
}

// Where the authority ("user@host:port") starts and ends.
void authority(const std::string &url, size_t &from, size_t &to) {
	const size_t scheme = url.find("://");
	from = scheme == std::string::npos ? 0 : scheme + 3;
	to = url.find_first_of("/?#", from);
	if (to == std::string::npos) to = url.size();
}

} // namespace

bool is_http_url(const std::string &url) {
	if (url.empty() || url.size() > 4096) return false;
	for (unsigned char c : url) {
		if (c <= 0x20 || c == 0x7f || c == '\\') return false;
	}
	const size_t scheme_end = url.find("://");
	if (scheme_end == std::string::npos) return false;
	const std::string scheme = lower(url.substr(0, scheme_end));
	if (scheme != "http" && scheme != "https") return false;
	const size_t authority_start = scheme_end + 3;
	const size_t authority_end = url.find_first_of("/?#", authority_start);
	const size_t authority_size = (authority_end == std::string::npos ? url.size() : authority_end) - authority_start;
	if (authority_size == 0) return false;
	const std::string host_port = url.substr(authority_start, authority_size);
	if (host_port.find('@') != std::string::npos) return false;
	if (host_port[0] == '[') {
		const size_t close = host_port.find(']');
		if (close == std::string::npos || close == 1) return false;
		if (close + 1 < host_port.size()) {
			if (host_port[close + 1] != ':' || close + 2 == host_port.size()) return false;
			for (size_t i = close + 2; i < host_port.size(); ++i) {
				if (host_port[i] < '0' || host_port[i] > '9') return false;
			}
		}
	} else {
		const size_t colon = host_port.find(':');
		if (colon == 0) return false;
		if (colon != std::string::npos) {
			if (host_port.find(':', colon + 1) != std::string::npos || colon + 1 == host_port.size()) return false;
			for (size_t i = colon + 1; i < host_port.size(); ++i) {
				if (host_port[i] < '0' || host_port[i] > '9') return false;
			}
		}
	}
	return true;
}

std::string resolve_redirect(const std::string &base, const std::string &location) {
	if (!is_http_url(base) || location.empty() || location.find('#') != std::string::npos) return "";
	const size_t colon = location.find(':');
	const size_t delimiter = location.find_first_of("/?#");
	if (colon != std::string::npos && (delimiter == std::string::npos || colon < delimiter)) {
		return is_http_url(location) ? location : "";
	}
	const size_t scheme = base.find("://");
	if (scheme == std::string::npos) return "";
	const auto checked = [](const std::string &url) { return is_http_url(url) ? url : ""; };
	if (location.compare(0, 2, "//") == 0) return checked(base.substr(0, scheme) + ":" + location);
	const size_t auth_end = base.find_first_of("/?#", scheme + 3);
	const std::string origin = auth_end == std::string::npos ? base : base.substr(0, auth_end);
	if (location[0] == '/') return checked(origin + location);
	const size_t path_start = auth_end == std::string::npos || base[auth_end] != '/' ? base.size() : auth_end;
	const size_t query = base.find_first_of("?#", path_start);
	const std::string path = query == std::string::npos ? base.substr(path_start) : base.substr(path_start, query - path_start);
	if (location[0] == '?') return checked(origin + path + location);
	const size_t slash = path.rfind('/');
	return checked(origin + (slash == std::string::npos ? "/" : path.substr(0, slash + 1)) + location);
}

std::string origin(const std::string &url) {
	size_t from, to;
	authority(url, from, to);
	std::string host = url.substr(from, to - from);
	const size_t at = host.rfind('@');
	if (at != std::string::npos) host.erase(0, at + 1);
	return lower(url.substr(0, from) + host);
}

bool is_credential_header(const std::string &header) {
	const size_t colon = header.find(':');
	if (colon == std::string::npos) return false;
	std::string name = lower(header.substr(0, colon));
	while (!name.empty() && name.back() == ' ') name.pop_back();
	return name == "authorization" || name == "cookie" || name == "proxy-authorization";
}

std::vector<std::string> redirect_headers(const std::string &from, const std::string &to,
		const std::vector<std::string> &headers) {
	if (origin(from) == origin(to)) return headers;
	std::vector<std::string> kept;
	for (const std::string &h : headers) {
		if (!is_credential_header(h)) kept.push_back(h);
	}
	return kept;
}

std::string for_log(const std::string &url) {
	size_t from, to;
	authority(url, from, to);
	size_t end = url.find_first_of("?#", to);
	if (end == std::string::npos) end = url.size();
	const std::string path = url.substr(to, end - to);
	std::string out = origin(url);
	const size_t last = path.rfind('/');
	if (last == std::string::npos || last + 1 == path.size()) return out + (path.size() > 1 ? "/…/" : path);
	return out + (last == 0 ? "/" : "/…/") + path.substr(last + 1);
}

} // namespace urls
