# The LaunchCore release used by the bootloader and the application. Sets LC.
# Cached in .deps/ (outside build/), so only the first build needs a network.
include(FetchContent)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
set(_lc_tag 125b7dbfc24bb26b0c782a82b4ac257d8ae9e90c) # v3.0.0
set(_lc_cache "${CMAKE_SOURCE_DIR}/.deps/launchcore-${_lc_tag}")
if(NOT FETCHCONTENT_SOURCE_DIR_SEDSLAUNCHCORE AND EXISTS "${_lc_cache}/cmake/launchcore_stm32.cmake")
    set(FETCHCONTENT_SOURCE_DIR_SEDSLAUNCHCORE "${_lc_cache}")
endif()
FetchContent_Declare(
    sedslaunchcore
    GIT_REPOSITORY https://github.com/University-at-Buffalo-SEDS/SEDSLaunchCore.git
    GIT_TAG ${_lc_tag}
    SOURCE_DIR "${_lc_cache}"
    GIT_SHALLOW FALSE)
FetchContent_GetProperties(sedslaunchcore)
if(NOT sedslaunchcore_POPULATED)
    FetchContent_Populate(sedslaunchcore)
endif()
set(LC "${sedslaunchcore_SOURCE_DIR}")
