#!/usr/bin/env bash
# Host check for cobalt-platform/webos/arm/starfish_media_apis_compat.cc.
#
# The fakes spell int64_t as long long so their exported names match the
# 32-bit ARM mangling the compat layer looks up (int64_t is long on x86-64).
#
# Builds two fake libplayerAPIs variants and links the compat layer against
# each one:
#   legacy  - webOS 3.x shape: Load(payload, callback) only, Feed() returning
#             the copy-on-write std::string, no setHdrInfo/setVolume.
#   modern  - webOS 4+ shape: Load(payload, callback, data), Feed() returning
#             the C++11 std::string, setHdrInfo/setVolume present.
# Verifies forwarding, callback routing with user data, the COW Feed result
# and the defaults for missing members.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_file="$repo_root/cobalt-platform/webos/arm/starfish_media_apis_compat.cc"
cxx="${CXX:-c++}"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/include/starfish-media-pipeline"

# Minimal stand-in for the SDK header: same class name, member signatures and
# event constants the compat layer uses.
cat > "$work/include/starfish-media-pipeline/StarfishMediaAPIs.h" <<'EOF'
#pragma once
#include <cstdint>
#include <string>
class StarfishMediaAPIs {
 public:
  StarfishMediaAPIs(const char* uid = nullptr);
  ~StarfishMediaAPIs();
  std::string Feed(const char* payload);
  bool Load(const char* payload,
            void(callback)(int type, int64_t numValue, const char* strValue));
  bool Load(const char* payload,
            void(callback)(int type, int64_t numValue, const char* strValue,
                           void* data),
            void* data);
  bool setHdrInfo(const char* message);
  bool setVolume(const char* message);
 private:
  char padding[4096];
};
enum PF_EVENT_T {
  PF_EVENT_TYPE_STR_STATE_UPDATE__LOADCOMPLETED = 0x16,
  PF_EVENT_TYPE_STR_STATE_UPDATE__UNLOADCOMPLETED = 0x17,
  PF_EVENT_TYPE_STR_STATE_UPDATE__PLAYING = 0x1a,
  PF_EVENT_TYPE_STR_STATE_UPDATE__ENDOFSTREAM = 0x1c,
};
EOF

# Legacy library, compiled with the pre-C++11 std::string ABI.
cat > "$work/legacy.cc" <<'EOF'
#include <string>
class StarfishMediaAPIs {
 public:
  StarfishMediaAPIs(const char* uid);
  ~StarfishMediaAPIs();
  std::string Feed(const char* payload);
  bool Load(const char* payload, void (*callback)(int, long long, const char*));
 private:
  char padding[4096];
};
#include <map>
static std::map<const void*, void (*)(int, long long, const char*)> g_callbacks;
StarfishMediaAPIs::StarfishMediaAPIs(const char*) {}
StarfishMediaAPIs::~StarfishMediaAPIs() {}
std::string StarfishMediaAPIs::Feed(const char* payload) {
  return std::string("legacy-feed:") + payload;
}
bool StarfishMediaAPIs::Load(const char*,
                             void (*callback)(int, long long, const char*)) {
  g_callbacks[this] = callback;
  return true;
}
extern "C" void fake_fire(const void* api, int type, long long value,
                          const char* text) {
  auto it = g_callbacks.find(api);
  if (it != g_callbacks.end() && it->second) it->second(type, value, text);
}
extern "C" const char* fake_variant() { return "legacy"; }
EOF

cat > "$work/modern.cc" <<'EOF'
#include <string>
class StarfishMediaAPIs {
 public:
  StarfishMediaAPIs(const char* uid);
  ~StarfishMediaAPIs();
  std::string Feed(const char* payload);
  bool Load(const char* payload,
            void (*callback)(int, long long, const char*, void*), void* data);
  bool setHdrInfo(const char* message);
  bool setVolume(const char* message);
 private:
  char padding[4096];
};
#include <map>
#include <utility>
static std::map<const void*,
                std::pair<void (*)(int, long long, const char*, void*), void*>>
    g_callbacks;
StarfishMediaAPIs::StarfishMediaAPIs(const char*) {}
StarfishMediaAPIs::~StarfishMediaAPIs() {}
std::string StarfishMediaAPIs::Feed(const char* payload) {
  return std::string("modern-feed:") + payload;
}
bool StarfishMediaAPIs::Load(const char*,
                             void (*callback)(int, long long, const char*, void*),
                             void* data) {
  g_callbacks[this] = std::make_pair(callback, data);
  return true;
}
bool StarfishMediaAPIs::setHdrInfo(const char*) { return true; }
bool StarfishMediaAPIs::setVolume(const char*) { return false; }
extern "C" void fake_fire(const void* api, int type, long long value,
                          const char* text) {
  auto it = g_callbacks.find(api);
  if (it != g_callbacks.end() && it->second.first)
    it->second.first(type, value, text, it->second.second);
}
extern "C" const char* fake_variant() { return "modern"; }
EOF

