cmake_minimum_required(VERSION 3.15)

# Engine options are declared *before* project(): the vcpkg toolchain runs during
# project() and reads VCPKG_MANIFEST_FEATURES to decide which ports to install, so
# the option -> feature mapping below has to be resolved first. Declaring them
# after project() would install nothing and the REQUIRED find_package/find_library
# calls further down would hard-fail.
#
# Default policy: an engine ships ON once it is verified functional. Engines that
# are known broken or unverified stay OFF.
option(ARBITERAI_ENABLE_LLAMA "Enable local llama.cpp model runtime support" ON)
option(ARBITERAI_ENABLE_WHISPER "Enable local whisper.cpp speech-to-text support" OFF)
option(ARBITERAI_ENABLE_STABLE_DIFFUSION "Enable local stable-diffusion.cpp image generation support" OFF)
option(ARBITERAI_ENABLE_VIBEVOICE "Enable local vibevoice.cpp text-to-speech support" ON)
option(ARBITERAI_ENABLE_QWEN_TTS "Enable local Qwen3-TTS with voice cloning via qwentts.cpp" ON)
option(ARBITERAI_ENABLE_PARAKEET "Enable local Parakeet speech-to-text via parakeet.cpp" ON)
option(ARBITERAI_ENABLE_ORPHEUS "Enable local Orpheus TTS via a dlopen'd chatllm.cpp engine library" OFF)
option(ARBITERAI_ENABLE_SHERPA "Enable local audio (STT / speaker embedding / audio tagging) via sherpa-onnx" ON)
option(ARBITERAI_ENABLE_ONNX_GENAI "Enable local inference via ONNX Runtime GenAI (CPU/GPU now, Ryzen AI NPU when its execution provider is available)" OFF)
option(ARBITERAI_ENABLE_LOOM "Enable the pinned private in-process HRX Loom adapter" OFF)
option(ARBITERAI_BUILD_SERVER "Build the llama-backed HTTP server executable" ${ARBITERAI_ENABLE_LLAMA})
if(ARBITERAI_BUILD_SERVER AND NOT ARBITERAI_ENABLE_LLAMA)
    message(FATAL_ERROR "The HTTP server requires ARBITERAI_ENABLE_LLAMA=ON. For a native Loom-only library and tests, set ARBITERAI_BUILD_SERVER=OFF.")
endif()
if(ARBITERAI_ENABLE_LOOM)
    include(native/loom/pins.cmake)
endif()

# Map each enabled engine onto its vcpkg manifest feature (see vcpkg.json).
# ARBITERAI_ENABLE_LLAMA has no entry: llama-cpp is a base dependency, not a feature.
# Loom uses a separately compiled private prefix; see native/loom/README.md.
foreach(_pair "WHISPER:whisper" "STABLE_DIFFUSION:stable-diffusion"
              "VIBEVOICE:vibevoice" "ORPHEUS:orpheus" "SHERPA:sherpa-onnx"
              "ONNX_GENAI:onnx-genai" "QWEN_TTS:qwen-tts"
              "PARAKEET:parakeet")
    string(REPLACE ":" ";" _pair "${_pair}")
    list(GET _pair 0 _opt)
    list(GET _pair 1 _feature)
    if(ARBITERAI_ENABLE_${_opt})
        list(APPEND VCPKG_MANIFEST_FEATURES "${_feature}")
    endif()
endforeach()
list(REMOVE_DUPLICATES VCPKG_MANIFEST_FEATURES)

project(arbiterAI VERSION 0.1.17 LANGUAGES C CXX)

# Track content edits as well as added/removed files in every supplied overlay.
foreach(_overlay IN LISTS VCPKG_OVERLAY_PORTS)
    file(GLOB_RECURSE _overlay_files CONFIGURE_DEPENDS "${_overlay}/*")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_overlay_files})
endforeach()

# Read llama-cpp build number from our custom vcpkg port
if(ARBITERAI_ENABLE_LLAMA)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg/custom_ports/llama-cpp/vcpkg.json" LLAMA_PORT_JSON)
    string(JSON ARBITERAI_LLAMACPP_BUILD GET "${LLAMA_PORT_JSON}" "version")
