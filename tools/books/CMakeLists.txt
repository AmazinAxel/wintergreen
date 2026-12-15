cmake_minimum_required(VERSION 3.16)
project(books CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# LTO for the shipped tool only (-3 to -5% bake instructions, same output);
# the sanitized test build pulls this file in as a subdirectory and skips it.
# Fat objects, not CMake IPO: nixpkgs gcc has no gcc-ar, so check_ipo_supported
# says no; plain ar indexes fat objects and the linker still runs LTO.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
   AND CMAKE_BUILD_TYPE STREQUAL "Release")
  add_compile_options(-flto=auto -ffat-lto-objects)
  add_link_options(-flto=auto)
endif()

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LIB ${REPO_ROOT}/wintergreen)

# miniz, vendored: unzip for review, zip for the reviewed EPUB.
set(MINIZ_DIR ${REPO_ROOT}/third_party/miniz)
add_library(miniz STATIC
    ${MINIZ_DIR}/miniz.c
    ${MINIZ_DIR}/miniz_tdef.c
    ${MINIZ_DIR}/miniz_tinfl.c
    ${MINIZ_DIR}/miniz_zip.c)
target_include_directories(miniz PUBLIC ${MINIZ_DIR})

# Review + bake, without the terminal front end. The converter is the content
# pipeline only: WgbConverter includes DrawBuffer.h purely for constants.
# books_core is split along what the host tests (tools/tests) link, so a unit
# test build compiles only its part; books and convert_epubs take all of it.
find_package(Threads REQUIRED)  # the paginator bakes its four layouts in parallel
set(CORE_INCLUDES ${REPO_ROOT} ${REPO_ROOT}/wintergreen ${CMAKE_CURRENT_SOURCE_DIR})
# The device's read path.
add_library(core_read STATIC ${LIB}/content/wgb/WgbReader.cpp)
target_include_directories(core_read PUBLIC ${CORE_INCLUDES})
# Pages are baked with the device's own font: embed it, and rebuild when it changes.
set(READER_FONT ${REPO_ROOT}/resources/Libron.bin)
add_library(core_font STATIC ${CMAKE_CURRENT_SOURCE_DIR}/reader_font.cpp)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/reader_font.cpp PROPERTIES
    COMPILE_DEFINITIONS "WG_READER_FONT=\"${READER_FONT}\""
    OBJECT_DEPENDS ${READER_FONT})
target_link_libraries(core_font PUBLIC miniz)
target_include_directories(core_font PUBLIC ${CORE_INCLUDES})
# Line breaking and page fitting.
add_library(core_layout STATIC
    ${LIB}/content/TextLayout.cpp
    ${LIB}/content/hyphenation/Hyphenation.cpp)
target_include_directories(core_layout PUBLIC ${CORE_INCLUDES})
# Display lists from a paragraph stream.
add_library(core_bake STATIC
    ${LIB}/content/wgb/WgbParagraphs.cpp
    ${LIB}/content/wgb/WgbPaginator.cpp)
target_link_libraries(core_bake PUBLIC core_layout core_read Threads::Threads)
# Images and zip.
add_library(core_decode STATIC
    ${LIB}/content/ZipReader.cpp
    ${LIB}/content/ImageDecoder.cpp
    ${LIB}/content/JpegDecoder.cpp
    ${LIB}/content/PngDecoder.cpp)
target_link_libraries(core_decode PUBLIC miniz)
target_include_directories(core_decode PUBLIC ${CORE_INCLUDES})
# Chapter labels.
add_library(core_labels STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/labels.cpp
    ${LIB}/content/HtmlEntities.cpp)
target_include_directories(core_labels PUBLIC ${CORE_INCLUDES})
add_library(books_core STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/dom.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/review.cpp
    ${LIB}/content/XmlReader.cpp
    ${LIB}/content/CssParser.cpp
    ${LIB}/content/EpubParser.cpp
    ${LIB}/content/Book.cpp
    ${LIB}/content/wgb/WgbWriter.cpp
    ${LIB}/content/wgb/WgbConverter.cpp)
target_link_libraries(books_core PUBLIC core_bake core_decode core_font core_labels)

add_executable(books ${CMAKE_CURRENT_SOURCE_DIR}/main.cpp)
target_link_libraries(books PRIVATE books_core)
install(TARGETS books)

# Test driver for tools/tests/run.sh: bakes EPUBs with the proposed chapters,
# no prompts, no upload. Not installed.
add_executable(convert_epubs EXCLUDE_FROM_ALL ${REPO_ROOT}/tools/tests/convert_epubs.cpp)
target_link_libraries(convert_epubs PRIVATE books_core)
