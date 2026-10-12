cmake_minimum_required(VERSION 3.20)
project(Epsum VERSION 1.0.0 LANGUAGES CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "The native watchdog and benchmark launcher currently require Linux.")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  # Keep source locations independent of the machine used to build the package.
  add_compile_options("-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=."
                      "-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=.")
endif()
option(REDIP_SANITIZE "Enable address and undefined-behavior sanitizers" OFF)
set(REDIP_NATIVE_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/third_party/native" CACHE PATH "Optional native dependency prefix")
list(PREPEND CMAKE_PREFIX_PATH "${REDIP_NATIVE_PREFIX}")
find_path(FLINT_INCLUDE_DIR flint/fmpq_mpoly.h REQUIRED)
find_path(GMP_INCLUDE_DIR gmpxx.h REQUIRED)
find_path(Z3_INCLUDE_DIR z3++.h REQUIRED)
find_path(JSON_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
find_library(FLINT_LIBRARY NAMES flint REQUIRED)
find_library(GMPXX_LIBRARY NAMES gmpxx REQUIRED)
find_library(GMP_LIBRARY NAMES gmp REQUIRED)
find_library(MPFR_LIBRARY NAMES mpfr REQUIRED)
find_library(Z3_LIBRARY NAMES z3 REQUIRED)
find_package(Threads REQUIRED)
set(REDIP_SOURCES
  src/algebra/algebra.cpp
  src/certification/polydisc.cpp
  src/certification/kernels.cpp
  src/driver/inference.cpp
  src/driver/runtime.cpp
  src/frontend/program.cpp
  src/semantics/transformer.cpp
  src/synthesis/constraints.cpp
  src/synthesis/groebner.cpp
  src/synthesis/solver.cpp
  src/synthesis/template.cpp
)
add_library(redip_core STATIC ${REDIP_SOURCES})
target_include_directories(redip_core PUBLIC src ${FLINT_INCLUDE_DIR} ${GMP_INCLUDE_DIR} ${Z3_INCLUDE_DIR} ${JSON_INCLUDE_DIR})
target_link_libraries(redip_core PUBLIC ${FLINT_LIBRARY} ${GMPXX_LIBRARY} ${GMP_LIBRARY} ${MPFR_LIBRARY} ${Z3_LIBRARY} Threads::Threads)
target_compile_options(redip_core PRIVATE -Wall -Wextra -Wpedantic)
if(REDIP_SANITIZE)
  target_compile_options(redip_core PUBLIC -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
  target_link_options(redip_core PUBLIC -fsanitize=address,undefined)
endif()
# Installed binaries resolve bundled dependencies relative to their location.
set(CMAKE_BUILD_RPATH "${REDIP_NATIVE_PREFIX}/lib")
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib")
add_executable(redip-infer src/driver/cli.cpp)
target_link_libraries(redip-infer PRIVATE redip_core)
include(CTest)
if(BUILD_TESTING)
  file(GLOB REDIP_TESTS CONFIGURE_DEPENDS "tests/test_*.cpp")
  foreach(source IN LISTS REDIP_TESTS)
    get_filename_component(name "${source}" NAME_WE)
    add_executable(${name} "${source}")
    target_link_libraries(${name} PRIVATE redip_core)
    target_compile_options(${name} PRIVATE -UNDEBUG)
    if(name STREQUAL "test_algebra")
      target_link_options(${name} PRIVATE "-Wl,--wrap=fmpq_mpoly_factor")
    endif()
    if(name STREQUAL "test_runtime")
      add_dependencies(${name} redip-infer)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endforeach()
endif()
install(TARGETS redip-infer RUNTIME DESTINATION bin)
if(EXISTS "${REDIP_NATIVE_PREFIX}/lib")
  install(DIRECTORY "${REDIP_NATIVE_PREFIX}/lib/" DESTINATION lib FILES_MATCHING PATTERN "*.so*")
endif()
