# stable-diffusion.cpp is a ggml sibling that bundles a patched ggml fork as a
# submodule. We build it against the ggml installed by the llama-cpp dependency
# instead (SD_USE_SYSTEM_GGML), so exactly one copy of ggml exists and sd is
# compiled against the headers it links with. That ggml lacks the fork's
# extensions, so sd runs in its upstream-ggml mode (SD_USE_UPSTREAM_GGML), which
# reads ggml's private ggml-impl.h / ggml-backend-impl.h; the llama-cpp port
# installs them under include/ggml-private/. sd asserts GGML_MAX_NAME >= 160,
# which the llama-cpp port's ggml patch provides.
#
# Pin one of upstream's master-<n>-<sha> release tags.

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO leejet/stable-diffusion.cpp
    REF master-1202-825c96f
    SHA512 aa38b178bf4bfa2bfefe1df7cc917e6d4b854d550d05f310290cbc887676cd33301d5dbbdf37118d7ec9640f757c796030e2aae0a598216597320653e7f81d7f
    HEAD_REF master
)

# SD_GGML_SOURCE_DIR must hold src/ggml-impl.h, as in a ggml source tree.
set(GGML_PRIVATE_DIR "${CURRENT_BUILDTREES_DIR}/ggml-private")
file(REMOVE_RECURSE "${GGML_PRIVATE_DIR}")
file(INSTALL "${CURRENT_INSTALLED_DIR}/include/ggml-private/" DESTINATION "${GGML_PRIVATE_DIR}/src")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
      -DSD_USE_SYSTEM_GGML=ON
      -DSD_USE_UPSTREAM_GGML=ON
      "-DSD_GGML_SOURCE_DIR=${GGML_PRIVATE_DIR}"
      -DSD_VULKAN=ON
      -DSD_WEBP=OFF
      -DSD_WEBM=OFF
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      -DSD_BUILD_SHARED_LIBS=OFF
      -DSD_BUILD_EXAMPLES=OFF
      ${FEATURE_OPTIONS}
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME stable-diffusion CONFIG_PATH "lib/cmake/stable-diffusion")
vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

if (VCPKG_LIBRARY_LINKAGE MATCHES "static")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/bin")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/bin")
endif()

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
