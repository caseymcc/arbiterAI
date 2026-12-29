cmake_minimum_required(VERSION 3.15)
project(InstalledArbiterLoomConsumer LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(arbiterAI CONFIG REQUIRED)
# Private adapter use here verifies packaging before the provider is implemented.
find_package(ArbiterLoomNative 0.9.0 EXACT CONFIG REQUIRED)
add_executable(installed_loom_consumer main.cpp)
target_link_libraries(installed_loom_consumer PRIVATE arbiterAI::arbiterai ArbiterLoomNative::Adapter)
target_compile_options(installed_loom_consumer PRIVATE -Wall -Wextra -Werror)

# Only public ArbiterAI headers and its exported target; no adapter headers.
add_executable(installed_loom_lifecycle lifecycle.cpp)
target_link_libraries(installed_loom_lifecycle PRIVATE arbiterAI::arbiterai)
target_compile_options(installed_loom_lifecycle PRIVATE -Wall -Wextra -Werror)

add_executable(installed_loom_text text.cpp)
target_link_libraries(installed_loom_text PRIVATE arbiterAI::arbiterai)
target_compile_options(installed_loom_text PRIVATE -Wall -Wextra -Werror)

add_executable(installed_loom_embedding embedding.cpp)
target_link_libraries(installed_loom_embedding PRIVATE arbiterAI::arbiterai)
target_compile_options(installed_loom_embedding PRIVATE -Wall -Wextra -Werror)

add_executable(installed_loom_recognition recognition.cpp)
target_link_libraries(installed_loom_recognition PRIVATE arbiterAI::arbiterai)
target_compile_options(installed_loom_recognition PRIVATE -Wall -Wextra -Werror)

add_executable(installed_loom_synthesis synthesis.cpp)
target_link_libraries(installed_loom_synthesis PRIVATE arbiterAI::arbiterai)
target_compile_options(installed_loom_synthesis PRIVATE -Wall -Wextra -Werror)

find_package(ZLIB REQUIRED)
find_package(OpenSSL REQUIRED)
add_executable(installed_loom_image image.cpp)
target_link_libraries(installed_loom_image PRIVATE arbiterAI::arbiterai ZLIB::ZLIB OpenSSL::Crypto)
target_compile_options(installed_loom_image PRIVATE -Wall -Wextra -Werror)

option(BUILD_TESTING "Build the native ABI checks against the installed package" OFF)
if(BUILD_TESTING)
    find_package(GTest CONFIG REQUIRED)
    add_executable(installed_loom_tests ../loomNativeTests.cpp)
    target_link_libraries(installed_loom_tests PRIVATE
        ArbiterLoomNative::Adapter GTest::gtest_main)
endif()