cat > "$work/main.cc" <<'EOF'
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <starfish-media-pipeline/StarfishMediaAPIs.h>
extern "C" void fake_fire(const void* api, int type, long long value,
                          const char* text);
extern "C" const char* fake_variant();
struct Context { int calls = 0; int last_type = -1; long long last_value = 0; };
static void OnEvent(int type, int64_t value, const char*, void* data) {
  Context* context = static_cast<Context*>(data);
  ++context->calls;
  context->last_type = type;
  context->last_value = value;
}
int main() {
  const bool legacy = std::strcmp(fake_variant(), "legacy") == 0;
  // The webOS 3 library sends the state events one lower than the SDK.
  const int raw_load = legacy ? 0x15 : PF_EVENT_TYPE_STR_STATE_UPDATE__LOADCOMPLETED;
  const int raw_unload =
      legacy ? 0x16 : PF_EVENT_TYPE_STR_STATE_UPDATE__UNLOADCOMPLETED;
  StarfishMediaAPIs api;
  Context context;
  assert(api.Load("{}", OnEvent, &context));
  fake_fire(&api, raw_load, 42, "loaded");
  assert(context.calls == 1 && context.last_value == 42);
  assert(context.last_type == PF_EVENT_TYPE_STR_STATE_UPDATE__LOADCOMPLETED);
  for (int i = 0; i < 1000; ++i) {
    const std::string feed = api.Feed("x");
    assert(feed == (legacy ? "legacy-feed:x" : "modern-feed:x"));
  }
  assert(api.setHdrInfo("{}") == !legacy);
  // Missing setVolume must not fail playback; the modern fake rejects.
  assert(api.setVolume("{}") == legacy);
  // A second pipeline loads before the first reports its unload (seek
  // recreating the pipeline): each must keep receiving only its own events.
  {
    StarfishMediaAPIs next;
    Context next_context;
    assert(next.Load("{}", OnEvent, &next_context));
    fake_fire(&api, raw_unload, 7, "unloaded");
    assert(context.calls == 2 && context.last_value == 7);
    assert(context.last_type ==
           PF_EVENT_TYPE_STR_STATE_UPDATE__UNLOADCOMPLETED);
    assert(next_context.calls == 0);
    fake_fire(&next, raw_load, 11, "loaded");
    assert(next_context.calls == 1 && next_context.last_value == 11);
    assert(context.calls == 2);
    // A legacy pipeline that reported its unload is no longer routed.
    fake_fire(&api, 1, 9, "late");
    assert(context.calls == (legacy ? 2 : 3));
    fake_fire(&next, 1, 13, "still routed");
    assert(next_context.calls == 2 && next_context.last_value == 13);
    // Playing and end-of-stream follow the same shift; other types do not.
    fake_fire(&next, legacy ? 0x19 : PF_EVENT_TYPE_STR_STATE_UPDATE__PLAYING,
              14, "playing");
    assert(next_context.last_type == PF_EVENT_TYPE_STR_STATE_UPDATE__PLAYING);
    fake_fire(&next,
              legacy ? 0x1b : PF_EVENT_TYPE_STR_STATE_UPDATE__ENDOFSTREAM, 15,
              "eos");
    assert(next_context.last_type ==
           PF_EVENT_TYPE_STR_STATE_UPDATE__ENDOFSTREAM);
    fake_fire(&next, 0x12, 16, "error");
    assert(next_context.last_type == 0x12);
  }
  // Many loads without unloads must keep routing the newest pipelines.
  for (int i = 0; i < 40; ++i) {
    StarfishMediaAPIs extra;
    Context extra_context;
    assert(extra.Load("{}", OnEvent, &extra_context));
    fake_fire(&extra, 1, i, "extra");
    assert(extra_context.calls == 1 && extra_context.last_value == i);
  }
  std::printf("OK   %s libplayerAPIs\n", fake_variant());
  return 0;
}
EOF

flags=(-std=c++14 -Wall -Wextra -Werror -fPIC)
mkdir -p "$work/legacy" "$work/modern"
"$cxx" "${flags[@]}" -D_GLIBCXX_USE_CXX11_ABI=0 -shared "$work/legacy.cc" \
  -o "$work/legacy/libplayerAPIs.so"
"$cxx" "${flags[@]}" -shared "$work/modern.cc" -o "$work/modern/libplayerAPIs.so"

for variant in legacy modern; do
  "$cxx" "${flags[@]}" -I"$work/include" "$source_file" "$work/main.cc" \
    -Wl,--no-as-needed -L"$work/$variant" -lplayerAPIs -ldl \
    -Wl,-rpath,"$work/$variant" -o "$work/test-$variant"
  "$work/test-$variant"
done

echo "StarfishMediaAPIs compatibility checks passed."
