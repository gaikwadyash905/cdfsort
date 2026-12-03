cmake_minimum_required(VERSION 3.14)
project(cdfsort LANGUAGES CXX)

add_library(cdfsort INTERFACE)
add_library(cdfsort::cdfsort ALIAS cdfsort)
target_include_directories(cdfsort INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_features(cdfsort INTERFACE cxx_std_17)

option(CDFSORT_BUILD_TESTS "Build cdfsort tests and benchmarks" ${PROJECT_IS_TOP_LEVEL})
if(CDFSORT_BUILD_TESTS)
  enable_testing()
  add_executable(test_cdfsort tests/test_cdfsort.cpp)
  target_link_libraries(test_cdfsort PRIVATE cdfsort::cdfsort)
  add_test(NAME cdfsort_fuzz COMMAND test_cdfsort 500)

  add_executable(bench_cdfsort bench/bench.cpp)
  target_link_libraries(bench_cdfsort PRIVATE cdfsort::cdfsort)
endif()

option(CDFSORT_BUILD_BENCH_SUITES "Build unified benchmark runner (vqsort, ips4o, ips2ra, LearnedSort)" OFF)
if(CDFSORT_BUILD_BENCH_SUITES)
  set(HWY_ENABLE_CONTRIB ON CACHE BOOL "" FORCE)
  set(HWY_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(HWY_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
  set(HWY_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/highway EXCLUDE_FROM_ALL)

  add_executable(bench_suites bench/bench_suites.cpp)
  target_compile_features(bench_suites PRIVATE cxx_std_17)
  target_compile_options(bench_suites PRIVATE -O3 -march=native)
  target_include_directories(bench_suites PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/highway
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ips4o-benchmark-suite/extern/ips4o_journal/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ips4o-benchmark-suite/extern/ips2ra_journal/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ips4o-benchmark-suite/extern/ips2ra_journal/extern/tlx
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ips4o-benchmark-suite/extern/tbb/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/LearnedSort/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/LearnedSort/third_party/pdqsort
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/LearnedSort/third_party/ska_sort
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/LearnedSort/third_party/BlockQuicksort
  )
  target_link_libraries(bench_suites PRIVATE cdfsort::cdfsort hwy hwy_contrib)
endif()
