#!/usr/bin/env bash
# Project-local Linux x86_64 toolchain. Keep versions in sync with setup_webgpu.ps1.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p out/dawn
cd out
revision=8a318c8b9a41a21936328f0fdff3498d46b7b518
if [[ ! -e emsdk ]]; then
    git init -q emsdk
    git -C emsdk fetch --depth 1 https://github.com/emscripten-core/emsdk.git "$revision"
    git -C emsdk checkout --detach FETCH_HEAD
fi
if [[ $(git -C emsdk rev-parse HEAD) != "$revision" ]]; then
    echo "Expected emsdk $revision in out/emsdk" >&2
    exit 1
fi
python3 emsdk/emsdk.py install 7.0.5
python3 emsdk/emsdk.py activate 7.0.5
version=v20261225.195847
commit=2dbf4a96a139011949c7c57d096c4302482131f5
download_dawn() {
    if [[ ! -f $1 ]]; then
        curl -fLsS --retry 2 "https://github.com/google/dawn/releases/download/$version/$1" -o "$1.part"
        mv "$1.part" "$1"
    fi
    echo "$2  $1" | sha256sum -c -
}
archive="Dawn-$commit-ubuntu-latest-Release.tar.gz"
port="emdawnwebgpu_pkg-$version.zip"
download_dawn "$archive" 97e5aa81472450534f95624d8fe9ad416fdd0b3524849cb9371b258170095742
download_dawn "$port" 3aa7e856b3c7032a04a1206d8a2384faa365ba107368db65e48da59868cf04c1
tar -xzf "$archive" -C dawn --wildcards '*/bin/tint'
python3 -m zipfile -e "$port" dawn
curl -fLsS --retry 2 "https://raw.githubusercontent.com/google/dawn/$commit/LICENSE" -o dawn/LICENSE
