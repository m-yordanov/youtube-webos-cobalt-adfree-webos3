#!/usr/bin/env bash
# Host check for cobalt-platform/webos/arm/get_home_directory.cc.
#
# Compiles the webOS storage-home resolver against minimal Starboard stubs and
# verifies the fallback order: writable HOME, packaged <app>/storage, then a
# tmpfs directory when nothing persistent is writable. Runs in seconds, so the
# long Cobalt build fails early when this file does not compile.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_file="$repo_root/cobalt-platform/webos/arm/get_home_directory.cc"
cxx="${CXX:-c++}"

if [[ "$(id -u)" == "0" ]]; then
  echo "Run this check as a non-root user; root can write everywhere." >&2
  exit 2
fi

work="$(mktemp -d)"
trap 'chmod -R u+w "$work" 2>/dev/null || true; rm -rf "$work"' EXIT

mkdir -p "$work/stubs/starboard/common" "$work/stubs/starboard/shared/nouser"
cat > "$work/stubs/starboard/common/log.h" <<'EOF'
#pragma once
EOF
cat > "$work/stubs/starboard/common/string.h" <<'EOF'
#pragma once
#include <cstring>
namespace starboard {
inline int strlcpy(char* dst, const char* src, int size) {
  int len = static_cast<int>(std::strlen(src));
  if (size > 0) {
    int n = len < size - 1 ? len : size - 1;
    std::memcpy(dst, src, n);
    dst[n] = '\0';
  }
  return len;
}
}  // namespace starboard
EOF
cat > "$work/stubs/starboard/configuration_constants.h" <<'EOF'
#pragma once
#include <cstdint>
const int32_t kSbFileMaxPath = 4096;
EOF
cat > "$work/stubs/starboard/shared/nouser/user_internal.h" <<'EOF'
#pragma once
typedef struct SbUserPrivate* SbUser;
inline SbUser SbUserGetCurrent() { return reinterpret_cast<SbUser>(1); }
namespace starboard {
namespace shared {
namespace nouser {
bool GetHomeDirectory(SbUser user, char* out_path, int path_size);
}  // namespace nouser
}  // namespace shared
}  // namespace starboard
EOF
cat > "$work/main.cc" <<'EOF'
#include <cstdio>
#include "starboard/shared/nouser/user_internal.h"
int main() {
  char path[4096];
  if (!starboard::shared::nouser::GetHomeDirectory(SbUserGetCurrent(), path,
                                                    sizeof(path))) {
    return 1;
  }
  std::printf("%s\n", path);
  return 0;
}
EOF

mkdir -p "$work/app"
"$cxx" -std=c++14 -Wall -Wextra -I"$work/stubs" "$source_file" "$work/main.cc" \
  -o "$work/app/cobalt"

run_case() {
  local name="$1" expected="$2"
  shift 2
  local out
  out="$(env "$@" APPID=ytaf.home.test "$work/app/cobalt" 2>"$work/$name.log")"
  if [[ "$out" != "$expected" ]]; then
    echo "FAIL $name: expected '$expected', got '$out'" >&2
    cat "$work/$name.log" >&2
    exit 1
  fi
  grep -q '^\[ytaf-storage\] uid=' "$work/$name.log"
  echo "OK   $name -> $out"
}

mkdir -p "$work/home"
run_case writable-home "$work/home" HOME="$work/home"

mkdir -p "$work/app/storage"
run_case packaged-storage "$work/app/storage" HOME=/

rmdir "$work/app/storage"
chmod a-w "$work/app"
tmp_target="${TMPDIR:-/tmp}"
if [[ "$tmp_target" == "/tmp" ]]; then
  expected="/tmp/ytaf.home.test-storage"
else
  expected="$tmp_target/ytaf.home.test-storage"
fi
rm -rf "$expected"
run_case tmp-fallback "$expected" HOME=/
rm -rf "$expected"

echo "webOS storage fallback checks passed."
