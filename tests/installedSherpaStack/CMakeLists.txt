cmake_minimum_required(VERSION 3.15)
project(InstalledSherpaStackConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    message(FATAL_ERROR "This stack regression fixture requires Linux x86_64")
endif()

# Use the normal vcpkg toolchain/installed tree. Declare the dependencies here
# explicitly so the fixture also works with the minimal older package config.
find_package(cpr CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(nlohmann_json_schema_validator CONFIG REQUIRED)
find_package(libgit2 CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(llama CONFIG REQUIRED)
find_package(arbiterAI CONFIG REQUIRED)

get_target_property(_definitions arbiterAI::arbiterai INTERFACE_COMPILE_DEFINITIONS)
if(NOT "ARBITERAI_ENABLE_SHERPA=1" IN_LIST _definitions
   OR NOT "ARBITERAI_ENABLE_LLAMA=1" IN_LIST _definitions)
    message(FATAL_ERROR "This fixture requires the default Sherpa/llama-enabled package")
endif()

add_executable(installed_sherpa_stack_consumer main.cpp)
target_link_libraries(installed_sherpa_stack_consumer PRIVATE arbiterAI::arbiterai)
target_link_options(installed_sherpa_stack_consumer PRIVATE
    "LINKER:-Map,${CMAKE_CURRENT_BINARY_DIR}/consumer.map")
target_compile_options(installed_sherpa_stack_consumer PRIVATE -Wall -Wextra -Werror)