else()
    set(ARBITERAI_LLAMACPP_BUILD "disabled")
endif()

# Generate version header from template
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/arbiterAI/version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/arbiterAI/version.h"
    @ONLY
)

# Build identity (commits since the release tag, commit, dirty state),
# refreshed on every build so test builds can be told apart.
set(ARBITERAI_BUILD_INFO_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/arbiterAI/buildInfo.h")
add_custom_target(arbiterai_build_info
    COMMAND "${CMAKE_COMMAND}"
        -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -DOUTPUT=${ARBITERAI_BUILD_INFO_HEADER}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/buildInfo.cmake"
    BYPRODUCTS "${ARBITERAI_BUILD_INFO_HEADER}"
    COMMENT "Updating build info"
    VERBATIM
)

include(CMakePackageConfigHelpers)
include(GNUInstallDirs)

set(VERSION_CONFIG_PATH "${CMAKE_CURRENT_BINARY_DIR}/cmake")
set(PROJECT_VERSION_CONFIG_FILE "${VERSION_CONFIG_PATH}/arbiterAIConfigVersion.cmake")
set(PROJECT_CONFIG_FILE "${VERSION_CONFIG_PATH}/arbiterAIConfig.cmake")

write_basic_package_version_file(
    "${PROJECT_VERSION_CONFIG_FILE}"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY AnyNewerVersion
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/arbiterAIConfig.cmake.in"
    "${PROJECT_CONFIG_FILE}"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/arbiterAI"
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fdiagnostics-color=always")
option(BUILD_TESTING "Build the tests" ON)

include(cmake/webDashboard.cmake)

# Find dependencies
find_package(cpr CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(nlohmann_json_schema_validator CONFIG REQUIRED)
find_package(cxxopts CONFIG REQUIRED)
if(ARBITERAI_ENABLE_LLAMA)
    find_package(llama CONFIG REQUIRED)
    # libmtmd and llama-common are installed by our llama-cpp port but are not in
    # llama's CMake export set. llama-common is private to arbiterAI: its headers
    # must not appear in any public arbiterAI header.
    find_path(MTMD_INCLUDE_DIR NAMES mtmd.h REQUIRED)
    find_library(MTMD_LIBRARY NAMES mtmd REQUIRED)
    find_path(LLAMA_COMMON_INCLUDE_DIR NAMES chat.h PATH_SUFFIXES llama-common REQUIRED)
    find_library(LLAMA_COMMON_LIBRARY NAMES llama-common REQUIRED)
endif()
if(ARBITERAI_ENABLE_WHISPER)
    find_package(whisper CONFIG REQUIRED)
endif()
if(ARBITERAI_ENABLE_STABLE_DIFFUSION)
    find_package(stable-diffusion CONFIG REQUIRED)
    find_package(ZLIB REQUIRED)
endif()
if(ARBITERAI_ENABLE_VIBEVOICE)
    find_package(ggml CONFIG REQUIRED)
    # vibevoice.cpp installs a lib + header but no package config.
    find_path(VIBEVOICE_INCLUDE_DIR NAMES vibevoice_capi.h REQUIRED)
    find_library(VIBEVOICE_LIBRARY NAMES vibevoice REQUIRED)
endif()
if(ARBITERAI_ENABLE_QWEN_TTS)
    find_package(ggml CONFIG REQUIRED)
    # Our qwentts-cpp port installs a lib + header but no package config.
    find_path(QWENTTS_INCLUDE_DIR NAMES qwentts/qwen.h REQUIRED)
    find_library(QWENTTS_LIBRARY NAMES qwentts REQUIRED)
endif()
if(ARBITERAI_ENABLE_PARAKEET)
    find_package(ggml CONFIG REQUIRED)
    # Our parakeet-cpp port installs a lib + header but no package config. libparakeet is whisper.cpp's.
    find_path(PARAKEET_INCLUDE_DIR NAMES parakeet_capi.h REQUIRED)
    find_library(PARAKEET_LIBRARY NAMES parakeet-cpp REQUIRED)
endif()
if(ARBITERAI_ENABLE_SHERPA)
    # sherpa-onnx installs a header + several static libs but no package config.
    find_path(SHERPA_ONNX_INCLUDE_DIR NAMES sherpa-onnx/c-api/c-api.h REQUIRED)
    set(SHERPA_ONNX_LIBS "")
    foreach(_l sherpa-onnx-c-api sherpa-onnx-core sherpa-onnx-fst sherpa-onnx-fstfar
               sherpa-onnx-kaldifst-core kaldi-decoder-core kaldi-native-fbank-core
               ssentencepiece_core onnxruntime)
        find_library(SHERPA_LIB_${_l} NAMES ${_l} REQUIRED)
        list(APPEND SHERPA_ONNX_LIBS ${SHERPA_LIB_${_l}})
    endforeach()
    # kissfft-float is a standalone lib only in newer sherpa-onnx (>=1.12); older
    # versions (e.g. 1.10.39) fold kissfft into kaldi-native-fbank. Link only if present.
    find_library(SHERPA_LIB_kissfft-float NAMES kissfft-float)
    if(SHERPA_LIB_kissfft-float)
        list(APPEND SHERPA_ONNX_LIBS ${SHERPA_LIB_kissfft-float})
    endif()
endif()
if(ARBITERAI_ENABLE_ONNX_GENAI)
    # Prebuilt release: a header plus one shared library that dlopen's its
    # execution providers.  It must be deployed alongside the binary.
    find_path(ONNX_GENAI_INCLUDE_DIR NAMES ort_genai.h REQUIRED)
    find_library(ONNX_GENAI_LIBRARY NAMES onnxruntime-genai REQUIRED)
endif()
find_package(libgit2 CONFIG REQUIRED)
find_package(Threads REQUIRED)
if(ARBITERAI_ENABLE_LOOM)
    include(cmake/loomNative.cmake)
endif()
find_package(spdlog CONFIG REQUIRED)
find_path(PICOSHA2_INCLUDE_DIRS "picosha2.h")
find_package(OpenSSL REQUIRED)
find_package(httplib CONFIG REQUIRED)

set(arbiterai_src
    ./src/arbiterAI/arbiterAI.h
    ./src/arbiterAI/arbiterAI.cpp
    ./src/arbiterAI/cacheLookup.cpp
    ./src/arbiterAI/imageParts.cpp
    ./src/arbiterAI/base64.h
    ./src/arbiterAI/base64.cpp
    ./src/arbiterAI/wavAudio.h
    ./src/arbiterAI/wavAudio.cpp
    ./src/arbiterAI/chatClient.h
    ./src/arbiterAI/chatClient.cpp
    ./src/arbiterAI/cacheManager.h
    ./src/arbiterAI/cacheManager.cpp
    ./src/arbiterAI/sessionCache.h
    ./src/arbiterAI/sessionCache.cpp
    ./src/arbiterAI/cacheObservation.h
    ./src/arbiterAI/cacheObservation.cpp
    ./src/arbiterAI/costManager.h
    ./src/arbiterAI/costManager.cpp
    ./src/arbiterAI/modelManager.h
    ./src/arbiterAI/remoteConfigOptions.h
    ./src/arbiterAI/modelManager.cpp
    ./src/arbiterAI/runtimeOptions.h
    ./src/arbiterAI/runtimeOptions.cpp
    ./src/arbiterAI/modelDownloader.h
    ./src/arbiterAI/modelDownloader.cpp
    ./src/arbiterAI/fileVerifier.h
    ./src/arbiterAI/fileVerifier.cpp
    ./src/arbiterAI/configDownloader.h
    ./src/arbiterAI/configDownloader.cpp
    ./src/arbiterAI/hardwareDetector.h
    ./src/arbiterAI/hardwareDetector.cpp
    ./src/arbiterAI/modelFitCalculator.h
    ./src/arbiterAI/modelFitCalculator.cpp
    ./src/arbiterAI/telemetryCollector.h
    ./src/arbiterAI/telemetryCollector.cpp
    ./src/arbiterAI/storageManager.h
    ./src/arbiterAI/storageManager.cpp
    ./src/arbiterAI/versionInfo.cpp
    ./src/arbiterAI/computeGate.h
    ./src/arbiterAI/computeGate.cpp
    ./src/arbiterAI/hostLockWatcher.h
    ./src/arbiterAI/hostLockWatcher.cpp
    ./src/arbiterAI/quietMode.h
    ./src/arbiterAI/quietMode.cpp
    ./src/arbiterAI/huggingFace.h
    ./src/arbiterAI/huggingFace.cpp
    ./src/arbiterAI/providers/baseProvider.h
    ./src/arbiterAI/providers/baseProvider.cpp
    ./src/arbiterAI/providers/openai.h
    ./src/arbiterAI/providers/openai.cpp
    ./src/arbiterAI/providers/anthropic.h
    ./src/arbiterAI/providers/anthropic.cpp
    ./src/arbiterAI/providers/deepseek.h
    ./src/arbiterAI/providers/deepseek.cpp
    ./src/arbiterAI/providers/mock.h
    ./src/arbiterAI/providers/mock.cpp
    ./src/arbiterAI/thinkTags.h
    ./src/arbiterAI/thinkTags.cpp
   ./src/arbiterAI/providers/openrouter.h
   ./src/arbiterAI/providers/openrouter.cpp
)

if(ARBITERAI_ENABLE_LLAMA)
    list(APPEND arbiterai_src
        ./src/arbiterAI/modelRuntime.h
        ./src/arbiterAI/modelRuntime.cpp
        ./src/arbiterAI/llamaParams.h
        ./src/arbiterAI/llamaParams.cpp
        ./src/arbiterAI/llamaSampler.h
        ./src/arbiterAI/llamaSampler.cpp
        ./src/arbiterAI/llamaSpeculative.h
        ./src/arbiterAI/llamaSpeculative.cpp
        ./src/arbiterAI/chatFormat.h
        ./src/arbiterAI/chatFormat.cpp
        ./src/arbiterAI/chatBoundaryTemplates.h
        ./src/arbiterAI/promptCheckpoint.h
        ./src/arbiterAI/slotEngine.h
        ./src/arbiterAI/slotEngine.cpp
        ./src/arbiterAI/modelScheduling.h
        ./src/arbiterAI/modelScheduling.cpp
        ./src/arbiterAI/inferenceScheduler.h
        ./src/arbiterAI/inferenceScheduler.cpp
        ./src/arbiterAI/providers/llama.h
        ./src/arbiterAI/providers/llama.cpp
    )
endif()

if(ARBITERAI_ENABLE_WHISPER)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/whisper.h
        ./src/arbiterAI/providers/whisper.cpp
    )
endif()

if(ARBITERAI_ENABLE_STABLE_DIFFUSION)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/stableDiffusion.h
        ./src/arbiterAI/providers/stableDiffusion.cpp
    )
endif()

if(ARBITERAI_ENABLE_VIBEVOICE)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/vibevoice.h
        ./src/arbiterAI/providers/vibevoice.cpp
    )
