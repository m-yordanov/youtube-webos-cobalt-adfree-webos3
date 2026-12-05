// Runtime compatibility for StarfishMediaAPIs across webOS generations.
//
// The SDK header describes the webOS 4+ libplayerAPIs. webOS 3.x (e.g. LG
// UH600V, firmware 04.x, webos_release 2.2.3) ships an older library that
//   * has no Load(payload, callback, user_data) overload, only
//     Load(payload, callback) whose callback carries no user data,
//   * exports Feed() returning the pre-C++11 (copy-on-write) std::string,
//     i.e. _ZN17StarfishMediaAPIs4FeedEPKc instead of ...FeedB5cxx11EPKc,
//   * has neither setHdrInfo() nor setVolume().
// Binding those symbols directly makes the dynamic linker abort Cobalt with
// "symbol lookup error" the first time a video is loaded.
//
// This file defines the four affected members in the executable itself. Each
// definition looks up the library's own implementation with RTLD_NEXT and
// forwards to it when present (webOS 4+ behaviour is unchanged); otherwise it
// falls back to the legacy entry point or a safe default.

#include <dlfcn.h>

#include <starfish-media-pipeline/StarfishMediaAPIs.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace {

using DataCallback = void (*)(int, int64_t, const char*, void*);
using LegacyCallback = void (*)(int, int64_t, const char*);

// Non-virtual member functions are called with |this| as the first argument.
// A by-value class result is returned through a hidden pointer passed before
// |this| (Itanium/ARM C++ ABI), which the CowString signature spells out.
using LoadWithDataFn = bool (*)(StarfishMediaAPIs*, const char*, DataCallback,
                                void*);
using LoadLegacyFn = bool (*)(StarfishMediaAPIs*, const char*, LegacyCallback);
using FeedCxx11Fn = std::string (*)(StarfishMediaAPIs*, const char*);
struct CowString {
  char* data;  // The only member of a copy-on-write std::string.
};
using FeedCowFn = void (*)(CowString*, StarfishMediaAPIs*, const char*);
using CowStringDestructorFn = void (*)(CowString*);
using StringCallFn = bool (*)(StarfishMediaAPIs*, const char*);

template <typename Fn>
Fn Resolve(void* handle, const char* name) {
  void* symbol = dlsym(handle, name);
  Fn fn = nullptr;
  static_assert(sizeof(fn) == sizeof(symbol), "function pointer size");
  std::memcpy(&fn, &symbol, sizeof(fn));
  return fn;
}

struct StarfishEntryPoints {
  LoadWithDataFn load_with_data = Resolve<LoadWithDataFn>(
      RTLD_NEXT, "_ZN17StarfishMediaAPIs4LoadEPKcPFvixS1_PvES2_");
  LoadLegacyFn load_legacy = Resolve<LoadLegacyFn>(
      RTLD_NEXT, "_ZN17StarfishMediaAPIs4LoadEPKcPFvixS1_E");
  FeedCxx11Fn feed_cxx11 =
      Resolve<FeedCxx11Fn>(RTLD_NEXT, "_ZN17StarfishMediaAPIs4FeedB5cxx11EPKc");
  FeedCowFn feed_cow =
      Resolve<FeedCowFn>(RTLD_NEXT, "_ZN17StarfishMediaAPIs4FeedEPKc");
  // std::basic_string<char> (old ABI) destructor from the process-wide
  // libstdc++, the same instance libplayerAPIs allocated the string with.
  CowStringDestructorFn cow_destructor =
      Resolve<CowStringDestructorFn>(RTLD_DEFAULT, "_ZNSsD1Ev");
  StringCallFn set_hdr_info =
      Resolve<StringCallFn>(RTLD_NEXT, "_ZN17StarfishMediaAPIs10setHdrInfoEPKc");
  StringCallFn set_volume =
      Resolve<StringCallFn>(RTLD_NEXT, "_ZN17StarfishMediaAPIs9setVolumeEPKc");

