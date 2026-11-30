cmake_minimum_required(VERSION 3.21)
project(OrzAudioCore VERSION 1.5.0 LANGUAGES C CXX)

set(ORZ_PROFILE "full" CACHE STRING "Decoder profile: builtin-lite, full, server")
set_property(CACHE ORZ_PROFILE PROPERTY STRINGS builtin-lite full server)
if(ORZ_PROFILE STREQUAL "builtin-lite")
    set(ORZ_PROFILE_ID 0)
elseif(ORZ_PROFILE STREQUAL "full")
    set(ORZ_PROFILE_ID 1)
elseif(ORZ_PROFILE STREQUAL "server")
    set(ORZ_PROFILE_ID 2)
else()
    message(FATAL_ERROR "Unknown ORZ_PROFILE: ${ORZ_PROFILE}")
endif()
option(ORZ_BUILD_SHARED "Build a shared OrzAudioCore library" OFF)
option(ORZ_BUILD_TESTS "Build ABI consumer tests" ON)
option(ORZ_BUILD_FUZZERS "Build the fuzz target" OFF)
option(ORZ_FUZZ_USE_LIBFUZZER "Use libFuzzer instead of the built-in mutator driver" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(ORZ_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(ORZ_SOURCE "${ORZ_ROOT}/Sources/OrzAudioKitCXX")
set(ORZ_THIRDPARTY "${ORZ_ROOT}/Libraries/OrzAudioKit/thirdparty")
set(ORZ_NATIVE_LIB "${ORZ_ROOT}/Libraries/OrzAudioKit/native" CACHE PATH "Prebuilt dependency directory")

set(ORZ_BUILTIN_SOURCES
    ${ORZ_SOURCE}/dispatch/audio_engine.c
    ${ORZ_SOURCE}/dispatch/orz_dispatch.c
    ${ORZ_SOURCE}/bp/bp_impl.c
    ${ORZ_SOURCE}/midi/midi_impl.c
    ${ORZ_SOURCE}/ym6/ym6_impl.c
    ${ORZ_SOURCE}/ym6/lhasa_adapter.c
    ${ORZ_SOURCE}/ym6/lhasa/lh5_decoder.c
    ${ORZ_SOURCE}/ym6/unlzh_ym.c)

set(ORZ_FULL_SOURCES
    ${ORZ_SOURCE}/openmpt/openmpt_impl.c
    ${ORZ_SOURCE}/gme/gme_impl.c
    ${ORZ_SOURCE}/asap/asap_impl.c
    ${ORZ_SOURCE}/sidplayfp/sidplayfp_impl.cpp
    ${ORZ_SOURCE}/sc68/sc68_impl.c
    ${ORZ_SOURCE}/v2m/v2m_native_impl.cpp
    ${ORZ_SOURCE}/uade/uade_native_ahx.c
    ${ORZ_SOURCE}/adplug/adplug_impl.c
    ${ORZ_SOURCE}/adplug/adplug_wrap.cpp
    ${ORZ_SOURCE}/helpers/cxx_helpers.cpp)

set(ORZ_LIBRARY_TYPE STATIC)
if(ORZ_BUILD_SHARED)
    set(ORZ_LIBRARY_TYPE SHARED)
endif()
add_library(OrzAudioCore ${ORZ_LIBRARY_TYPE} ${ORZ_BUILTIN_SOURCES})
add_library(OrzAudioCore::OrzAudioCore ALIAS OrzAudioCore)
target_include_directories(OrzAudioCore
    PUBLIC $<BUILD_INTERFACE:${ORZ_SOURCE}/include> $<INSTALL_INTERFACE:include>
    PRIVATE ${ORZ_SOURCE}/dispatch ${ORZ_THIRDPARTY})
target_compile_definitions(OrzAudioCore PRIVATE ORZ_AUDIO_CORE_BUILD=1 ORZ_PROFILE_ID=${ORZ_PROFILE_ID})
if(WIN32 AND ORZ_BUILD_SHARED)
    # DLL consumers must use dllimport; the build defines dllexport.
    target_compile_definitions(OrzAudioCore PUBLIC ORZ_AUDIO_CORE_SHARED)
endif()
if(ORZ_BUILD_SHARED AND UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    target_link_options(OrzAudioCore PRIVATE
        "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/orz-audio-core.map")
    set_property(TARGET OrzAudioCore APPEND PROPERTY
        LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/orz-audio-core.map")
endif()
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    # Builtin MIDI and BP synthesis use libm. Keep it a transitive dependency
    # because consumers may link the static OrzAudioCore archive.
    target_link_libraries(OrzAudioCore PUBLIC m)
endif()
if(MSVC)
    # stdatomic.h is opt-in on MSVC; orz_dispatch.c uses atomic_int for cancel.
    target_compile_options(OrzAudioCore PRIVATE /experimental:c11atomics)
endif()
if(ANDROID)
    # Android 15+ 支持 16KB 页;Play 要求新提交的 native 库按 16KB 对齐。
    target_link_options(OrzAudioCore PRIVATE "LINKER:-z,max-page-size=16384")
endif()

if(ORZ_PROFILE STREQUAL "builtin-lite")
    target_sources(OrzAudioCore PRIVATE ${ORZ_SOURCE}/stub_decoders.c)
else()
    target_sources(OrzAudioCore PRIVATE ${ORZ_FULL_SOURCES})
    find_package(ZLIB REQUIRED)
    target_include_directories(OrzAudioCore PRIVATE
        ${ORZ_THIRDPARTY}/sidplayfp ${ORZ_THIRDPARTY}/adplug ${ORZ_THIRDPARTY}/binio
        ${ORZ_THIRDPARTY}/sc68 ${ORZ_THIRDPARTY}/v2m_headers ${ORZ_THIRDPARTY}/v2m_headers/v2m
        ${ORZ_THIRDPARTY}/ahx2play ${ORZ_THIRDPARTY}/uade_combined/include
        ${ORZ_THIRDPARTY}/uade_combined ${ORZ_THIRDPARTY}/uade_combined/frontends/include)
    target_compile_definitions(OrzAudioCore PRIVATE ORZ_HAVE_OPENMPT ORZ_HAVE_GME)
    foreach(dependency openmpt gme sidplayfp adplug binio asap sc68 v2m ahx2play)
        # NO_CMAKE_FIND_ROOT_PATH:Android/iOS 工具链把 CMAKE_FIND_ROOT_PATH_MODE_LIBRARY
        # 设成 ONLY,不关掉的话显式 PATHS 也会被重新定向到 sysroot,永远找不到这些归档。
        find_library(ORZ_${dependency}_LIB NAMES ${dependency}
            PATHS ${ORZ_NATIVE_LIB} NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
        target_link_libraries(OrzAudioCore PRIVATE ${ORZ_${dependency}_LIB})
    endforeach()
    # Keep zlib after static decoder archives so GNU ld --as-needed records
    # libz in the shared object's DT_NEEDED list.
    target_link_libraries(OrzAudioCore PUBLIC ZLIB::ZLIB)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS OrzAudioCore EXPORT OrzAudioCoreTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${ORZ_SOURCE}/include/orz_audio_core.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT OrzAudioCoreTargets NAMESPACE OrzAudioCore:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/OrzAudioCore)
configure_package_config_file(cmake/OrzAudioCoreConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/OrzAudioCoreConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/OrzAudioCore)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/OrzAudioCoreConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/OrzAudioCoreConfig.cmake
              ${CMAKE_CURRENT_BINARY_DIR}/OrzAudioCoreConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/OrzAudioCore)
configure_file(cmake/orz-audio-core.pc.in ${CMAKE_CURRENT_BINARY_DIR}/orz-audio-core.pc @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/orz-audio-core.pc DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)

if(ORZ_BUILD_FUZZERS)
    add_executable(orz_fuzz_decoder Tests/Fuzz/fuzz_decoder.c)
    target_link_libraries(orz_fuzz_decoder PRIVATE OrzAudioCore::OrzAudioCore)
    if(ORZ_FUZZ_USE_LIBFUZZER)
        # Coverage-guided libFuzzer (needs a clang that ships libclang_rt.fuzzer).
        if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
            message(FATAL_ERROR "ORZ_FUZZ_USE_LIBFUZZER requires Clang")
        endif()
        target_compile_definitions(orz_fuzz_decoder PRIVATE ORZ_FUZZ_LIBFUZZER=1)
        target_compile_options(orz_fuzz_decoder PRIVATE -fsanitize=fuzzer,address -fno-omit-frame-pointer)
        target_link_options(orz_fuzz_decoder PRIVATE -fsanitize=fuzzer,address)
    else()
        # Portable fallback: same entry point, deterministic mutator, ASan/UBSan.
        target_compile_options(orz_fuzz_decoder PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(orz_fuzz_decoder PRIVATE -fsanitize=address,undefined)
    endif()
endif()

if(ORZ_BUILD_TESTS)
    enable_testing()
    # Release/RelWithDebInfo define NDEBUG, which would compile every assert()
    # in the tests away. Keep them active so CI actually checks something.
    if(MSVC)
        set(ORZ_TEST_NDEBUG_OFF /UNDEBUG)
    else()
        set(ORZ_TEST_NDEBUG_OFF -UNDEBUG)
    endif()
    add_executable(orz_abi_consumer Tests/SDK/abi_consumer.c)
    target_compile_options(orz_abi_consumer PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_abi_consumer PRIVATE OrzAudioCore::OrzAudioCore)
    add_test(NAME orz_abi_consumer COMMAND orz_abi_consumer)
    add_executable(orz_abi_v11 Tests/SDK/abi_v11.c)
    target_compile_options(orz_abi_v11 PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_abi_v11 PRIVATE OrzAudioCore::OrzAudioCore)
    # Hermetic: writes its own minimal MIDI file, so CI does not need the
    # (gitignored) conformance fixtures.
    add_test(NAME orz_abi_v11 COMMAND orz_abi_v11)
    add_executable(orz_abi_cpp_consumer Tests/SDK/abi_consumer.cpp)
    target_compile_options(orz_abi_cpp_consumer PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_abi_cpp_consumer PRIVATE OrzAudioCore::OrzAudioCore)
    add_test(NAME orz_abi_cpp_consumer COMMAND orz_abi_cpp_consumer)
    add_executable(orz_parallel_conformance Tests/SDK/parallel_conformance.c)
    target_compile_options(orz_parallel_conformance PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_parallel_conformance PRIVATE OrzAudioCore::OrzAudioCore)
    add_test(NAME orz_parallel_conformance COMMAND orz_parallel_conformance)

    # ThreadSanitizer target: two interleaved handles + 12 parallel decoders.
    # POSIX threads only; the Windows CI job builds the lite profile without a
    # pthread shim, and the TSan job runs on Linux anyway.
    if(UNIX)
        find_package(Threads REQUIRED)
        add_executable(orz_multithread_stress Tests/SDK/multithread_stress.c)
        target_compile_options(orz_multithread_stress PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_multithread_stress PRIVATE OrzAudioCore::OrzAudioCore Threads::Threads)
        add_test(NAME orz_multithread_stress COMMAND orz_multithread_stress)
    endif()
    add_executable(orz_artifact_probe Tests/SDK/artifact_probe.c)
    target_compile_options(orz_artifact_probe PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_artifact_probe PRIVATE OrzAudioCore::OrzAudioCore)
    add_test(NAME orz_artifact_probe COMMAND orz_artifact_probe --self-check)
    add_executable(orz_benchmark Tests/Benchmarks/benchmark.c)
    target_compile_options(orz_benchmark PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_benchmark PRIVATE OrzAudioCore::OrzAudioCore)
    add_executable(orz_conformance Tests/conformance/conformance.c)
    target_compile_options(orz_conformance PRIVATE ${ORZ_TEST_NDEBUG_OFF})
target_link_libraries(orz_conformance PRIVATE OrzAudioCore::OrzAudioCore)
    if(ANDROID)
        set_target_properties(orz_conformance PROPERTIES LINKER_LANGUAGE CXX)
    endif()
    if(UNIX)
        target_link_libraries(orz_conformance PRIVATE m)
    endif()
endif()