endif()

if(ARBITERAI_ENABLE_QWEN_TTS)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/qwenTts.h
        ./src/arbiterAI/providers/qwenTts.cpp
    )
endif()

if(ARBITERAI_ENABLE_PARAKEET)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/parakeet.h
        ./src/arbiterAI/providers/parakeet.cpp
    )
endif()

if(ARBITERAI_ENABLE_LOOM)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/loom.h
        ./src/arbiterAI/providers/loom.cpp
        ./src/arbiterAI/providers/loomOwner.cpp
        ./src/arbiterAI/providers/loomController.cpp
        ./src/arbiterAI/providers/loomNative.cpp
    )
endif()

if(ARBITERAI_ENABLE_ORPHEUS)
    # dlopen-based: needs only libdl (already linked via CMAKE_DL_LIBS).
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/orpheus.h
        ./src/arbiterAI/providers/orpheus.cpp
    )
endif()

if(ARBITERAI_ENABLE_ONNX_GENAI)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/onnxGenai.h
        ./src/arbiterAI/providers/onnxGenai.cpp
    )
endif()

if(ARBITERAI_ENABLE_SHERPA)
    list(APPEND arbiterai_src
        ./src/arbiterAI/providers/sherpaOnnx.h
        ./src/arbiterAI/providers/sherpaOnnx.cpp
    )
