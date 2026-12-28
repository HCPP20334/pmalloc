cmake_minimum_required(VERSION 3.20)
project(pmalloc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)
add_library(pmalloc INTERFACE)
target_include_directories(pmalloc INTERFACE src)
target_link_libraries(pmalloc INTERFACE Threads::Threads ${CMAKE_DL_LIBS})
if(MSVC)
  target_compile_options(pmalloc INTERFACE /arch:AVX2 /EHsc /utf-8)
else()
  target_compile_options(pmalloc INTERFACE -march=native)
endif()

foreach(name bench count ptype_ex)
  add_executable(${name} bench/${name}.cpp)
  target_link_libraries(${name} PRIVATE pmalloc)
endforeach()
target_compile_definitions(bench PRIVATE USE_PM)

add_executable(pptr_bench bench/pptr_bench_console.cpp)
target_link_libraries(pptr_bench PRIVATE pmalloc)

enable_testing()
add_test(NAME ptype_ex COMMAND ptype_ex)
# 1 прогон, 4 потока, гонка 500 мс; код 1 = рваное чтение под pin
add_test(NAME pptr_race COMMAND pptr_bench 1 4 500)
set_tests_properties(pptr_race PROPERTIES TIMEOUT 300)
