# vibevoice.cpp is a ggml sibling that bundles ggml as a submodule. We build it
# against the ggml installed by the llama-cpp dependency instead
# (VIBEVOICE_USE_SYSTEM_GGML, added by our first patch), so exactly one copy of
# ggml exists and vibevoice is compiled against the headers it links with.
#
# Upstream has no release tags; pin a commit. The patches adapt it to the ggml
# that llama-cpp ships; drop each one once upstream catches up.
#
# The upstream installs a library + header + an EXPORT targets file but no
# package Config, so arbiterAI links it with find_library/find_path rather than
# find_package.

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO localai-org/vibevoice.cpp
    REF 000e37282bc5bb09edc20f7047a47924122ba3a0
    SHA512 0683982ea08c4f2cf0a1e898f9c09dbb7632e89b5bb6bef680f9f640de5732983717d1472aa9c9b8b8898448fef312e176626b7f44cfbd39fab9e9b96e6aadb0
    HEAD_REF master
    PATCHES
        0001-cmake-optionally-build-against-an-installed-ggml.patch
        0002-qwen2-ggml-1.x-replaced-the-per-op-set_prec-calls-wi.patch
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
      -DVIBEVOICE_USE_SYSTEM_GGML=ON
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      -DVIBEVOICE_SHARED=OFF
      -DVIBEVOICE_BUILD_TESTS=OFF
      -DVIBEVOICE_BUILD_EXAMPLES=OFF
      -DVIBEVOICE_BUILD_SERVER=OFF
      ${FEATURE_OPTIONS}
)

vcpkg_cmake_install()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

if (VCPKG_LIBRARY_LINKAGE MATCHES "static")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/bin")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/bin")
endif()

if(EXISTS "${SOURCE_PATH}/LICENSE")
    vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
endif()
