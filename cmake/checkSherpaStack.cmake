# Run explicitly after the default build; no ELF tools enter other builds.
# cmake -DBUILD_DIR=build/linux_x64_debug -DOUTPUT_DIR=build/sherpa-stack -P cmake/checkSherpaStack.cmake
cmake_minimum_required(VERSION 3.15)

if(NOT DEFINED BUILD_DIR OR NOT DEFINED OUTPUT_DIR)
    message(FATAL_ERROR "Provide BUILD_DIR and a new OUTPUT_DIR")
endif()
get_filename_component(BUILD_DIR "${BUILD_DIR}" ABSOLUTE)
get_filename_component(OUTPUT_DIR "${OUTPUT_DIR}" ABSOLUTE)
get_filename_component(SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT EXISTS "${BUILD_DIR}/CMakeCache.txt")
    message(FATAL_ERROR "Missing configured build: ${BUILD_DIR}/CMakeCache.txt")
endif()
load_cache("${BUILD_DIR}" READ_WITH_PREFIX BUILD_
    CMAKE_PROJECT_NAME CMAKE_BUILD_TYPE CMAKE_TOOLCHAIN_FILE
    VCPKG_INSTALLED_DIR VCPKG_TARGET_TRIPLET
    ARBITERAI_ENABLE_SHERPA ARBITERAI_ENABLE_LLAMA ARBITERAI_BUILD_SERVER
    BUILD_TESTING BUILD_SHARED_LIBS)
if(NOT BUILD_CMAKE_PROJECT_NAME STREQUAL "arbiterAI"
   OR NOT DEFINED BUILD_ARBITERAI_ENABLE_SHERPA)
    message(FATAL_ERROR "Expected an ArbiterAI build with an explicit Sherpa configuration")
endif()
if(NOT BUILD_ARBITERAI_ENABLE_SHERPA)
    message(STATUS "Sherpa stack regression: skipped (Sherpa OFF)")
    return()
endif()
if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
   OR NOT BUILD_VCPKG_TARGET_TRIPLET STREQUAL "x64-linux"
   OR BUILD_BUILD_SHARED_LIBS)
    message(STATUS "Sherpa stack regression: skipped (requires Linux x64-linux static build)")
    return()
endif()
if(NOT BUILD_ARBITERAI_ENABLE_LLAMA OR NOT BUILD_ARBITERAI_BUILD_SERVER
   OR NOT BUILD_BUILD_TESTING)
    message(FATAL_ERROR "The default-provider regression requires llama, server and tests ON")
endif()
if(NOT BUILD_CMAKE_BUILD_TYPE MATCHES "^(Debug|Release)$"
   OR NOT EXISTS "${BUILD_CMAKE_TOOLCHAIN_FILE}"
   OR NOT IS_DIRECTORY "${BUILD_VCPKG_INSTALLED_DIR}/x64-linux")
    message(FATAL_ERROR "Expected Debug/Release and the build's normal vcpkg toolchain/installed tree")
endif()
if(EXISTS "${OUTPUT_DIR}")
    message(FATAL_ERROR "Use a new OUTPUT_DIR; refusing stale consumer evidence: ${OUTPUT_DIR}")
endif()
find_program(PYTHON_EXECUTABLE NAMES python3 REQUIRED)
file(MAKE_DIRECTORY "${OUTPUT_DIR}")

function(run_check name)
    message(STATUS "${name}: ${ARGN}")
    file(WRITE "${OUTPUT_DIR}/${name}.command.txt" "${ARGN}\n")
    execute_process(COMMAND ${ARGN}
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_FILE "${OUTPUT_DIR}/${name}.stdout"
        ERROR_FILE "${OUTPUT_DIR}/${name}.stderr"
        RESULT_VARIABLE status)
    file(WRITE "${OUTPUT_DIR}/${name}.status.txt" "${status}\n")
    if(NOT "${status}" STREQUAL "0")
        file(READ "${OUTPUT_DIR}/${name}.stdout" stdout)
        file(READ "${OUTPUT_DIR}/${name}.stderr" stderr)
        message(FATAL_ERROR "${name} failed (${status})\n${stdout}\n${stderr}")
    endif()
