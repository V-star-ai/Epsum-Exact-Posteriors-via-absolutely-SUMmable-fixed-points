cmake_minimum_required(VERSION 3.20)
project(ESOPBaseline VERSION 1.0.0 LANGUAGES C CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "The native watchdog and positivity adapter require Linux.")
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  # Preserve project-relative source locations in diagnostics and __FILE__.
  get_filename_component(EPSUM_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
  add_compile_options("-ffile-prefix-map=${EPSUM_SOURCE_DIR}=."
                      "-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=.")
endif()
set(REDIP_NATIVE_PREFIX "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/native" CACHE PATH "Native dependency prefix")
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
set(CMAKE_BUILD_RPATH "${REDIP_NATIVE_PREFIX}/lib")
set(CMAKE_INSTALL_RPATH "$ORIGIN/../../lib")
add_library(esop_core STATIC
  src/synthesis/algebra/algebra.cpp
  src/synthesis/frontend/program.cpp
  src/synthesis/semantics/transformer.cpp
  src/synthesis/synthesis/constraints.cpp
  src/synthesis/synthesis/groebner.cpp
  src/synthesis/synthesis/solver.cpp
  src/synthesis/synthesis/template.cpp
  src/finite_mass.c
  src/runtime.cpp
  src/baseline.cpp
)
target_include_directories(esop_core PUBLIC src src/synthesis ${FLINT_INCLUDE_DIR} ${GMP_INCLUDE_DIR} ${Z3_INCLUDE_DIR} ${JSON_INCLUDE_DIR})
target_link_libraries(esop_core PUBLIC ${FLINT_LIBRARY} ${GMPXX_LIBRARY} ${GMP_LIBRARY} ${MPFR_LIBRARY} ${Z3_LIBRARY} Threads::Threads)
target_compile_options(esop_core PRIVATE -Wall -Wextra -Wpedantic)
add_executable(esop-infer src/baseline.cpp)
target_compile_definitions(esop-infer PRIVATE EPSUM_BASELINE_MAIN)
target_link_libraries(esop-infer PRIVATE esop_core)
include(CTest)
if(BUILD_TESTING)
  find_package(Python3 3.9 COMPONENTS Interpreter REQUIRED)
  set(ESOP_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../tests/baseline")
  add_executable(test_finite_mass "${ESOP_TEST_DIR}/test_finite_mass.c" src/finite_mass.c)
  target_include_directories(test_finite_mass PRIVATE src ${Z3_INCLUDE_DIR})
  target_link_libraries(test_finite_mass PRIVATE ${Z3_LIBRARY})
  target_compile_options(test_finite_mass PRIVATE -UNDEBUG)
  add_test(NAME finite_mass COMMAND test_finite_mass)
  foreach(name runtime inference)
    add_executable(test_${name} "${ESOP_TEST_DIR}/test_${name}.cpp")
    target_link_libraries(test_${name} PRIVATE esop_core)
    target_compile_options(test_${name} PRIVATE -UNDEBUG)
    add_test(NAME ${name} COMMAND test_${name} "${CMAKE_CURRENT_SOURCE_DIR}/..")
  endforeach()
  add_test(NAME positivity_source COMMAND ${Python3_EXECUTABLE} -B "${ESOP_TEST_DIR}/test_positivity_source.py")
  add_test(NAME synthesis_source COMMAND ${Python3_EXECUTABLE} -B "${ESOP_TEST_DIR}/test_synthesis_source.py")
endif()
install(TARGETS esop-infer RUNTIME DESTINATION bin)
