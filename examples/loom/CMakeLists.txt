cmake_minimum_required(VERSION 3.15)
project(ArbiterLoomExample LANGUAGES CXX)

find_package(arbiterAI CONFIG REQUIRED)
add_executable(arbiter-loom-example main.cpp)
target_compile_features(arbiter-loom-example PRIVATE cxx_std_17)
set_target_properties(arbiter-loom-example PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(arbiter-loom-example PRIVATE arbiterAI::arbiterai)
