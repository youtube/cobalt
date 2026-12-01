#!/usr/bin/env bash
set -euo pipefail

REPO="${REPO:-oyugio/cobalt}"
BRANCH="${BRANCH:-27.lts.20}"
COBALT_VERSION="${COBALT_VERSION:-27.lts.20}"
PLATFORM="${PLATFORM:-android-arm}"
BUILD_TYPE="${BUILD_TYPE:-qa}"
FAST_BUILD="${FAST_BUILD:-true}"
NINJA_TIMEOUT="${NINJA_TIMEOUT:-10h}"
OUT_DIR="out/${PLATFORM}_${BUILD_TYPE}"

export DEPOT_TOOLS_UPDATE=0
export DEPOT_TOOLS_BOOTSTRAP_PYTHON3=0

git config --global --add safe.directory '*'

# 1. Fork kaynağı (branding asset'leri buradan alınacak)
mkdir -p /work/cobalt
if [ ! -d /work/cobalt/.git ]; then
  git clone --depth=1 --branch "$BRANCH" "https://github.com/${REPO}.git" /work/cobalt
fi
cd /work/cobalt
git checkout -f "$BRANCH"
git pull --ff-only origin "$BRANCH" || true
FORK_SHA="$(git rev-parse HEAD)"

# 2. Depot tools + gclient
cat > /work/.gclient <<EOF_GCLIENT
solutions = [
  {
    "name": "src",
    "url": "https://github.com/${REPO}.git",
    "deps_file": "DEPS",
    "managed": False,
    "custom_deps": {},
  },
]
target_os = ['android']
EOF_GCLIENT

# managed: False olduğu için src checkout'unu gclient oluşturmaz; biz hazırlıyoruz.
# gclient boş bir .git bırakabiliyor; HEAD doğrulayıp gerekiyorsa sıfırdan klonlayalım.
if ! git -C /work/src rev-parse --verify HEAD >/dev/null 2>&1; then
  rm -rf /work/src
  git clone --depth=1 --branch "$BRANCH" "https://github.com/${REPO}.git" /work/src
fi

cd /work
gclient sync --no-history

# 3. src'i upstream 27.lts.20 tag'ine sabitle
cd /work/src
git remote remove cobalt-upstream 2>/dev/null || true
git remote add cobalt-upstream https://github.com/youtube/cobalt.git
if git ls-remote --exit-code --heads cobalt-upstream "${COBALT_VERSION}" >/dev/null 2>&1; then
  git fetch --no-tags --depth=1 cobalt-upstream \
    "+refs/heads/${COBALT_VERSION}:refs/remotes/cobalt-upstream/${COBALT_VERSION}"
else
  git fetch --no-tags --depth=1 cobalt-upstream \
    "+refs/tags/${COBALT_VERSION}:refs/remotes/cobalt-upstream/${COBALT_VERSION}"
fi
git checkout -f --detach "refs/remotes/cobalt-upstream/${COBALT_VERSION}"
cd /work
if git -C /work/src diff --quiet "$FORK_SHA" HEAD -- DEPS; then
  echo "====> DEPS unchanged from fork; skipping second gclient sync"
else
  echo "====> DEPS changed; re-syncing dependencies"
  gclient sync --no-history
fi
cd /work/src

# 4. TizenTube branding asset'leri
git fetch --no-tags --depth=1 "https://github.com/${REPO}.git" "$FORK_SHA"
RESTORED=0
for asset in \
  cobalt/shell/android/java/res/drawable-xhdpi/app_banner.png \
  cobalt/shell/android/java/res/mipmap-hdpi/ic_app.png \
  cobalt/shell/android/java/res/mipmap-mdpi/ic_app.png \
  cobalt/shell/android/java/res/mipmap-xhdpi/ic_app.png \
  cobalt/shell/android/java/res/mipmap-xxhdpi/ic_app.png \
  cobalt/shell/android/java/res/mipmap-xxxhdpi/ic_app.png
do
  if git cat-file -e "FETCH_HEAD:$asset" 2>/dev/null; then
    git checkout FETCH_HEAD -- "$asset"
    RESTORED=$((RESTORED + 1))
  else
    echo "====> Skipping missing branding asset: $asset"
  fi
done
echo "====> Restored ${RESTORED} branding asset(s)"

# 5. BUILD.gn resource list
python3 - <<'PY'
from pathlib import Path

