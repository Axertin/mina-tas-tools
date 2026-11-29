#!/usr/bin/env bash
#
# Fails the build if the .so requires a glibc symbol version newer than the oldest host
# supported. The dynamic loader rejects such a .so before any constructor runs, so the mod
# fails to load with no log and no window.
#
# Steam's pressure-vessel uses whichever of the host and container glibc is newer, so the
# ceiling is the oldest host distro supported (Ubuntu 22.04, glibc 2.35) and not the container's
# glibc. The game binary itself needs no more than GLIBC_2.34.
#
# src/glibc_compat_linux.cpp defines __isoc23_* and arc4random locally. _dl_find_object@2.35
# comes from the static unwinder, so a floor of 2.34 would need that defined too. When this
# check trips, find the symbols with `objdump -T <so> | grep GLIBC_2.<n>` and define them in
# src/glibc_compat_linux.cpp.
set -euo pipefail

so="${1:?usage: check-glibc-max.sh <path-to-.so>}"
max_allowed_minor=35

command -v objdump >/dev/null 2>&1 || { echo "check-glibc-max: objdump not found; skipping" >&2; exit 0; }

mapfile -t bad < <(objdump -T "$so" 2>/dev/null \
    | grep -oE 'GLIBC_2\.[0-9]+' | sort -u \
    | awk -F. -v m="$max_allowed_minor" '$2 > m {print}')

if [ "${#bad[@]}" -gt 0 ]; then
    {
        echo "ERROR: $(basename "$so") requires glibc symbol versions newer than GLIBC_2.${max_allowed_minor}:"
        printf '  %s\n' "${bad[@]}"
        echo "These will not resolve on the oldest supported host distro, so the mod fails to load"
        echo "in-game with no log. Pin the offending symbols in src/glibc_compat_linux.cpp."
    } >&2
    exit 1
fi

echo "glibc check OK: $(basename "$so") requires <= GLIBC_2.${max_allowed_minor}"
