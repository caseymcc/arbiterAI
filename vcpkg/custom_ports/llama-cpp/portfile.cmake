if("head" IN_LIST FEATURES)
    # Build from latest master HEAD — use git clone directly
    # vcpkg_from_github with HEAD_REF only works with `--head` flag,
    # so we clone manually for manifest-mode compatibility.
    set(SOURCE_PATH "${CURRENT_BUILDTREES_DIR}/src/llama-cpp-master")
    if(NOT EXISTS "${SOURCE_PATH}/.git")
        file(REMOVE_RECURSE "${SOURCE_PATH}")
        vcpkg_execute_required_process(
            COMMAND git clone --depth 1 https://github.com/ggml-org/llama.cpp.git "${SOURCE_PATH}"
            WORKING_DIRECTORY "${CURRENT_BUILDTREES_DIR}/src"
            LOGNAME clone-llama-cpp
        )
    else()
        vcpkg_execute_required_process(
            COMMAND git pull --ff-only
            WORKING_DIRECTORY "${SOURCE_PATH}"
            LOGNAME pull-llama-cpp
        )
    endif()
else()
    # Build from a pinned release tag
    vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO ggml-org/llama.cpp
        REF b${VERSION}
        SHA512 d2c3add633ad3fdc91b22ba3289de487769b9dc6ce39229deb7763e9972a776fbb9d74a7bb00cb46bd0e09dafe38a78ad2963bf58765163dabff2c5d9be68c21
        HEAD_REF master
        PATCHES
            0001-ggml-default-GGML_MAX_NAME-to-160.patch
            0002-vulkan-col2im_1d-16x16-workgroups.patch
    )
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
      -DGGML_CCACHE=OFF
      -DGGML_VULKAN=ON
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      -DLLAMA_BUILD_TESTS=OFF
      -DLLAMA_BUILD_EXAMPLES=OFF
      -DLLAMA_BUILD_TOOLS=OFF
      -DLLAMA_BUILD_SERVER=OFF
      -DLLAMA_BUILD_APP=OFF
      -DLLAMA_BUILD_UI=OFF
      -DLLAMA_OPENSSL=OFF
      -DLLAMA_SUBPROCESS=OFF
      # llama-common (chat templates, sampling, speculative decoding helpers) and
      # libmtmd (vision projector), the latter through its standalone switch so
      # the rest of tools/ stays out of the build.
      -DLLAMA_BUILD_COMMON=ON
      -DLLAMA_BUILD_MTMD=ON
      -DLLAMA_ALL_WARNINGS=OFF
      ${FEATURE_OPTIONS}
)

vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME llama CONFIG_PATH "lib/cmake/llama" DO_NOT_DELETE_PARENT_CONFIG_PATH)
vcpkg_cmake_config_fixup(PACKAGE_NAME ggml  CONFIG_PATH "lib/cmake/ggml")
vcpkg_copy_pdbs()
vcpkg_fixup_pkgconfig()

if (VCPKG_LIBRARY_LINKAGE MATCHES "static")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/share/llama/llama-config.cmake"
        "set_and_check\\(LLAMA_BIN_DIR[^\"]*\"\\$\\{PACKAGE_PREFIX_DIR\\}/bin\"\\)"
        ""
        REGEX
    )
endif()

vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/share/llama/llama-config.cmake"
    "add_library(llama UNKNOWN IMPORTED)"
    "if (NOT TARGET llama)
    add_library(llama UNKNOWN IMPORTED)
endif()
"
)

# llama.cpp installs libllama-common.a but none of its headers. Their names
# (common.h, chat.h, log.h) are too generic for the include root, so they go
# under include/llama-common/, keeping the jinja/ and parsers/ subdirectories.
file(INSTALL "${SOURCE_PATH}/common/"
    DESTINATION "${CURRENT_PACKAGES_DIR}/include/llama-common"
    FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp"
)

# stable-diffusion.cpp, built against this ggml without its own ggml patches
# (SD_USE_UPSTREAM_GGML), reads graph internals from ggml's private headers.
# They must match the ggml built here, so they ship with it.
file(INSTALL "${SOURCE_PATH}/ggml/src/ggml-impl.h" "${SOURCE_PATH}/ggml/src/ggml-backend-impl.h"
    DESTINATION "${CURRENT_PACKAGES_DIR}/include/ggml-private"
)

file(MAKE_DIRECTORY "${CURRENT_PACKAGES_DIR}/tools/${PORT}")
if(EXISTS "${CURRENT_PACKAGES_DIR}/bin/convert_hf_to_gguf.py")
    file(RENAME "${CURRENT_PACKAGES_DIR}/bin/convert_hf_to_gguf.py" "${CURRENT_PACKAGES_DIR}/tools/${PORT}/convert-hf-to-gguf.py")
endif()
if(EXISTS "${SOURCE_PATH}/gguf-py")
    file(INSTALL "${SOURCE_PATH}/gguf-py" DESTINATION "${CURRENT_PACKAGES_DIR}/tools/${PORT}")
endif()
if (NOT VCPKG_BUILD_TYPE)
    file(REMOVE "${CURRENT_PACKAGES_DIR}/debug/bin/convert_hf_to_gguf.py")
endif()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

if (VCPKG_LIBRARY_LINKAGE MATCHES "static")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/bin")
    file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/bin")
endif()

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")