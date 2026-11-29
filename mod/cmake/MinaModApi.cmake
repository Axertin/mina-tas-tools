# MinaModApi.cmake, the game's native mod API header via FetchContent.
#
# A single C header (MinaModAPI.h). It defines the struct layout the game hands to
# MinaMod_Init, so a stale pin holds the mod on an old ABI and a wrong one misreads every
# field. The pin is a commit and never a branch name.
#
# Exposes: minatas::minamodapi (INTERFACE, system include dir only).

include(FetchContent)

set(MINAMODAPI_COMMIT 26efcf46f0e6b05b8d751111929193e17230306f) # main @ 2026-08-05

# SOURCE_SUBDIR names a path with no CMakeLists.txt, so MakeAvailable populates the header
# without adding a subdirectory to build.
FetchContent_Declare(
    minamodapi
    GIT_REPOSITORY https://github.com/YachtClubGames/MinaModAPI.git
    GIT_TAG ${MINAMODAPI_COMMIT}
    SOURCE_SUBDIR _headers_only
)
FetchContent_MakeAvailable(minamodapi)

add_library(minatas_minamodapi INTERFACE)
add_library(minatas::minamodapi ALIAS minatas_minamodapi)
target_include_directories(minatas_minamodapi SYSTEM INTERFACE "${minamodapi_SOURCE_DIR}")
