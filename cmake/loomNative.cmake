include("${CMAKE_CURRENT_LIST_DIR}/../native/loom/pins.cmake")
find_package(ArbiterLoomNative ${ARBITER_LOOM_NATIVE_VERSION} EXACT CONFIG QUIET)
if(NOT ArbiterLoomNative_FOUND)
    message(FATAL_ERROR
        "ARBITERAI_ENABLE_LOOM requires the pinned private ArbiterLoomNative "
        "${ARBITER_LOOM_NATIVE_VERSION} package. Run native/loom/setup.py during setup, "
        "then set ArbiterLoomNative_DIR=<prefix>/lib/cmake/ArbiterLoomNative. "
        "No Loom source, tools or packages are downloaded by this build.")
endif()
if(NOT TARGET ArbiterLoomNative::Adapter
   OR NOT ArbiterLoomNative_ABI STREQUAL ARBITER_LOOM_NATIVE_ABI
   OR NOT ArbiterLoomNative_SYSTEM_REVISION STREQUAL ARBITER_LOOM_SYSTEM_REVISION
   OR NOT ArbiterLoomNative_LIBRARY_REVISION STREQUAL ARBITER_LOOM_LIBRARY_REVISION)
    message(FATAL_ERROR "Incompatible ArbiterLoomNative metadata: rebuild with native/loom/setup.py from this checkout")
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
   OR NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
   OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$"
   OR NOT CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    message(FATAL_ERROR "Loom requires a Linux x86_64 host and target; cross-compilation is not qualified")
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cmake/loomIdentity.cpp" "
#include <adapter.h>
#include <cstring>
int main() {
    return arbiter_loom_abi_version() != ${ARBITER_LOOM_NATIVE_ABI} ||
        std::strcmp(arbiter_loom_system_revision(), \"${ARBITER_LOOM_SYSTEM_REVISION}\") ||
        std::strcmp(arbiter_loom_library_revision(), \"${ARBITER_LOOM_LIBRARY_REVISION}\");
}
")
# Execute the actual library, not just its package metadata. Do not cache the
# result across reconfiguration/replacement of a dependency prefix.
unset(_loom_compile CACHE)
try_compile(_loom_compile "${CMAKE_CURRENT_BINARY_DIR}/cmake/loomIdentity"
    "${CMAKE_CURRENT_BINARY_DIR}/cmake/loomIdentity.cpp"
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
    LINK_LIBRARIES ArbiterLoomNative::Adapter
    COPY_FILE "${CMAKE_CURRENT_BINARY_DIR}/cmake/loomIdentityProbe"
    OUTPUT_VARIABLE _loom_diagnostic)
set(_loom_run "not compiled")
if(_loom_compile)
    # The project's Linux toolchain sets CMAKE_SYSTEM_NAME even for native
    # builds, so CMAKE_CROSSCOMPILING alone cannot identify this host/target.
    execute_process(COMMAND "${CMAKE_CURRENT_BINARY_DIR}/cmake/loomIdentityProbe"
        RESULT_VARIABLE _loom_run OUTPUT_VARIABLE _loom_output ERROR_VARIABLE _loom_error)
endif()
if(NOT _loom_compile OR NOT "${_loom_run}" STREQUAL "0")
    message(FATAL_ERROR "Cannot link/run the pinned Loom native ABI (${_loom_run}). "
        "Rebuild with native/loom/setup.py; check shared-library deployment. "
        "${_loom_diagnostic}\n${_loom_output}\n${_loom_error}")
endif()
