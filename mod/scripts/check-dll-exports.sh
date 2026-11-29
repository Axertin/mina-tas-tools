#!/usr/bin/env bash
#
# Fails the build if the .dll does not export the mod entry point.
#
# MM_EXPORT expands to __declspec(dllexport) only under _MSC_VER. A MinGW build gets
# visibility("default"), which a DLL export table does not honour, and the project hides
# visibility as well. A .dll without the exports still links, and the loader rejects it with no
# log line and no window.
set -euo pipefail

dll="${1:?usage: check-dll-exports.sh <path-to-.dll>}"
objdump=$(command -v x86_64-w64-mingw32-objdump || command -v objdump) || { echo "check-dll-exports: no objdump found; skipping" >&2; exit 0; }

# The table goes into a variable, because under pipefail a grep -q that exits on its first match
# gives objdump a SIGPIPE and fails the pipeline for a good .dll.
table="$("$objdump" -p "$dll" 2>/dev/null || true)"

for sym in MinaMod_Init MinaMod_APIVersion; do
    grep -qw -- "$sym" <<<"$table" || { echo "ERROR: $(basename "$dll") does not export $sym, so the loader will reject it with no log line and no window." >&2; exit 1; }
done

echo "export check OK: $(basename "$dll") exports MinaMod_Init and MinaMod_APIVersion"
