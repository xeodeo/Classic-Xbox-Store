#!/usr/bin/env bash
# Builds the store with RXDK (clang, picolibc, libc++): build/rxdk/out/Release.
# RXDK supplies the C/C++ runtime and the XBE entry point, so src/runtime and
# the PE patch scripts of the CMake build are not used.
#
# usage: scripts/build_rxdk.sh [Release|Debug]
# needs: the RXDK environment (. <folder>/env.sh, from scripts/install_rxdk.sh <folder>), python3
set -euo pipefail

CONFIG=${1:-Release}
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
OUT=$ROOT/build/rxdk
GEN=$OUT/gen
mkdir -p "$GEN/zlib"

python3 -I "$ROOT/scripts/embed_files.py" "$GEN/EmbeddedFiles.cpp" \
    "kFontRegular=$ROOT/assets/fonts/OpenSans-Regular.ttf" \
    "kFontSemibold=$ROOT/assets/fonts/OpenSans-Semibold.ttf" \
    "kRootCerts=$ROOT/assets/certs/roots.pem" \
    "kArtIndex=$ROOT/assets/data/artindex.tsv"

python3 -I "$ROOT/scripts/make_lang.py" "$ROOT/lang" "$ROOT/src" "$GEN"

# Neither Z_PREFIX nor Z_HAVE_UNISTD_H applies, as in the CMake build.
# RXDK leaves _WIN32 defined for C, which makes zlib include MSVC's <io.h>.
sed -e 's|^#cmakedefine \(.*\)$|/* #undef \1 */|' \
    -e 's|^#define ZCONF_H$|#define ZCONF_H\n#undef _WIN32\n#undef __MINGW32__|' \
    "$ROOT/external/zlib/zconf.h.cmakein" > "$GEN/zlib/zconf.h"

(cd "$ROOT/assets/icon" &&
    bundler titleimage.rdf -o "$GEN/titleimage.xpr" -q &&
    bundler saveimage.rdf -o "$GEN/saveimage.xpr" -q)

python3 -I - "$ROOT" "$OUT" "$CONFIG" <<'EOF'
import glob, json, os, sys

root, out, config = sys.argv[1:4]

def rel(paths):
    return sorted(os.path.relpath(p, out) for p in paths)

store = [p for p in glob.glob(f"{root}/src/**/*.c*", recursive=True)
         if f"{os.sep}runtime{os.sep}" not in p and p.endswith((".c", ".cpp"))]
zlib = [f"{root}/external/zlib/{n}.c"
        for n in ("adler32", "crc32", "inffast", "inflate", "inftrees", "zutil")]
sources = rel(store) + rel(glob.glob(f"{root}/external/mbedtls/library/*.c")) + rel(zlib) + ["gen/EmbeddedFiles.cpp"]

manifest = {
    "name": "ClassicXboxStore",
    "configuration": config.lower(),
    "sources": sources,
    # The icons are packed above; no .rdf is compiled into a header.
    "resources": [],
    "libraries": [f"{name}{'d' if config == 'Debug' else ''}.lib" for name in (
        "libxapi", "libd3d8", "libd3dx8", "libxgraphics", "libxnet",
        # libcompat: MSVC 64-bit math helpers (__alldiv) that libxnet calls.
        "libkernel", "libc", "libcpp", "libcompat")],
    "includePaths": [os.path.relpath(p, out) for p in (
        f"{root}/src", f"{out}/gen", f"{root}/external", f"{root}/external/mbedtls/include",
        f"{out}/gen/zlib", f"{root}/external/zlib")],
    "defines": ["XBOX_RXDK", "XBOX_PLATFORM", "NOMINMAX", "_CRT_SECURE_NO_WARNINGS",
                'MBEDTLS_CONFIG_FILE="net/mbedtls_config.h"', "STORE_AUTOTEST=0"]
               + (["NDEBUG"] if config == "Release" else []),
    "createIso": True,
    "imageBuild": {
        "stackSize": 0x40000,
        "limitMemory": True,
        "noLibWarn": True,
        "testId": "0xFFFF4358",
        "testName": "Classic Xbox Store",
        "titleImage": "gen/titleimage.xpr",
        "defaultSaveImage": "gen/saveimage.xpr",
    },
    "outputDir": f"out/{config}",
}
with open(f"{out}/rxdk.project.json", "w") as f:
    json.dump(manifest, f, indent=2)
EOF

Rxdk.Cli build --project-root "$OUT"
cp "$ROOT/assets/icon/cover.png" "$OUT/out/$CONFIG/Build/ClassicXboxStore/default.tbn"
