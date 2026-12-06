# whisper.cpp shares the ggml build system with llama.cpp. We build it against
# the ggml installed by the llama-cpp dependency (WHISPER_USE_SYSTEM_GGML, which
# does find_package(ggml) since whisper 1.8), so exactly one copy of ggml exists
# and whisper is compiled against the headers it links with: a ggml API change
# fails here at compile time instead of as a struct mismatch at link time.
#
# No whisper release is on the ggml llama-cpp ships yet; pin a master commit
# and add patches here where the two ggml versions differ.

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO ggml-org/whisper.cpp
    REF 197887742188b0ca0368e350b6815e57a80e1375
    SHA512 59f235c751432c94a27579a883b23c27d2ee5c3aff44f4aa7dce7bb3a218b1998209bc193bc7056f3d76ca0a10b2a241435491727396fa5dc947609171bde01a
    HEAD_REF master
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
      -DWHISPER_USE_SYSTEM_GGML=ON
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      -DWHISPER_BUILD_TESTS=OFF
      -DWHISPER_BUILD_EXAMPLES=OFF
      -DWHISPER_BUILD_SERVER=OFF
      ${FEATURE_OPTIONS}
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME whisper CONFIG_PATH "lib/cmake/whisper" DO_NOT_DELETE_PARENT_CONFIG_PATH)
vcpkg_cmake_config_fixup(PACKAGE_NAME parakeet CONFIG_PATH "lib/cmake/parakeet")
vcpkg_copy_pdbs()
vcpkg_fixup_pkgconfig()

vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/share/whisper/whisper-config.cmake"
    "add_library(whisper UNKNOWN IMPORTED)"
    "if (NOT TARGET whisper)
    add_library(whisper UNKNOWN IMPORTED)
endif()
"
)

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

if (VCPKG_LIBRARY_LINKAGE MATCHES "static")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/bin")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/bin")
endif()

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