endfunction()

run_check(archives "${PYTHON_EXECUTABLE}" scripts/checkSherpaStack.py archives
    --package-root "${BUILD_VCPKG_INSTALLED_DIR}/x64-linux")
run_check(executables "${PYTHON_EXECUTABLE}" scripts/checkSherpaStack.py elf
    --build-dir "${BUILD_DIR}")
run_check(install "${CMAKE_COMMAND}" --install "${BUILD_DIR}"
    --config "${BUILD_CMAKE_BUILD_TYPE}" --prefix "${OUTPUT_DIR}/prefix")
run_check(configure "${CMAKE_COMMAND}" -S tests/installedSherpaStack
    -B "${OUTPUT_DIR}/consumer" -G Ninja
    "-DCMAKE_BUILD_TYPE=${BUILD_CMAKE_BUILD_TYPE}"
    "-DCMAKE_TOOLCHAIN_FILE=${BUILD_CMAKE_TOOLCHAIN_FILE}"
    -DVCPKG_MANIFEST_MODE=OFF
    "-DVCPKG_INSTALLED_DIR=${BUILD_VCPKG_INSTALLED_DIR}"
    -DVCPKG_TARGET_TRIPLET=x64-linux
    "-DCMAKE_PREFIX_PATH=${OUTPUT_DIR}/prefix"
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON)
run_check(link "${CMAKE_COMMAND}" --build "${OUTPUT_DIR}/consumer" --verbose --parallel 2)
file(READ "${OUTPUT_DIR}/link.stdout" link_stdout)
file(READ "${OUTPUT_DIR}/link.stderr" link_stderr)
if("${link_stdout}\n${link_stderr}" MATCHES "missing \\.note\\.GNU-stack|executable stack")
    message(FATAL_ERROR "Installed consumer link still reports a stack-metadata warning")
endif()
run_check(consumer-stack "${PYTHON_EXECUTABLE}" scripts/checkSherpaStack.py elf
    --consumer "${OUTPUT_DIR}/consumer/installed_sherpa_stack_consumer")

# Check included members, before the map's discarded/input-section listings.
file(READ "${OUTPUT_DIR}/consumer/consumer.map" link_map)
if(NOT link_map MATCHES "^Archive member included to satisfy reference")
    message(FATAL_ERROR "Missing supported GNU linker inclusion map")
endif()
string(FIND "${link_map}" "\nDiscarded input sections" map_end)
if(map_end LESS 0)
    message(FATAL_ERROR "Incomplete GNU linker inclusion map")
endif()
string(SUBSTRING "${link_map}" 0 ${map_end} included_members)
foreach(member
    "libarbiterai.a(arbiterAI.cpp.o)"
    "libarbiterai.a(sherpaOnnx.cpp.o)"
    "libsherpa-onnx-c-api.a(c-api.cc.o)"
    "libonnxruntime.a(onnxruntime_c_api.cc.o)"
    "libonnxruntime.a(QgemmU8S8KernelAvx2.S.o)")
    string(FIND "${included_members}" "/${member}\n" member_position)
    if(member_position LESS 0)
        message(FATAL_ERROR "Consumer did not include required closure member: ${member}")
    endif()
    message(STATUS "Included: ${member}")
endforeach()
file(READ "${OUTPUT_DIR}/consumer/compile_commands.json" compile_commands)
if(NOT compile_commands MATCHES "-std=c\\+\\+17")
    message(FATAL_ERROR "Installed consumer must compile as C++17")
endif()
file(MAKE_DIRECTORY "${OUTPUT_DIR}/run-config")
run_check(run "${OUTPUT_DIR}/consumer/installed_sherpa_stack_consumer"
    "${OUTPUT_DIR}/run-config")
message(STATUS "PASS Sherpa archives, five executables and installed C++17 facade consumer; records: ${OUTPUT_DIR}")
