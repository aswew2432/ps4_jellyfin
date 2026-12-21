// URL helpers for the HTTP backends: redirect validation/resolution, which
// headers may follow a redirect, and how URLs appear in the log.
#pragma once

#include <string>
#include <vector>

namespace urls {

// Accept only bounded HTTP(S) URLs without user-info, whitespace, controls, or
// backslashes. Suitable for passing to libSceHttp.
bool is_http_url(const std::string &url);

// Resolve an HTTP Location value against its request URL. Empty means invalid.
std::string resolve_redirect(const std::string &base, const std::string &location);

// "scheme://host[:port]", lowercased, without any "user:pass@".
std::string origin(const std::string &url);

// Authorization, Cookie and Proxy-Authorization ("Name: value"). Like browsers
// and curl, the app drops these when a redirect leaves the original origin.
bool is_credential_header(const std::string &header);

// `headers` for a request to `to` that was redirected from `from`: all of them
// on the same origin, else all but the credential headers.
std::vector<std::string> redirect_headers(const std::string &from, const std::string &to,
		const std::vector<std::string> &headers);

// The URL as it may appear in the log: origin and last path segment only.
// Debrid links and add-on URLs carry account keys in the path or the query.
std::string for_log(const std::string &url);

} // namespace urls
