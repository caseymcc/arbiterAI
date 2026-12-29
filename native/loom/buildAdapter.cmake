include("${ARBITER_LOOM_ADAPTER_DIR}/pins.cmake")
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    message(FATAL_ERROR "The pinned Loom adapter currently supports Linux x86_64 only")
endif()
if(NOT LOOM_IMPORT_CXX)
    message(FATAL_ERROR "The Loom adapter requires LOOM_IMPORT_CXX=ON for source packages")
endif()
if(NOT LOOM_SERVE_IMAGE_INPUT)
    message(FATAL_ERROR "The Loom adapter requires LOOM_SERVE_IMAGE_INPUT=ON for native vision codecs")
endif()
if(BUILD_SHARED_LIBS)
    message(FATAL_ERROR "Build the adapter with BUILD_SHARED_LIBS=OFF; its private dependencies must be static")
endif()

set(_adapter_binary "${CMAKE_BINARY_DIR}/arbiter-loom")
file(MAKE_DIRECTORY "${_adapter_binary}")
configure_file("${ARBITER_LOOM_ADAPTER_DIR}/identity.h.in" "${_adapter_binary}/identity.h" @ONLY)
# Keep upstream files byte-identical. Extend only its image implementation TU
# with a checked private native binding; no header ABI or visibility changes.
get_target_property(_image_sources loom_serve_service_image_service SOURCES)
set(_image_source "${PROJECT_SOURCE_DIR}/loom/src/loom/serve/service/image/service.c")
if(NOT "${_image_sources}" STREQUAL "${_image_source};${PROJECT_SOURCE_DIR}/loom/src/loom/serve/service/image/service.h")
    message(FATAL_ERROR "Pinned Loom image implementation sources changed: ${_image_sources}")
endif()
file(WRITE "${_adapter_binary}/imageService.c"
    "#include \"${_image_source}\"\n#include \"${ARBITER_LOOM_ADAPTER_DIR}/imageBridge.inc\"\n")
set_property(TARGET loom_serve_service_image_service PROPERTY SOURCES
    "${_adapter_binary}/imageService.c" "${PROJECT_SOURCE_DIR}/loom/src/loom/serve/service/image/service.h")
target_include_directories(loom_serve_service_image_service PRIVATE "${ARBITER_LOOM_ADAPTER_DIR}")
get_target_property(_image_model_sources loom_serve_service_image_model SOURCES)
set(_image_model_source "${PROJECT_SOURCE_DIR}/loom/src/loom/serve/service/image/model.c")
if(NOT "${_image_model_sources}" STREQUAL "${_image_model_source};${PROJECT_SOURCE_DIR}/loom/src/loom/serve/service/image/model.h")
    message(FATAL_ERROR "Pinned Loom image model sources changed: ${_image_model_sources}")
endif()
file(WRITE "${_adapter_binary}/imageModel.c"
    "#include \"${_image_model_source}\"\n#include \"${ARBITER_LOOM_ADAPTER_DIR}/imageModelBridge.inc\"\n")
set_property(TARGET loom_serve_service_image_model PROPERTY SOURCES
    "${_adapter_binary}/imageModel.c" "${PROJECT_SOURCE_DIR}/loom/src/loom/serve/service/image/model.h")
target_include_directories(loom_serve_service_image_model PRIVATE "${ARBITER_LOOM_ADAPTER_DIR}")
add_library(arbiter_loom_native SHARED
    "${ARBITER_LOOM_ADAPTER_DIR}/adapter.c"
    "${ARBITER_LOOM_ADAPTER_DIR}/session.c")
target_include_directories(arbiter_loom_native PRIVATE
    "${ARBITER_LOOM_ADAPTER_DIR}" "${_adapter_binary}")
target_link_libraries(arbiter_loom_native PRIVATE loom::runtime::host
    loom::runtime::driver loom::runtime::device
    loom::serve::server::model_registration
    loom::service::finite::registration loom::service::finite::embedding::protocol
    loom::serve::media::image
    loom_binding_c_target_amd_xdna_xdna loom_binding_c_target_amd_xdna_iree_hal
    loom_binding_c_target_amdgpu_amdgpu loom_binding_c_target_amdgpu_iree_hal
    loom_binding_c_target_spirv_spirv
    iree::hal::driver::amd::registration)
set_target_properties(arbiter_loom_native PROPERTIES
    VERSION "${ARBITER_LOOM_NATIVE_VERSION}" SOVERSION "${ARBITER_LOOM_NATIVE_ABI}"
    C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${_adapter_binary}")
target_link_options(arbiter_loom_native PRIVATE
    "-Wl,--version-script=${ARBITER_LOOM_ADAPTER_DIR}/exports.map"
    "-Wl,--exclude-libs,ALL" "-Wl,-z,defs")
set_property(TARGET arbiter_loom_native APPEND PROPERTY LINK_DEPENDS
    "${ARBITER_LOOM_ADAPTER_DIR}/exports.map")

# A separate component avoids installing unrelated upstream tools/SDK exports.
install(TARGETS arbiter_loom_native LIBRARY DESTINATION lib COMPONENT ArbiterLoomNative)
install(FILES "${ARBITER_LOOM_ADAPTER_DIR}/adapter.h"
    DESTINATION include/arbiter-loom-native COMPONENT ArbiterLoomNative)
configure_file("${ARBITER_LOOM_ADAPTER_DIR}/ArbiterLoomNativeConfig.cmake.in"
    "${_adapter_binary}/ArbiterLoomNativeConfig.cmake" @ONLY)
include(CMakePackageConfigHelpers)
write_basic_package_version_file("${_adapter_binary}/ArbiterLoomNativeConfigVersion.cmake"
    VERSION "${ARBITER_LOOM_NATIVE_VERSION}" COMPATIBILITY ExactVersion)
install(FILES "${_adapter_binary}/ArbiterLoomNativeConfig.cmake"
    "${_adapter_binary}/ArbiterLoomNativeConfigVersion.cmake"
    DESTINATION lib/cmake/ArbiterLoomNative COMPONENT ArbiterLoomNative)
