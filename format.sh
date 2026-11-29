#!/usr/bin/env bash
# Formats every tracked C and C++ source in place. --check changes nothing and
# fails if a file is not formatted.
set -euo pipefail
cd "$(dirname "$0")"

mapfile -d '' files < <(git ls-files -z '*.c' '*.cpp' '*.h' '*.hpp')
if [ "${1:-}" = --check ]; then
    clang-format --dry-run -Werror "${files[@]}"
else
    clang-format -i "${files[@]}"
    echo "formatted ${#files[@]} file(s)"
fi