  StarfishEntryPoints() {
    std::fprintf(stderr,
                 "[ytaf-starfish] Load(user data)=%s Load(legacy)=%s "
                 "Feed(cxx11)=%s Feed(cow)=%s cow-dtor=%s setHdrInfo=%s "
                 "setVolume=%s\n",
                 load_with_data ? "yes" : "no", load_legacy ? "yes" : "no",
                 feed_cxx11 ? "yes" : "no", feed_cow ? "yes" : "no",
                 cow_destructor ? "yes" : "no", set_hdr_info ? "yes" : "no",
                 set_volume ? "yes" : "no");
    std::fflush(stderr);
  }
};

const StarfishEntryPoints& EntryPoints() {
  static const StarfishEntryPoints entry_points;
  return entry_points;
}

// The legacy callback has no user data, so route it to the most recently
// loaded pipeline. Cobalt unloads a pipeline before loading the next one.
std::recursive_mutex g_legacy_route_mutex;
DataCallback g_legacy_route_callback = nullptr;
void* g_legacy_route_data = nullptr;

void LegacyCallbackTrampoline(int type, int64_t value, const char* text) {
  std::lock_guard<std::recursive_mutex> lock(g_legacy_route_mutex);
  DataCallback callback = g_legacy_route_callback;
  void* data = g_legacy_route_data;
  if (callback) {
    callback(type, value, text, data);
  }
  // Nothing may reach a pipeline after it reported its unload; its owner is
  // free to destroy the callback context from here on.
  if (type == PF_EVENT_TYPE_STR_STATE_UPDATE__UNLOADCOMPLETED &&
      g_legacy_route_callback == callback && g_legacy_route_data == data) {
    g_legacy_route_callback = nullptr;
    g_legacy_route_data = nullptr;
  }
}

}  // namespace

bool StarfishMediaAPIs::Load(const char* payload,
                             void(callback)(int type,
                                            int64_t numValue,
                                            const char* strValue,
                                            void* data),
                             void* data) {
  const StarfishEntryPoints& entry_points = EntryPoints();
  if (entry_points.load_with_data) {
    return entry_points.load_with_data(this, payload, callback, data);
  }
  if (!entry_points.load_legacy) {
    std::fprintf(stderr, "[ytaf-starfish] no usable StarfishMediaAPIs::Load\n");
    return false;
  }
  {
    std::lock_guard<std::recursive_mutex> lock(g_legacy_route_mutex);
    g_legacy_route_callback = callback;
    g_legacy_route_data = data;
  }
  return entry_points.load_legacy(this, payload, &LegacyCallbackTrampoline);
}

std::string StarfishMediaAPIs::Feed(const char* payload) {
  const StarfishEntryPoints& entry_points = EntryPoints();
  if (entry_points.feed_cxx11) {
    return entry_points.feed_cxx11(this, payload);
  }
  if (!entry_points.feed_cow) {
    return std::string();
  }
  CowString result = {nullptr};
  entry_points.feed_cow(&result, this, payload);
  std::string copy = result.data ? std::string(result.data) : std::string();
  if (result.data && entry_points.cow_destructor) {
    entry_points.cow_destructor(&result);
  }
  return copy;
}

bool StarfishMediaAPIs::setHdrInfo(const char* message) {
  const StarfishEntryPoints& entry_points = EntryPoints();
  // Callers treat a rejection as "no HDR metadata applied".
  return entry_points.set_hdr_info ? entry_points.set_hdr_info(this, message)
                                   : false;
}

bool StarfishMediaAPIs::setVolume(const char* message) {
  const StarfishEntryPoints& entry_points = EntryPoints();
  // The shared A/V session fails playback when setVolume is rejected, so
  // report success where the platform has no per-pipeline volume control.
  return entry_points.set_volume ? entry_points.set_volume(this, message)
                                 : true;
}
