# Benchmarks of the schematic (see bench/README.md): the viewer's headless
# sources, no naja, SDL or GL. With NAJA_SCHEMATIC_BENCHMARK_CODSPEED, the
# benchmark library is the pinned CodSpeed-compatible build of Google
# Benchmark (CI); otherwise an installed Google Benchmark.
option(NAJA_SCHEMATIC_BENCHMARK_CODSPEED "Build the benchmarks for CodSpeed" OFF)

if(NAJA_SCHEMATIC_BENCHMARK_CODSPEED)
  include(FetchContent)
  if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
  endif()
  set(BENCHMARK_ENABLE_TESTING OFF)
  set(BENCHMARK_ENABLE_INSTALL OFF)
  set(CODSPEED_MODE simulation CACHE STRING "Build mode for CodSpeed")
  FetchContent_Declare(codspeed_benchmark
    # codspeed-cpp v2.4.0 (as naja's)
    URL https://github.com/CodSpeedHQ/codspeed-cpp/archive/f5a917fdd14db7293bd37acb682873fec19f8b6c.tar.gz
    URL_HASH SHA256=c762ab075afbf52d50b588c5af1132e01e34ac332988bd54e9ef519fc2bf0036
    SOURCE_SUBDIR google_benchmark
  )
  FetchContent_MakeAvailable(codspeed_benchmark)
  set_property(DIRECTORY "${codspeed_benchmark_SOURCE_DIR}/google_benchmark"
    PROPERTY EXCLUDE_FROM_ALL TRUE)
else()
  find_package(benchmark REQUIRED)
endif()

list(TRANSFORM HEADLESS_SOURCES PREPEND "${CMAKE_SOURCE_DIR}/" REGEX "^src/")
add_executable(schematic_bench SchematicBench.cpp TreeBench.cpp TraceBench.cpp OpenInstanceBench.cpp ${HEADLESS_SOURCES})
find_package(Threads REQUIRED)
target_link_libraries(schematic_bench PRIVATE benchmark::benchmark Threads::Threads)
target_compile_definitions(schematic_bench PRIVATE
  NAJA_SCHEMATIC_VERSION_STRING="${NAJA_SCHEMATIC_VERSION}"
)
