cmake_minimum_required(VERSION 3.16)
project(wintergreen_tests CXX C)

# Host tests, built by tools/tests/run.sh: every unit test, the book test and
# the sanitized books pipeline (convert_epubs), all under ASan/UBSan at -O1.
# The core sources come from tools/books' own lists (its core_* parts), so each
# is compiled once for the tests and the bake alike, and a unit-test-only run
# compiles only the parts the tests link; only the two firmware-only display
# sources and the index are listed here.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Non-empty, so tools/books does not pick Release (-O3 -DNDEBUG: the tests are
# asserts). Debug adds -g only; the optimisation level is the one below.
set(CMAKE_BUILD_TYPE Debug)
set(SAN -fsanitize=address,undefined -fno-sanitize-recover=undefined)
add_compile_options(-O1 ${SAN})
add_link_options(${SAN})

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(LIB ${REPO_ROOT}/wintergreen)

add_subdirectory(${REPO_ROOT}/tools/books books EXCLUDE_FROM_ALL)

include_directories(${REPO_ROOT} ${LIB} ${REPO_ROOT}/tools/books ${REPO_ROOT}/third_party/miniz)

# Firmware-only sources the tests draw with.
add_library(gray STATIC ${LIB}/display/DrawBuffer.cpp ${LIB}/display/GrayPage.cpp)
add_library(index STATIC ${LIB}/content/BookIndex.cpp ${LIB}/content/CoverPaths.cpp)

function(wg_test name)
  add_executable(${name} ${CMAKE_CURRENT_SOURCE_DIR}/${name}.cpp)
  target_link_libraries(${name} PRIVATE ${ARGN})
endfunction()

set(UNIT_TESTS json_scan_test lut_test blit_test blank_para_test stretch_lut_test font_test
    labels_test book_index_test baked_line_test gray_page_test hold_wait_test decode_test
    hostile_book_test)
wg_test(json_scan_test)
wg_test(lut_test)
wg_test(hold_wait_test)
wg_test(blit_test gray)
wg_test(blank_para_test core_layout)
wg_test(stretch_lut_test core_decode)
wg_test(decode_test core_decode)
wg_test(font_test core_font)
wg_test(hostile_book_test books_core)
wg_test(labels_test core_labels)
wg_test(book_index_test index core_read)
wg_test(baked_line_test gray core_bake core_font)
wg_test(gray_page_test gray core_bake core_font)
wg_test(paginate_book_test core_read)

# What run.sh builds, one target per kind of run: CMake's Makefiles build the
# targets named on one command line one after another, its dependencies in
# parallel. convert_epubs comes from tools/books.
add_custom_target(unit_tests)
add_dependencies(unit_tests ${UNIT_TESTS})
add_custom_target(book_tests)
add_dependencies(book_tests unit_tests paginate_book_test)
add_custom_target(bake_tests)
add_dependencies(bake_tests book_tests convert_epubs)
