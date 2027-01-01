# parakeet.cpp bundles ggml as a submodule. We build only its library, against the
# ggml installed by the llama-cpp dependency (PARAKEET_USE_SYSTEM_GGML, added by our
# patch), so exactly one copy of ggml exists in a process.
#
# Pinned to the commit we tested, newer than the last release. It installs no package
# config, so arbiterAI links it with find_library/find_path.

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO mudler/parakeet.cpp
    REF 01abde80dd018570f7590bf59fcb46a495e8c0c2
    SHA512 a32e95cb8baf523345c591833eb37bb65c13423dfa3e7f67e52abece8d4062b956a57b25eb21d67d83f9a86e73aa98e7f4c4b6358faf8b1e7c4a3f3a80034db1
    HEAD_REF master
    PATCHES
        0001-cmake-build-the-library-against-an-installed-ggml.patch
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
      -DPARAKEET_USE_SYSTEM_GGML=ON
      -DPARAKEET_BUILD_CLI=OFF
      -DPARAKEET_BUILD_SERVER=OFF
      -DPARAKEET_WITH_CED=OFF
      -DPARAKEET_WITH_VOICEDETECT=OFF
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
)

vcpkg_cmake_install()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
