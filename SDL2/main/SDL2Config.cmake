# SDL2 package for cmake builds against the AROS SDK.
#
# AROS builds SDL2 itself rather than through SDL2's own cmake install, so the
# SDK carries no SDL2Config.cmake and find_package(SDL2 CONFIG) finds nothing -
# or worse, escapes the sysroot and resolves the host's SDL2. The other SDL2
# packages here (SDL2_image, SDL2_mixer, SDL2_net) do ship one, so ports expect
# this to exist.
#
# Installed as lib/cmake/SDL2/SDL2Config.cmake, so the SDK prefix is three
# levels up from this file and nothing needs substituting at build time.

get_filename_component(_sdl2_prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

if(NOT TARGET SDL2::SDL2)
    add_library(SDL2::SDL2 STATIC IMPORTED)
    set_target_properties(SDL2::SDL2 PROPERTIES
        IMPORTED_LOCATION "${_sdl2_prefix}/lib/libSDL2.a"
        INTERFACE_INCLUDE_DIRECTORIES "${_sdl2_prefix}/include/SDL2")
endif()

# AROS has no separate SDL2main: programs keep their own main(). Projects that
# link SDL2::SDL2main unconditionally get an empty target rather than an error.
if(NOT TARGET SDL2::SDL2main)
    add_library(SDL2::SDL2main INTERFACE IMPORTED)
endif()

set(SDL2_FOUND TRUE)
set(SDL2_PREFIX "${_sdl2_prefix}")
set(SDL2_INCLUDE_DIR "${_sdl2_prefix}/include/SDL2")
set(SDL2_INCLUDE_DIRS "${SDL2_INCLUDE_DIR}")
set(SDL2_LIBRARIES SDL2::SDL2)
