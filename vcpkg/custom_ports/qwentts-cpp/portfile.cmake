# qwentts.cpp bundles ggml as a submodule. We build only its library, against the
# ggml installed by the llama-cpp dependency (QWEN_USE_SYSTEM_GGML, added by our
# patch), so exactly one copy of ggml exists in a process.
#
# Upstream has no release tags; pin a commit. It installs no package config, so
# arbiterAI links it with find_library/find_path.

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO ServeurpersoCom/qwentts.cpp
    REF f7e9ad57e01b2fb6a3f55785d683e09a19cc0153
    SHA512 26c72b65161e4d1733303fb8b48a0bea842244321214cb52b323037a1c1545a4dcb8eead91bcd5c137faacf14c6e93f939db05cc34c3eb8acac8854c49fdb524
    HEAD_REF master
    PATCHES
        0001-cmake-build-the-library-against-an-installed-ggml.patch
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
      -DQWEN_USE_SYSTEM_GGML=ON
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
)

vcpkg_cmake_install()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
