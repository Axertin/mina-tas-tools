#!/bin/sh
# Builds the debug adapter, packs it with this extension into
# target/vscode/mina-tas.vsix and installs it with the VS Code command line.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
vsix="$repo/target/vscode/mina-tas.vsix"

cargo build --release --manifest-path "$repo/Cargo.toml" --bin mina-tas-dap
"$here/pack.sh" "$repo/target/release/mina-tas-dap" "$vsix"

# $CODE, else `code` on PATH, else the newest VS Code remote server's CLI.
code=${CODE:-$(command -v code || ls -dt "$HOME"/.vscode-server/cli/servers/Stable-*/server/bin/code-server 2>/dev/null | grep -v staging | head -n 1 || true)}
if [ -z "$code" ]; then
    echo "no VS Code command line found, install $vsix by hand" >&2
    exit 1
fi
"$code" --install-extension "$vsix" --force
echo "reload the VS Code window to pick it up"