endif()

# Embed the model config schema, so validation does not depend on the working directory
set(MODEL_CONFIG_SCHEMA "${CMAKE_CURRENT_SOURCE_DIR}/schemas/model_config.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MODEL_CONFIG_SCHEMA}")
file(READ "${MODEL_CONFIG_SCHEMA}" MODEL_CONFIG_SCHEMA_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," MODEL_CONFIG_SCHEMA_BYTES "${MODEL_CONFIG_SCHEMA_HEX}")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/arbiterAI/modelConfigSchemaData.cpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/arbiterAI/modelConfigSchemaData.cpp"
    @ONLY
)
list(APPEND arbiterai_src "${CMAKE_CURRENT_BINARY_DIR}/generated/arbiterAI/modelConfigSchemaData.cpp")

if(ARBITERAI_ENABLE_LLAMA)
    # llama.cpp compiles its generated build-info into an OBJECT library, whose
    # objects never reach the installed libllama-common.a.  Supplying them from
    # a separate archive keeps the definitions out of libarbiterai.a, which the
    # linker has already passed by the time it needs them.  libmtmd's helpers
    # lack their SHA-256 function the same way.
    add_library(arbiterai_llama_buildinfo STATIC
        ./src/arbiterAI/llamaBuildInfo.cpp
        ./src/arbiterAI/mtmdHash.cpp)
    target_include_directories(arbiterai_llama_buildinfo PRIVATE
        ${LLAMA_COMMON_INCLUDE_DIR}
        ${PICOSHA2_INCLUDE_DIRS}
        ${CMAKE_CURRENT_BINARY_DIR}/generated)
    set_property(TARGET arbiterai_llama_buildinfo PROPERTY POSITION_INDEPENDENT_CODE ON)
    set(_arbiterai_llama_libraries
        ${MTMD_LIBRARY} ${LLAMA_COMMON_LIBRARY} arbiterai_llama_buildinfo llama)