path = Path("cobalt/shell/android/BUILD.gn")
text = path.read_text(encoding="utf-8")
anchor_branding = '    "java/res/values/colors.xml",\n'
anchor_locales = '    "java/res/values/styles.xml",\n'
locales = [
    "java/res/values-de/strings.xml",
    "java/res/values-es/strings.xml",
    "java/res/values-fr/strings.xml",
    "java/res/values-it/strings.xml",
    "java/res/values-pl-rSP/strings.xml",
    "java/res/values-pl/strings.xml",
    "java/res/values-szl/strings.xml",
]
branding = [
    "java/res/drawable-xhdpi/app_banner.png",
    "java/res/mipmap-hdpi/ic_app.png",
    "java/res/mipmap-mdpi/ic_app.png",
    "java/res/mipmap-xhdpi/ic_app.png",
    "java/res/mipmap-xxhdpi/ic_app.png",
    "java/res/mipmap-xxxhdpi/ic_app.png",
]
if text.count(anchor_branding) != 1 or text.count(anchor_locales) != 1:
    raise SystemExit("ERROR: expected exactly one insertion anchor in BUILD.gn")
missing_locales = [
    entry for entry in locales
    if (path.parent / entry).is_file() and f'"{entry}"' not in text
]
missing_branding = [
    entry for entry in branding
    if (path.parent / entry).is_file() and f'"{entry}"' not in text
]
if not missing_locales and not missing_branding:
    print("====> No undeclared existing resources found; skipping patch.")
else:
    if missing_branding:
        text = text.replace(
            anchor_branding,
            "".join(f'    "{entry}",\n' for entry in missing_branding) + anchor_branding,
        )
    if missing_locales:
        text = text.replace(
            anchor_locales,
            anchor_locales + "".join(f'    "{entry}",\n' for entry in missing_locales),
        )
    path.write_text(text, encoding="utf-8")
    print(f"====> Added {len(missing_locales) + len(missing_branding)} resource(s)")
PY

# 6. CSP allowlist
CSP_FILE=""
for candidate in \
  third_party/blink/renderer/core/frame/csp/content_security_policy.cc \
  cobalt/csp/directive_list.cc
do
  if [ -f "$candidate" ]; then CSP_FILE="$candidate"; break; fi
done
if [ -n "$CSP_FILE" ]; then
  DOMAINS=(
    sponsorblock.inf.re
    sponsor.ajay.app
    dearrow-thumb.ajay.app
    cdn.jsdelivr.net
  )
  MISSING=0
  for d in "${DOMAINS[@]}"; do
    if ! grep -qF "\"$d\"" "$CSP_FILE"; then MISSING=1; break; fi
  done
  if [ "$MISSING" -ne 0 ]; then
    python3 - "$CSP_FILE" "${DOMAINS[@]}" <<'PY'
import sys
from pathlib import Path

path = Path(sys.argv[1])
domains = sys.argv[2:]
text = path.read_text(encoding="utf-8")
missing = [d for d in domains if f'"{d}"' not in text]
if not missing:
    sys.exit(0)
if "kAllowList" in text:
    out, inserted = [], False
    for line in text.splitlines(keepends=True):
        out.append(line)
        if not inserted and "kAllowList" in line and "{" in line:
            indent = line[: len(line) - len(line.lstrip(" "))] + "    "
            for d in missing:
                out.append(f'{indent}"{d}",\n')
            inserted = True
    if not inserted:
        sys.exit(f"ERROR: kAllowList opening line not found in {path}")
    text = "".join(out)
elif "AllowFromSource(" in text:
    entries = "\n".join(f'    "{d}",' for d in missing)
    block = (
        "\n  static const char* const kAllowList[] = {\n"
        f"{entries}\n"
        "  };\n"
        "  for (const char* host : kAllowList) {\n"
        "    if (url.Host() == host)\n"
        "      return true;\n"
        "  }\n"
    )
    anchor_pos = text.find("ContentSecurityPolicy::AllowFromSource(")
    if anchor_pos == -1:
        anchor_pos = text.find("AllowFromSource(")
    idx = text.find("{", anchor_pos)
    if idx != -1:
        text = text[: idx + 1] + block + text[idx + 1 :]
path.write_text(text, encoding="utf-8")
PY
    echo "====> CSP allowlist patched in $CSP_FILE"
  else
    echo "====> CSP allowlist already present"
  fi
else
  echo "====> CSP target file not found; skipping"
fi

# 7. Userscript injection
DOC_FILE=""
for candidate in \
  third_party/blink/renderer/core/dom/document.cc \
  cobalt/dom/document.cc
do
  if [ -f "$candidate" ]; then DOC_FILE="$candidate"; break; fi
