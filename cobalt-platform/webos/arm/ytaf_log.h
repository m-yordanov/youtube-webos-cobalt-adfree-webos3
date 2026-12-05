// Diagnostics that survive gold builds.
//
// Gold builds compile SB_LOG away, which leaves nothing to debug video
// playback on a TV with. A platform source that includes this header after
// its other includes gets SB_LOG redirected to stderr, which the starterless
// launcher appends to /tmp/cobalt-starterless.log, tagged "[ytaf-video]".

#ifndef STARBOARD_WEBOS_ARM_YTAF_LOG_H_
#define STARBOARD_WEBOS_ARM_YTAF_LOG_H_

#include <cstdio>
#include <sstream>
#include <string>

namespace starboard {
namespace shared {
namespace webos {

class YtafLogLine {
 public:
  explicit YtafLogLine(const char* severity) : severity_(severity) {}
  ~YtafLogLine() {
    const std::string text = stream_.str();
    std::fprintf(stderr, "[ytaf-video] %s: %s\n", severity_, text.c_str());
    std::fflush(stderr);
  }
  std::ostream& stream() { return stream_; }

 private:
  const char* severity_;
  std::ostringstream stream_;
};

}  // namespace webos
}  // namespace shared
}  // namespace starboard

#ifdef SB_LOG
#undef SB_LOG
#endif
#define SB_LOG(severity) \
  ::starboard::shared::webos::YtafLogLine(#severity).stream()

#endif  // STARBOARD_WEBOS_ARM_YTAF_LOG_H_
