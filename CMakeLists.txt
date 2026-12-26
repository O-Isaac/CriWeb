cmake_minimum_required(VERSION 3.26)
project(criweb LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
cmake_policy(SET CMP0091 NEW)

find_package(Python 3.10 REQUIRED COMPONENTS Interpreter Development.Module)
find_package(nanobind CONFIG REQUIRED)
find_package(Threads REQUIRED)

set(V ${CMAKE_CURRENT_SOURCE_DIR}/vendor/CriCodecs/src)
file(GLOB vendor_sources
    ${V}/usm/usm_crypto.cpp ${V}/usm/usm_reader.cpp ${V}/usm/*key_recovery.cpp
    ${V}/hca/hca_crypto.cpp ${V}/hca/hca_decoder.cpp ${V}/hca/hca_encoder.cpp ${V}/hca/hca_packing.cpp
    ${V}/hca/hca_reader.cpp ${V}/hca/hca_transform.cpp ${V}/hca/hca_key_recovery.cpp
    ${V}/adx/*.cpp ${V}/ahx/*.cpp ${V}/cpk/*.cpp ${V}/awb/*.cpp ${V}/utf/*.cpp ${V}/utilities/*.cpp ${V}/video/*.cpp ${V}/wav/*.cpp)

# same rounding on every compiler (no implicit FMA)
if(MSVC)
    add_compile_options(/utf-8 /bigobj /EHsc)
    add_compile_definitions(NOMINMAX)
    # static C++ runtime: the wheel does not need the VC++ redistributable
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
else()
    add_compile_options(-ffp-contract=off)
endif()

add_library(cricodecs_min STATIC ${vendor_sources})
target_include_directories(cricodecs_min PUBLIC ${V} ${V}/../include)
target_link_libraries(cricodecs_min PUBLIC Threads::Threads)
set_target_properties(cricodecs_min PROPERTIES POSITION_INDEPENDENT_CODE ON)

nanobind_add_module(_core NB_STATIC src/criweb.cpp src/audio.cpp src/aac.cpp)
target_include_directories(_core PRIVATE src)
target_link_libraries(_core PRIVATE cricodecs_min)

# Embedded AAC-LC encoder (VisualOn vo-aacenc, Apache-2.0) for browser-friendly audio.
set(VOAAC ${CMAKE_CURRENT_SOURCE_DIR}/vendor/vo-aacenc)
file(GLOB voaac_sources
    ${VOAAC}/aacenc/basic_op/*.c
    ${VOAAC}/aacenc/src/*.c
    ${VOAAC}/common/*.c)
add_library(voaacenc STATIC ${voaac_sources})
target_include_directories(voaacenc PUBLIC
    ${VOAAC}/aacenc/inc
    ${VOAAC}/aacenc/basic_op
    ${VOAAC}/common/include)
if(MSVC)
    target_compile_options(voaacenc PRIVATE /std:c11 /w)
else()
    set_target_properties(voaacenc PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
    target_compile_options(voaacenc PRIVATE -w)
endif()
set_target_properties(voaacenc PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(voaacenc PRIVATE __unused=)
target_link_libraries(_core PRIVATE voaacenc)
if(UNIX AND NOT APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(_core PRIVATE -static-libstdc++ -static-libgcc)
endif()

install(TARGETS _core DESTINATION criweb)
