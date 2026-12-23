# Added after HRX's project(), without editing upstream source or visibility.
if(PROJECT_NAME STREQUAL "HRX")
    set(ARBITER_LOOM_ADAPTER_DIR "${CMAKE_CURRENT_LIST_DIR}" CACHE INTERNAL "" FORCE)
    if(ARBITER_LOOM_PARSER_CXX)
        cmake_language(DEFER CALL set_property TARGET iree_cxx_parser PROPERTY
            CXX_COMPILER_LAUNCHER "${ARBITER_LOOM_ADAPTER_DIR}/parserLauncher.sh")
    endif()
    cmake_language(DEFER CALL include "${ARBITER_LOOM_ADAPTER_DIR}/buildAdapter.cmake")
endif()