endif()

# Add library
add_library(arbiterai
    ${arbiterai_src}
)
add_dependencies(arbiterai arbiterai_build_info)

# Set PIC for this library
set_property(TARGET arbiterai PROPERTY POSITION_INDEPENDENT_CODE ON)

target_include_directories(arbiterai
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated>
        $<INSTALL_INTERFACE:include>
        $<INSTALL_INTERFACE:include/arbiterAI>
    PRIVATE
        ${PICOSHA2_INCLUDE_DIRS}
)

if(ARBITERAI_ENABLE_LLAMA)
    target_include_directories(arbiterai PUBLIC ${LLAMA_INCLUDE_DIRS})
    target_include_directories(arbiterai PRIVATE ${LLAMA_COMMON_INCLUDE_DIR} ${MTMD_INCLUDE_DIR})
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_LLAMA=1)
endif()

if(ARBITERAI_ENABLE_WHISPER)
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_WHISPER=1)
endif()

if(ARBITERAI_ENABLE_STABLE_DIFFUSION)
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_STABLE_DIFFUSION=1)
endif()

if(ARBITERAI_ENABLE_VIBEVOICE)
    target_include_directories(arbiterai PRIVATE ${VIBEVOICE_INCLUDE_DIR})
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_VIBEVOICE=1)
endif()

if(ARBITERAI_ENABLE_QWEN_TTS)
    target_include_directories(arbiterai PRIVATE ${QWENTTS_INCLUDE_DIR})
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_QWEN_TTS=1)
endif()

if(ARBITERAI_ENABLE_PARAKEET)
    target_include_directories(arbiterai PRIVATE ${PARAKEET_INCLUDE_DIR})
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_PARAKEET=1)
endif()

if(ARBITERAI_ENABLE_ORPHEUS)
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_ORPHEUS=1)
endif()

if(ARBITERAI_ENABLE_SHERPA)
    target_include_directories(arbiterai PRIVATE ${SHERPA_ONNX_INCLUDE_DIR})
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_SHERPA=1)
endif()

