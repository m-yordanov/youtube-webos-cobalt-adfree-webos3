// Starboard home directory for jailed webOS apps.
//
// Cobalt keeps its whole savegame (cookies, local storage and therefore the
// YouTube sign-in) at <home>/.starboard.storage and writes it atomically via a
// temporary file next to it, so the home directory itself must be writable.
//
// In webOS Developer Mode the jail sets HOME=/media/developer (root:root 0775)
// while the app runs as an unprivileged uid in group 5000. Cobalt then cannot
// save anything: every launch starts signed out, and the devel build aborts on
// CHECK(false) in savegame_thread.cc. Rooted installs usually have a writable
// HOME and keep using it unchanged.
//
// When HOME is not writable, fall back to the packaged <app dir>/storage
// directory, which the IPK ships as root:5000 0775.
//
// Older firmware (webOS 3.x Developer Mode) may run the app with a uid/gid
// that cannot write either location. Cobalt then aborts on the savegame CHECK
// as soon as YouTube writes cookies, e.g. when a signed-in user opens a video.
// Keep trying further candidates (creating them if needed) and finally fall
// back to a tmpfs directory: storage that survives until the next full power
// cycle is far better than a crash. Every decision is printed to stderr with
// fprintf so it is still visible in gold builds, where SB_LOG is compiled out.

#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <string>
#include <utility>
#include <vector>

#include "starboard/common/log.h"
#include "starboard/common/string.h"
#include "starboard/configuration_constants.h"
#include "starboard/shared/nouser/user_internal.h"

namespace starboard {
namespace shared {
namespace nouser {
namespace {

bool IsWritableDirectory(const std::string& path) {
  return !path.empty() && access(path.c_str(), W_OK | X_OK) == 0;
}

void LogIdentity() {
  gid_t groups[32];
  int group_count = getgroups(32, groups);
  std::string group_list;
  for (int i = 0; i < group_count; ++i) {
    group_list += (i ? "," : "") + std::to_string(groups[i]);
  }
  std::fprintf(stderr,
               "[ytaf-storage] uid=%d euid=%d gid=%d egid=%d groups=%s\n",
               static_cast<int>(getuid()), static_cast<int>(geteuid()),
               static_cast<int>(getgid()), static_cast<int>(getegid()),
               group_list.c_str());
}

void LogCandidate(const char* label, const std::string& path) {
  if (path.empty()) {
    std::fprintf(stderr, "[ytaf-storage] %s: <none>\n", label);
    return;
  }
  struct stat st;
  if (stat(path.c_str(), &st) != 0) {
    std::fprintf(stderr, "[ytaf-storage] %s: %s missing (%s)\n", label,
                 path.c_str(), strerror(errno));
    return;
  }
  const bool writable = access(path.c_str(), W_OK | X_OK) == 0;
  const int access_errno = writable ? 0 : errno;
  std::fprintf(stderr,
               "[ytaf-storage] %s: %s owner=%d:%d mode=%o writable=%s%s%s\n",
               label, path.c_str(), static_cast<int>(st.st_uid),
               static_cast<int>(st.st_gid),
               static_cast<unsigned>(st.st_mode & 07777),
               writable ? "yes" : "no", writable ? "" : " ",
               writable ? "" : strerror(access_errno));
}

// Returns true when |path| exists (or could be created) and is writable.
bool EnsureWritableDirectory(const char* label, const std::string& path) {
  if (path.empty()) {
    return false;
  }
  if (mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
    std::fprintf(stderr, "[ytaf-storage] %s: cannot create %s (%s)\n", label,
                 path.c_str(), strerror(errno));
    return false;
  }
  LogCandidate(label, path);
  return IsWritableDirectory(path);
}

std::string GetConfiguredHome() {
  const char* home = getenv("HOME");
  if (home && *home) {
    return home;
  }
  struct passwd passwd;
  std::vector<char> buffer(kSbFileMaxPath * 4);
  struct passwd* pw_result = NULL;
  if (getpwuid_r(getuid(), &passwd, buffer.data(), buffer.size(),
                 &pw_result) == 0 &&
      pw_result && passwd.pw_dir) {
    return passwd.pw_dir;
  }
  return std::string();
}

std::string GetAppDirectory() {
  char exe_path[PATH_MAX];
  ssize_t length = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
  if (length <= 0) {
    return std::string();
  }
  exe_path[length] = '\0';
  std::string app_dir(exe_path);
  size_t slash = app_dir.rfind('/');
  if (slash == std::string::npos || slash == 0) {
    return std::string();
  }
  return app_dir.substr(0, slash);
}

std::string GetAppId(const std::string& app_dir) {
  const char* env_app_id = getenv("APPID");
  if (env_app_id && *env_app_id && !strchr(env_app_id, '/')) {
    return env_app_id;
  }
  size_t slash = app_dir.rfind('/');
  std::string id =
      slash == std::string::npos ? app_dir : app_dir.substr(slash + 1);
  return id.empty() ? std::string("youtube.leanback.v4") : id;
}

std::string ResolveHomeDirectory() {
  LogIdentity();
  const std::string home = GetConfiguredHome();
  LogCandidate("HOME", home);
  if (IsWritableDirectory(home)) {
    std::fprintf(stderr, "[ytaf-storage] using HOME %s\n", home.c_str());
    return home;
  }

  const std::string app_dir = GetAppDirectory();
  const std::string app_id = GetAppId(app_dir);
  const std::string packaged =
      app_dir.empty() ? std::string() : app_dir + "/storage";

  // Persistent candidates first, then tmpfs as the last resort.
  std::vector<std::pair<const char*, std::string>> candidates;
  candidates.emplace_back("packaged", packaged);
  candidates.emplace_back("developer-temp", "/media/developer/temp/" + app_id);
  const char* tmpdir = getenv("TMPDIR");
  if (tmpdir && *tmpdir && strcmp(tmpdir, "/tmp") != 0) {
    candidates.emplace_back("TMPDIR",
                            std::string(tmpdir) + "/" + app_id + "-storage");
  }
  candidates.emplace_back("tmp", "/tmp/" + app_id + "-storage");

  for (const auto& candidate : candidates) {
    if (EnsureWritableDirectory(candidate.first, candidate.second)) {
      std::fprintf(stderr, "[ytaf-storage] using %s %s\n", candidate.first,
                   candidate.second.c_str());
      std::fflush(stderr);
      return candidate.second;
    }
  }
  std::fprintf(stderr,
               "[ytaf-storage] no writable storage directory; keeping HOME %s "
               "(sign-in will not persist)\n",
               home.c_str());
  std::fflush(stderr);
  return home;
}

}  // namespace

bool GetHomeDirectory(SbUser user, char* out_path, int path_size) {
  if (user != SbUserGetCurrent()) {
    return false;
  }
  static const std::string home_directory = ResolveHomeDirectory();
  if (home_directory.empty()) {
    return false;
  }
  starboard::strlcpy(out_path, home_directory.c_str(), path_size);
  return true;
}

}  // namespace nouser
}  // namespace shared
}  // namespace starboard
