#!/bin/sh
# Packs the extension and a built debug adapter into a .vsix.
#
#   pack.sh <adapter binary> <out.vsix> [version]
#
# The version replaces the one in package.json.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
adapter=$1
out=$2
version=${3:-}

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/extension/bin"
cp -r "$here/package.json" "$here/extension.js" "$here/language-configuration.json" "$here/syntaxes" "$stage/extension/"
cp "$adapter" "$stage/extension/bin/"
if [ -n "$version" ]; then
    sed -i "s/^  \"version\": \".*\"/  \"version\": \"$version\"/" "$stage/extension/package.json"
    grep -q "\"version\": \"$version\"" "$stage/extension/package.json"
fi
mkdir -p "$(dirname "$out")"
out=$(cd "$(dirname "$out")" && pwd)/$(basename "$out")
rm -f "$out"
(cd "$stage" && zip -qr "$out" extension)