done
SCRIPT_URL="https://cdn.jsdelivr.net/npm/@foxreis/tizentube/dist/userScript.js"
if [ -n "$DOC_FILE" ] && ! grep -qF "$SCRIPT_URL" "$DOC_FILE" && ! grep -qF "tizentube-userscript" "$DOC_FILE"; then
  python3 - "$DOC_FILE" "$SCRIPT_URL" <<'PY'
import sys
from pathlib import Path

path = Path(sys.argv[1])
url = sys.argv[2]
text = path.read_text(encoding="utf-8")
anchor = None
for candidate_anchor in ("Document::ImplicitClose()", "DispatchOnLoadEvent()"):
    pos = text.find(candidate_anchor)
    if pos != -1:
        brace_pos = text.find("{", pos)
        if brace_pos != -1:
            anchor = brace_pos + 1
            break
if anchor is None:
    sys.exit("ERROR: target anchor not found in document.cc")
snippet = f"""  // TizenTube userscript injection
  if (!getElementById(AtomicString("tizentube-userscript"))) {{
    Element* script_el = CreateRawElement(html_names::kScriptTag);
    script_el->setAttribute(html_names::kIdAttr, AtomicString("tizentube-userscript"));
    script_el->setAttribute(html_names::kAsyncAttr, AtomicString("true"));
    script_el->setAttribute(html_names::kSrcAttr, AtomicString("{url}"));
    if (head()) {{
      head()->AppendChild(script_el);
    }} else if (documentElement()) {{
      documentElement()->AppendChild(script_el);
    }}
  }}
"""
path.write_text(text[:anchor] + snippet + text[anchor:], encoding="utf-8")
PY
  echo "====> Userscript injected into $DOC_FILE"
else
  echo "====> Userscript injection already present or target not found; skipping"
fi

# 7b. Clang 21 compiler-rt pragma workaround
CRT_FILE=""
for candidate in \
  "third_party/compiler-rt/src/lib/builtins/atomic.c" \
  "third_party/compiler-rt/lib/builtins/atomic.c"
do
  if [ -f "$candidate" ]; then
    CRT_FILE="$candidate"
    break
  fi
done
if [ -z "$CRT_FILE" ]; then
  echo "====> compiler-rt atomic.c not found; skipping pragma workaround"
elif grep -qF 'TizenTube compiler-rt pragma workaround' "$CRT_FILE"; then
  echo "====> compiler-rt pragma workaround already present; skipping"
else
  python3 - "$CRT_FILE" <<'PY'
import sys
from pathlib import Path

path = Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
marker = (
    "// TizenTube compiler-rt pragma workaround\n"
    '#pragma clang diagnostic ignored "-Wignored-pragmas"\n'
)
path.write_text(marker + text, encoding="utf-8")
PY
  echo "====> Patched $CRT_FILE"
fi

# 7c. Clang 21 availability pragma workaround
MARKER='TizenTube Clang 21 availability pragma workaround'
for TARGET_FILE in \
  gpu/command_buffer/service/image_reader_gl_owner.cc \
  media/gpu/android/ndk_audio_encoder.cc \
  media/gpu/android/ndk_media_codec_wrapper_unittest.cc \
  media/gpu/android/ndk_video_encode_accelerator.cc \
  media/gpu/android/ndk_video_encode_accelerator_tests.cc
do
  if [ ! -f "$TARGET_FILE" ]; then
    echo "====> $TARGET_FILE not found; skipping pragma workaround"
    continue
  fi
  if grep -qF "$MARKER" "$TARGET_FILE"; then
    echo "====> availability pragma workaround already present in $TARGET_FILE; skipping"
    continue
  fi
  python3 - "$TARGET_FILE" <<'PY'
import re
import sys
from pathlib import Path

path = Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
marker = (
    "// TizenTube Clang 21 availability pragma workaround\n"
    "// DEFAULT_REQUIRES_ANDROID_API does not expand in #pragma clang\n"
    "// attribute push with Clang 21. Removing the pair leaves only\n"
    "// non-fatal -Wunguarded-availability warnings in fast builds.\n"
)
push_re = re.compile(
    r"^[ \t]*#pragma clang attribute push DEFAULT_REQUIRES_ANDROID_API"
    r"\([^\n]*?(?:\n[ \t]+[^\n]*)?\)[ \t]*\r?\n",
    re.MULTILINE,
)
pop_re = re.compile(r"^[ \t]*#pragma clang attribute pop[ \t]*\r?\n", re.MULTILINE)
pushes = push_re.findall(text)
pops = pop_re.findall(text)
if not pushes:
    print(f"No availability pragma found in {path}; nothing to patch.")
    sys.exit(0)
