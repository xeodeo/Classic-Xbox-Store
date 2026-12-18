#!/usr/bin/env bash
# Installs the RXDK toolchain (SDK, managed tools, xdvdfs, clang, .NET runtime) into a folder
# and writes env.sh there: . <folder>/env.sh, then scripts/build_rxdk.sh.
#
# usage: scripts/install_rxdk.sh <folder>
# needs: curl, unzip, git (Linux x64)
set -euo pipefail

DIR=${1:?usage: scripts/install_rxdk.sh <folder>}
DIR=$(mkdir -p "$DIR" && cd "$DIR" && pwd)
DL=$DIR/dl
mkdir -p "$DL"

# The tools and clang are published only as "latest"; the SDK has no tags.
TOOLS=https://github.com/Team-Resurgent/RXDK-Tools/releases/download/latest
LLVM=https://github.com/Team-Resurgent/llvm-project/releases/download/latest
XDVDFS=https://github.com/Team-Resurgent/xdvdfs/releases/download/v0.8.4-TR/xdvdfs-linux-x64-a5e38c137e17162780d7e18d359fbf7b9548649a.zip
curl -fsSL -o "$DL/rxdk-managed-linux-x64.zip" "$TOOLS/rxdk-managed-linux-x64.zip"
curl -fsSL -o "$DL/VERSION" "$TOOLS/VERSION"
curl -fsSL -o "$DL/xbox-linux-x64.zip" "$LLVM/xbox-linux-x64.zip"
curl -fsSL -o "$DL/xbox_version" "$LLVM/xbox_version"
curl -fsSL -o "$DL/xdvdfs.zip" "$XDVDFS"

rm -rf "$DIR/tools" "$DIR/llvm" "$DIR/RXDK-SDK"
unzip -q "$DL/rxdk-managed-linux-x64.zip" -d "$DIR/tools"
unzip -q "$DL/xbox-linux-x64.zip" -d "$DIR/llvm"
# Packs the ISO; not part of the tools archive.
unzip -q -o -j "$DL/xdvdfs.zip" xdvdfs -d "$DIR/tools/dist/rxdk-managed-linux-x64/tools"
chmod -R u+x "$DIR/tools/dist/rxdk-managed-linux-x64/tools" "$DIR/llvm/xbox-linux-x64/bin"
git clone -q --depth 1 https://github.com/Team-Resurgent/RXDK-SDK.git "$DIR/RXDK-SDK"

curl -fsSL -o "$DL/dotnet-install.sh" https://dot.net/v1/dotnet-install.sh
bash "$DL/dotnet-install.sh" --runtime dotnet --channel 8.0 --install-dir "$DIR/dotnet" >/dev/null

cat > "$DIR/env.sh" <<'ENV'
# Source this file to use the RXDK toolchain.
RXDK_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export DOTNET_ROOT=$RXDK_DIR/dotnet
export RXDK_STAGED_SDK=$RXDK_DIR/RXDK-SDK
export RXDK_STAGED_TOOLS=$RXDK_DIR/tools/dist/rxdk-managed-linux-x64/tools
export RXDK_LLVM=$RXDK_DIR/llvm/xbox-linux-x64
export PATH=$RXDK_STAGED_TOOLS:$RXDK_LLVM/bin:$PATH
ENV

echo "RXDK tools $(cat "$DL/VERSION"), clang $(cat "$DL/xbox_version"), SDK $(cat "$DIR/RXDK-SDK/VERSION")"
