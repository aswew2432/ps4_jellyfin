// In-app update check against this project's GitHub tags. Source-only: it
// never downloads or installs anything, it only reports that a newer tagged
// version exists so the user can update themselves.
#pragma once

#include <string>

namespace update {

// Repo this build belongs to (owner/name).
inline const char *REPO_OWNER = "aswew2432";
inline const char *REPO_NAME = "ps4_jellyfin";
inline const char *REPO_URL = "https://github.com/aswew2432/ps4_jellyfin";

// Starts the check once (GitHub tags API over HTTPS). Safe to call anytime.
void start();
// The newest version tag seen if it is newer than this build, else "".
std::string available();

} // namespace update