if len(pushes) != 1 or len(pops) != 1:
    sys.exit(
        f"ERROR: unexpected pragma counts in {path}: "
        f"push={len(pushes)} pop={len(pops)}"
    )
text = push_re.sub(marker, text, count=1)
text = pop_re.sub("", text, count=1)
path.write_text(text, encoding="utf-8")
PY
  echo "====> Removed availability pragmas in $TARGET_FILE"
done

# 8. Keystore
mkdir -p ~/.android
keytool -genkey -v -keystore ~/.android/debug.keystore \
  -storepass android -alias androiddebugkey -keypass android \
  -keyalg RSA -keysize 2048 -validity 10000 \
  -dname "C=US, O=Android, CN=Android Debug" >/dev/null 2>&1 || true
for d in "$HOME" /work /work/src /work/src/out "/work/src/${OUT_DIR}"; do
  mkdir -p "$d/.android" 2>/dev/null || true
  cp ~/.android/debug.keystore "$d/.android/debug.keystore" 2>/dev/null || true
done

# 9. GN + Ninja
export CCACHE_DIR=/ccache
export CCACHE_MAXSIZE=10G
export CCACHE_COMPRESS=true
export CCACHE_COMPRESSLEVEL=1
export CCACHE_COMPILERCHECK=content
export CCACHE_SLOPPINESS=time_macros,include_file_mtime,include_file_ctime,file_macro
export CCACHE_BASEDIR=/work/src
export CCACHE_NOHASHDIR=true
export CCACHE_NOCPP2=true
ccache -M 10G
ccache -s

python3 cobalt/build/gn.py -p "$PLATFORM" -c "$BUILD_TYPE" --no-rbe
if [ "$FAST_BUILD" = "true" ]; then
  sed -i -E 's/symbol_level = [0-9]+/symbol_level = 0/g' "${OUT_DIR}/args.gn"
  grep -q 'blink_symbol_level' "${OUT_DIR}/args.gn" && \
    sed -i -E 's/blink_symbol_level = [0-9]+/blink_symbol_level = 0/g' "${OUT_DIR}/args.gn" || \
    echo 'blink_symbol_level = 0' >> "${OUT_DIR}/args.gn"
  grep -q 'use_thin_lto' "${OUT_DIR}/args.gn" && \
    sed -i -E 's/use_thin_lto = (true|false)/use_thin_lto = false/g' "${OUT_DIR}/args.gn" || \
    echo 'use_thin_lto = false' >> "${OUT_DIR}/args.gn"
  grep -q 'treat_warnings_as_errors' "${OUT_DIR}/args.gn" && \
    sed -i -E 's/treat_warnings_as_errors = (true|false)/treat_warnings_as_errors = false/g' "${OUT_DIR}/args.gn" || \
    echo 'treat_warnings_as_errors = false' >> "${OUT_DIR}/args.gn"
fi
sed -i '/cc_wrapper/d' "${OUT_DIR}/args.gn"
echo 'cc_wrapper = "ccache"' >> "${OUT_DIR}/args.gn"
gn gen "$OUT_DIR"
if [ "$FAST_BUILD" = "true" ]; then
  echo "====> Suppressing noisy Clang 21 warnings in generated ninja files..."
  for NINJA_FILE in "${OUT_DIR}/toolchain.ninja" "${OUT_DIR}/build.ninja"; do
    if [ -f "$NINJA_FILE" ]; then
      sed -i \
        -e 's/-Wunreachable-code-aggressive/-Wno-unreachable-code-aggressive/g' \
        -e 's/-Wunguarded-availability/-Wno-unguarded-availability/g' \
        "$NINJA_FILE"
    fi
  done
fi
cat "${OUT_DIR}/args.gn"

set +e
timeout "$NINJA_TIMEOUT" ninja -C "$OUT_DIR" -j "$(nproc)" cobalt_apk
NINJA_EXIT=$?
set -e
ccache -s
if [ "$NINJA_EXIT" -ne 0 ]; then
  echo "ERROR: ninja exited with ${NINJA_EXIT}"
  exit "$NINJA_EXIT"
fi

APK="$(find "$OUT_DIR" -type f -name 'Cobalt.apk' | head -n 1)"
if [ -z "$APK" ]; then
  APK="$(find "$OUT_DIR" -type f -name '*.apk' | head -n 1)"
fi
if [ -z "$APK" ]; then
  echo "ERROR: no APK found in $OUT_DIR"
  exit 1
fi
echo "====> Using APK: $APK"
cp "$APK" /out/Cobalt.apk
echo "====> APK copied to /out/Cobalt.apk ($(stat -c %s /out/Cobalt.apk) bytes)"