if(ARBITERAI_ENABLE_ONNX_GENAI)
    target_include_directories(arbiterai PRIVATE ${ONNX_GENAI_INCLUDE_DIR})
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_ONNX_GENAI=1)
endif()

if(ARBITERAI_ENABLE_LOOM)
    target_link_libraries(arbiterai PRIVATE ArbiterLoomNative::Adapter)
    target_compile_definitions(arbiterai PUBLIC ARBITERAI_ENABLE_LOOM=1)
endif()

target_link_libraries(arbiterai
    PUBLIC
        cpr::cpr
        nlohmann_json::nlohmann_json
        # libmtmd is static and calls into llama and ggml, so it comes first
        # Must follow llama-common: it references these symbols, and a static
        # archive only resolves against libraries listed after it.
        ${_arbiterai_llama_libraries}
        $<$<BOOL:${ARBITERAI_ENABLE_WHISPER}>:whisper>
        $<$<BOOL:${ARBITERAI_ENABLE_STABLE_DIFFUSION}>:stable-diffusion>
        $<$<BOOL:${ARBITERAI_ENABLE_STABLE_DIFFUSION}>:ZLIB::ZLIB>
        $<$<BOOL:${ARBITERAI_ENABLE_VIBEVOICE}>:${VIBEVOICE_LIBRARY}>
        $<$<BOOL:${ARBITERAI_ENABLE_QWEN_TTS}>:${QWENTTS_LIBRARY}>
        $<$<BOOL:${ARBITERAI_ENABLE_PARAKEET}>:${PARAKEET_LIBRARY}>
        $<$<OR:$<BOOL:${ARBITERAI_ENABLE_VIBEVOICE}>,$<BOOL:${ARBITERAI_ENABLE_QWEN_TTS}>,$<BOOL:${ARBITERAI_ENABLE_PARAKEET}>>:ggml::ggml>
        $<$<BOOL:${ARBITERAI_ENABLE_ONNX_GENAI}>:${ONNX_GENAI_LIBRARY}>
        libgit2::libgit2package
    PRIVATE
        spdlog::spdlog
        Threads::Threads
        nlohmann_json_schema_validator::validator
        OpenSSL::SSL
        OpenSSL::Crypto
        ${CMAKE_DL_LIBS}
)

if(ARBITERAI_ENABLE_SHERPA)
    # sherpa-onnx ships several interdependent static libs and no package config;
    # wrap them in a link group so the circular references resolve.
    target_link_libraries(arbiterai PRIVATE
        -Wl,--start-group ${SHERPA_ONNX_LIBS} -Wl,--end-group)
