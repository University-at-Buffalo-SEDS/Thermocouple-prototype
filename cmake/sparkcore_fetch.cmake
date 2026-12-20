# SEDS SparkCore, the hardware test framework (HwTest/). From
# SparkCore's cmake/sparkcore_fetch.cmake.example, pinned to a release tag.
# Cached in .deps/ (outside build/), so only the first build needs a network.
# -DFETCHCONTENT_SOURCE_DIR_SEDSSPARKCORE=<checkout> uses another one
# (./build.py hwtest --sparkcore <checkout>). Sets SPARKCORE_DIR.
include(FetchContent)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
set(_spk_tag v0.1.1)
get_filename_component(_spk_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_spk_cache "${_spk_root}/.deps/sparkcore-${_spk_tag}")
if(NOT FETCHCONTENT_SOURCE_DIR_SEDSSPARKCORE AND EXISTS "${_spk_cache}/cmake/sparkcore.cmake")
    set(FETCHCONTENT_SOURCE_DIR_SEDSSPARKCORE "${_spk_cache}")
endif()
FetchContent_Declare(
    sedssparkcore
    GIT_REPOSITORY https://github.com/University-at-Buffalo-SEDS/SEDSSparkCore.git
    GIT_TAG ${_spk_tag}
    SOURCE_DIR "${_spk_cache}"
    GIT_SHALLOW FALSE)
FetchContent_GetProperties(sedssparkcore)
if(NOT sedssparkcore_POPULATED)
    FetchContent_Populate(sedssparkcore)
endif()
set(SPARKCORE_DIR "${sedssparkcore_SOURCE_DIR}")
include("${SPARKCORE_DIR}/cmake/sparkcore.cmake")