endif()
 
 if(BUILD_TESTING)
    find_package(GTest CONFIG REQUIRED)

    add_executable(arbiterai_tests
        tests/main.cpp
        tests/configTestSupport.cpp
        tests/configIsolationTests.cpp
        tests/modelManagerTests.cpp
        tests/wavAudioTests.cpp
        tests/loomConfigTests.cpp
        tests/modelConfigSchemaTests.cpp
        tests/modelDownloaderTests.cpp
        tests/configDownloaderTests.cpp
        tests/arbiterAITests.cpp
        tests/clientInstanceTests.cpp
        tests/httpClientTests.cpp
        tests/chatClientTests.cpp
        tests/providerTests.cpp
        tests/mockProviderTests.cpp
        tests/thinkTagsTests.cpp
        tests/runtimeOptionsTests.cpp
        tests/requestSchedulingTests.cpp
        tests/hardwareDetectorTests.cpp
        tests/telemetryCollectorTests.cpp
        tests/storageManagerTests.cpp
        tests/serverConnectTests.cpp
        tests/hostLockWatcherTests.cpp
        tests/huggingFaceTests.cpp
        tests/dashboardAssetsTests.cpp
        tests/dashboardServingTests.cpp
        tests/updateManagerTests.cpp
        tests/drainControllerTests.cpp
        tests/originGuardTests.cpp
        tests/requestLimitsTests.cpp
        tests/installerTests.cpp
        tests/installEnvironmentTests.cpp
        tests/updateStagingTests.cpp
        tests/updateApplierTests.cpp
        tests/autoUpdateTests.cpp
        tests/processEndTests.cpp
        tests/contentPartsTests.cpp
        tests/sessionCacheTests.cpp
        tests/cacheReusePolicyTests.cpp
        tests/cacheObservationTests.cpp
        tests/cacheLookupTests.cpp
        tests/imagePartsTests.cpp
        src/server/drainController.cpp
        src/server/originGuard.cpp
        src/server/requestLimits.cpp
        src/server/sessionCacheConfig.cpp
        src/server/serverSettings.cpp
        src/server/chatRequest.cpp
    )

    # Llama tests call route/accounting helpers even without the server executable.
    if(ARBITERAI_ENABLE_LLAMA)
        target_sources(arbiterai_tests PRIVATE
            tests/modelConfigHandlerTests.cpp
            tests/cacheLookupHttpTests.cpp
            tests/voiceHttpTests.cpp
            tests/serverSessionCacheTests.cpp
            tests/chatRequestTests.cpp
            src/server/routes.cpp)
        target_compile_definitions(arbiterai_tests PRIVATE ARBITERAI_TEST_SERVER_ROUTES=1)
    endif()

    if(ARBITERAI_ENABLE_LLAMA)
        target_sources(arbiterai_tests PRIVATE
            tests/localImageEntryTests.cpp
            tests/chatCompletionUsageTests.cpp
            tests/modelRuntimeTests.cpp
            tests/llamaParamsTests.cpp
            tests/llamaSamplerTests.cpp
            tests/chatFormatTests.cpp
            tests/llamaProviderTests.cpp
            tests/llamaSequenceStateTests.cpp
            tests/slotSessionStateTests.cpp
            tests/sessionCacheBenchmarkTests.cpp
            tests/coldPrefillBenchmarkTests.cpp
            tests/llamaVisionTests.cpp
            tests/inferenceSchedulerTests.cpp
            tests/modelSchedulingTests.cpp
        )
        target_compile_definitions(arbiterai_tests PRIVATE
            ARBITERAI_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    endif()

    if(ARBITERAI_ENABLE_WHISPER)
        target_sources(arbiterai_tests PRIVATE
            tests/whisperProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_STABLE_DIFFUSION)
        target_sources(arbiterai_tests PRIVATE
            tests/stableDiffusionProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_VIBEVOICE)
        target_sources(arbiterai_tests PRIVATE
            tests/vibevoiceProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_QWEN_TTS)
        target_sources(arbiterai_tests PRIVATE
            tests/qwenTtsProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_PARAKEET)
        target_sources(arbiterai_tests PRIVATE
            tests/parakeetProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_ORPHEUS)
        target_sources(arbiterai_tests PRIVATE
            tests/orpheusProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_SHERPA)
        target_sources(arbiterai_tests PRIVATE
            tests/sherpaOnnxProviderTests.cpp
        )
    endif()

    if(ARBITERAI_ENABLE_LOOM)
        target_sources(arbiterai_tests PRIVATE tests/loomNativeTests.cpp
            tests/loomProviderTests.cpp tests/loomNativeOwnerTests.cpp)
        target_link_libraries(arbiterai_tests PRIVATE ArbiterLoomNative::Adapter)
    endif()
    
    find_package(ZLIB REQUIRED)
    target_link_libraries(arbiterai_tests
        PRIVATE
            arbiterai
            arbiterai_dashboard_assets
            arbiterai_server_updates
            httplib::httplib
            spdlog::spdlog
            GTest::gtest
            GTest::gmock
            ZLIB::ZLIB
    )
    target_compile_definitions(arbiterai_tests PRIVATE ARBITERAI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(arbiterai_tests PRIVATE ${PICOSHA2_INCLUDE_DIRS})
    if(ARBITERAI_WEB_DASHBOARD)
        target_compile_definitions(arbiterai_tests PRIVATE
            ARBITERAI_DASHBOARD_ASSET_DIR="${ARBITERAI_DASHBOARD_ASSET_DIR}")
    endif()
endif()

add_executable(arbiterAI-cli
    examples/cli/main.cpp
)

target_link_libraries(arbiterAI-cli
    PRIVATE
        arbiterai
        cxxopts::cxxopts
)

add_executable(arbiterAI-mock
    examples/mock_example.cpp
)

target_link_libraries(arbiterAI-mock PRIVATE arbiterai)

add_executable(arbiterAI-proxy
    examples/proxy/main.cpp
)

target_link_libraries(arbiterAI-proxy
    PRIVATE
        arbiterai
        httplib::httplib
)

# the dashboard's routes, with the embedded files (cmake/webDashboard.cmake)
target_sources(arbiterai_dashboard_assets PRIVATE
    src/server/dashboardAssets.h
    src/server/dashboardAssets.cpp
)
target_link_libraries(arbiterai_dashboard_assets PUBLIC httplib::httplib)

# the server's release check, shared with the tests
add_library(arbiterai_server_updates STATIC
    src/server/updateManager.h
    src/server/updateManager.cpp
    src/server/updateRoutes.h
    src/server/updateRoutes.cpp
    src/server/installer.h
    src/server/installer.cpp
    src/server/installEnvironment.h
    src/server/installEnvironment.cpp
    src/server/updateStaging.h
    src/server/updateStaging.cpp
    src/server/updateApplier.h
    src/server/updateApplier.cpp
    src/server/autoUpdate.h
    src/server/autoUpdate.cpp
    src/server/processEnd.h
    src/server/processEnd.cpp
)
target_include_directories(arbiterai_server_updates PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/server")
target_include_directories(arbiterai_server_updates PRIVATE ${PICOSHA2_INCLUDE_DIRS})
target_link_libraries(arbiterai_server_updates
    PUBLIC
        nlohmann_json::nlohmann_json
        httplib::httplib
    PRIVATE
        cpr::cpr
        spdlog::spdlog
)

# the only repository the server checks for (and later installs) releases from;
# never a runtime setting
set(ARBITERAI_UPDATE_REPO "caseymcc/arbiterAI" CACHE STRING "GitHub owner/name the server checks for releases")

if(ARBITERAI_BUILD_SERVER)
add_executable(arbiterAI-server
    src/server/main.cpp
    src/server/routes.h
    src/server/routes.cpp
    src/server/chatRequest.h
    src/server/chatRequest.cpp
    src/server/drainController.h
    src/server/drainController.cpp
    src/server/originGuard.h
    src/server/originGuard.cpp
    src/server/requestLimits.h
    src/server/requestLimits.cpp
    src/server/sessionCacheConfig.h
    src/server/serverSettings.h
    src/server/sessionCacheConfig.cpp
    src/server/serverSettings.cpp
)

target_include_directories(arbiterAI-server
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/server
)

target_link_libraries(arbiterAI-server
    PRIVATE
        arbiterai
        arbiterai_dashboard_assets
        arbiterai_server_updates
        httplib::httplib
        spdlog::spdlog
)
target_compile_definitions(arbiterAI-server PRIVATE ARBITERAI_UPDATE_REPO="${ARBITERAI_UPDATE_REPO}")

if(TARGET arbiterai_tests)
    target_compile_definitions(arbiterai_tests PRIVATE
        ARBITERAI_SERVER_TEST_BINARY="$<TARGET_FILE:arbiterAI-server>")
    add_dependencies(arbiterai_tests arbiterAI-server)
endif()
endif()

install(
    TARGETS arbiterai
    EXPORT arbiterAITargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(
    DIRECTORY src/arbiterAI/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/arbiterAI
    FILES_MATCHING PATTERN "*.h"
    PATTERN "loomOwner.h" EXCLUDE
    PATTERN "loomController.h" EXCLUDE
)

if(ARBITERAI_ENABLE_LLAMA)
    install(TARGETS arbiterai_llama_buildinfo
        EXPORT arbiterAITargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

install(
    FILES "${CMAKE_CURRENT_BINARY_DIR}/generated/arbiterAI/version.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/arbiterAI"
)

install(
    FILES
        "${PROJECT_CONFIG_FILE}"
        "${PROJECT_VERSION_CONFIG_FILE}"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/arbiterAI"
)

install(
    EXPORT arbiterAITargets
    FILE arbiterAITargets.cmake
    NAMESPACE arbiterAI::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/arbiterAI"
)
