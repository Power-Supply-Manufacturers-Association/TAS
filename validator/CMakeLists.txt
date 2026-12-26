cmake_minimum_required(VERSION 3.18.0)
project(tas_validator CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_CXX_FLAGS MATCHES "-W")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra")
endif()

option(BUILD_TAS_VALIDATOR_TESTS "Build the C++ unit tests" ON)

include(FetchContent)

# nlohmann/json — same tag MAS pins.
FetchContent_Declare(json
  GIT_REPOSITORY https://github.com/nlohmann/json/
  GIT_TAG tags/v3.11.2)

# pybind11 for the Python module.
FetchContent_Declare(pybind11
  GIT_REPOSITORY https://github.com/pybind/pybind11.git
  GIT_TAG tags/v2.13.6)

if(EMSCRIPTEN)
  # the browser build needs only the C++ cores and embind (see the tas_metrics block below)
  FetchContent_MakeAvailable(json)
else()
  FetchContent_MakeAvailable(json pybind11)
endif()

find_package(Python3 COMPONENTS Interpreter REQUIRED)

# --- generated check-code inventories (ABT #549) ------------------------------
# PartValidator::check_codes() / circuit_check_codes() must list exactly the
# codes emit() (or an equivalent Finding/CorpusFinding constructor) can produce.
# A hand-typed literal drifts the moment a check is added without also editing
# this second place -- it already had twice, and a third addition was mid-flight
# when this was found. tools/gen_check_codes.py derives the list straight from
# the emitting call sites, so there is nothing left to hand-maintain: adding a
# check's emit() call is enough, the next build regenerates the inventory.
# tests/test_validator.cpp's "check_codes matches emit() call sites" TEST_CASE
# independently re-derives the same sets at test time and asserts equality with
# the compiled-in check_codes()/circuit_check_codes(), so a stale generated file
# (this custom command not re-run, or a hand-edit) still fails loudly.
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/tas_validator")
file(MAKE_DIRECTORY "${GEN_DIR}")
set(CHECK_CODES_GEN_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_check_codes.py")

# Every source that can raise a per-part Finding: every src/*.cpp EXCEPT the
# CIAS circuit checker (circuits.cpp), which has its own separate
# circuit_check_codes() inventory below. Globbed, not enumerated, so a new
# check-family .cpp is picked up automatically -- no list here to forget.
file(GLOB PART_CHECK_SRC_PATHS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
list(REMOVE_ITEM PART_CHECK_SRC_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/src/circuits.cpp")

add_custom_command(
  OUTPUT "${GEN_DIR}/check_codes.inc"
  COMMAND Python3::Interpreter "${CHECK_CODES_GEN_SCRIPT}"
          --src-dir "${CMAKE_CURRENT_SOURCE_DIR}/src"
          --exclude circuits.cpp
          --aggregate push_back:1
          --format cpp-list
          --out "${GEN_DIR}/check_codes.inc"
  DEPENDS "${CHECK_CODES_GEN_SCRIPT}" ${PART_CHECK_SRC_PATHS}
  COMMENT "Deriving PartValidator::check_codes() from emit() call sites (ABT #549)"
  VERBATIM)

add_custom_command(
  OUTPUT "${GEN_DIR}/circuit_check_codes.inc"
  COMMAND Python3::Interpreter "${CHECK_CODES_GEN_SCRIPT}"
          --src-dir "${CMAKE_CURRENT_SOURCE_DIR}/src"
          --file circuits.cpp
          --format cpp-list
          --out "${GEN_DIR}/circuit_check_codes.inc"
  DEPENDS "${CHECK_CODES_GEN_SCRIPT}" "${CMAKE_CURRENT_SOURCE_DIR}/src/circuits.cpp"
  COMMENT "Deriving circuit_check_codes() from emit() call sites (ABT #549)"
  VERBATIM)

add_custom_target(tas_validator_generated_check_codes
  DEPENDS "${GEN_DIR}/check_codes.inc" "${GEN_DIR}/circuit_check_codes.inc")

# --- generated build fingerprint (ABT #397) -----------------------------------
# Several out-of-source build-* directories all configure against this SAME
# validator/src -- each is only as fresh as its own last rebuild, and nothing
# stops a consumer importing a .so that is hours stale relative to the tree
# (bit ABT #552's investigation for real). tools/gen_build_fingerprint.py
# hashes validator/src/*.cpp + validator/include/tas_validator/*.hpp by
# CONTENT (never mtime -- mtimes survive touch/checkout/rsync unchanged) into
# a single sha256 baked into the module as tas::build_fingerprint() /
# tas_validator.build_fingerprint(). tools/check_freshness.py (or
# tests/test_validator.cpp's guard test) recomputes the SAME hash from
# whatever is on disk right now and compares -- a mismatch means the loaded
# artifact predates source it should reflect, regardless of which build-*
# directory produced it or what its mtime says.
set(BUILD_FINGERPRINT_GEN_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_build_fingerprint.py")
file(GLOB FINGERPRINT_INPUT_HEADERS CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/include/tas_validator/*.hpp")
file(GLOB FINGERPRINT_INPUT_SRCS CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

add_custom_command(
  OUTPUT "${GEN_DIR}/build_fingerprint.inc"
  COMMAND Python3::Interpreter "${BUILD_FINGERPRINT_GEN_SCRIPT}"
          --validator-dir "${CMAKE_CURRENT_SOURCE_DIR}"
          --emit-header "${GEN_DIR}/build_fingerprint.inc"
  DEPENDS "${BUILD_FINGERPRINT_GEN_SCRIPT}" ${FINGERPRINT_INPUT_SRCS} ${FINGERPRINT_INPUT_HEADERS}
  COMMENT "Fingerprinting validator/src + validator/include by content (ABT #397)"
  VERBATIM)

add_custom_target(tas_validator_generated_build_fingerprint
  DEPENDS "${GEN_DIR}/build_fingerprint.inc")

# --- core library (pure C++, no Python) --------------------------------------
add_library(tas_validator_core STATIC
  src/helpers.cpp
  src/eseries.cpp
  src/corpus.cpp
  src/validator.cpp
  src/build_info.cpp
  src/magnetics.cpp
  src/capacitors.cpp
  src/resistors.cpp
  src/mosfets.cpp
  src/diodes.cpp
  src/igbts.cpp
  src/bjts.cpp
  src/varistors.cpp
  src/connectors.cpp
  src/contacts.cpp
  src/relays.cpp
  src/switches.cpp
  src/protection.cpp
  src/thyristor.cpp
  src/jfet.cpp
  src/optocoupler.cpp
  src/leds.cpp
  src/rf_transistors.cpp
  src/potentiometers.cpp
  src/connector_accessories.cpp
  src/thermal.cpp
  src/filters.cpp
  src/rf_filters.cpp
  src/thermistors.cpp
  src/analog.cpp
  src/controllers.cpp
  src/time_bases.cpp
  src/circuits.cpp)
add_dependencies(tas_validator_core tas_validator_generated_check_codes
                  tas_validator_generated_build_fingerprint)
target_include_directories(tas_validator_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(tas_validator_core PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/generated")
# The PEAS sibling repo supplies resolve_dimensional_values (header-only), the one
# rule for collapsing a dimensionWithTolerance to a scalar (corpus.cpp reads a
# zener's breakdownVoltage through it). Same workspace-layout requirement as CIAS.
set(PEAS_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../PEAS/src")
if(NOT EXISTS "${PEAS_SRC_DIR}/DimensionJson.hpp")
  message(FATAL_ERROR "PEAS sibling repo not found next to TAS (${PEAS_SRC_DIR}) -- the PSMA workspace layout is required")
endif()
target_include_directories(tas_validator_core PRIVATE "${PEAS_SRC_DIR}")
target_link_libraries(tas_validator_core PUBLIC nlohmann_json::nlohmann_json)

# --- Python module -----------------------------------------------------------
if(NOT EMSCRIPTEN)
  pybind11_add_module(tas_validator src/bindings.cpp)
  target_link_libraries(tas_validator PRIVATE tas_validator_core)
endif()

# --- C++ unit tests (Catch2, run the binary directly — no ctest) -------------
if(BUILD_TAS_VALIDATOR_TESTS AND NOT EMSCRIPTEN)
  FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.8.1)
  FetchContent_MakeAvailable(Catch2)

  add_executable(tas_validator_tests tests/test_validator.cpp)
  target_link_libraries(tas_validator_tests PRIVATE tas_validator_core Catch2::Catch2WithMain)
  # The ruling-236 cases compare scalar() with PEAS resolve_dimensional_values itself.
  target_include_directories(tas_validator_tests PRIVATE "${PEAS_SRC_DIR}")
  # ABT #549 guard test: re-derive the check-code inventories at test time and
  # assert they equal the compiled-in check_codes()/circuit_check_codes(), so a
  # code emitted from a check but never regenerated into (or hand-removed from)
  # the generated header still fails the suite instead of only drifting the docs.
  target_compile_definitions(tas_validator_tests PRIVATE
    TAS_VALIDATOR_GEN_SCRIPT="${CHECK_CODES_GEN_SCRIPT}"
    TAS_VALIDATOR_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src")
  # ABT #397 guard test: recompute the build fingerprint fresh from
  # validator/ at TEST time and assert it equals the compiled-in
  # tas::build_fingerprint(), same idea as the #549 check_codes guard above.
  target_compile_definitions(tas_validator_tests PRIVATE
    TAS_VALIDATOR_FINGERPRINT_SCRIPT="${BUILD_FINGERPRINT_GEN_SCRIPT}"
    TAS_VALIDATOR_ROOT_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

  # --- the revert counter-check harness --------------------------------------
  # A SECOND test binary, built from the same sources with
  # TAS_VALIDATOR_REVERT_HARNESS defined, whose emit() honours the
  # TAS_VALIDATOR_SUPPRESS environment variable (see validator.hpp). Running a
  # check's tests with its own code suppressed is the mechanical equivalent of
  # deleting the check and rebuilding -- it is how "revert the fix and confirm
  # the test fails" is actually performed here, per code, in seconds instead of
  # a rebuild each. The shipped library and the Python module NEVER see this
  # define, so nothing in production can be switched off from the environment.
  add_library(tas_validator_core_revert STATIC $<TARGET_PROPERTY:tas_validator_core,SOURCES>)
  add_dependencies(tas_validator_core_revert tas_validator_generated_check_codes
                    tas_validator_generated_build_fingerprint)
  target_include_directories(tas_validator_core_revert PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_include_directories(tas_validator_core_revert PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/generated" "${PEAS_SRC_DIR}")
  target_link_libraries(tas_validator_core_revert PUBLIC nlohmann_json::nlohmann_json)
  target_compile_definitions(tas_validator_core_revert PUBLIC TAS_VALIDATOR_REVERT_HARNESS)

  add_executable(tas_validator_tests_revert tests/test_validator.cpp)
  target_link_libraries(tas_validator_tests_revert PRIVATE tas_validator_core_revert
                        Catch2::Catch2WithMain)
  target_include_directories(tas_validator_tests_revert PRIVATE "${PEAS_SRC_DIR}")
  target_compile_definitions(tas_validator_tests_revert PRIVATE
    TAS_VALIDATOR_GEN_SCRIPT="${CHECK_CODES_GEN_SCRIPT}"
    TAS_VALIDATOR_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src"
    TAS_VALIDATOR_FINGERPRINT_SCRIPT="${BUILD_FINGERPRINT_GEN_SCRIPT}"
    TAS_VALIDATOR_ROOT_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
endif()

# --- tas_metrics: the database QUALITY score (Alf, 2026-10-17) ---------------
# One C++ implementation of the per-part weighted checklist in
# scripts/metrics_spec.json, linked against Blade Runner directly. Python gets
# the pybind11 module `tas_metrics` (scripts/db_metrics.py drives it); the
# browser gets an emscripten module from the same sources:
#   emcmake cmake -B build-wasm -DBUILD_TAS_VALIDATOR_TESTS=OFF && cmake --build build-wasm --target tas_metrics_wasm
add_library(tas_metrics_core STATIC metrics/src/metrics.cpp)
target_include_directories(tas_metrics_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/metrics/include")
target_link_libraries(tas_metrics_core PUBLIC tas_validator_core)

if(EMSCRIPTEN)
  add_executable(tas_metrics_wasm metrics/src/bindings_wasm.cpp)
  target_link_libraries(tas_metrics_wasm PRIVATE tas_metrics_core)
  target_link_options(tas_metrics_wasm PRIVATE --bind -sMODULARIZE=1 -sEXPORT_NAME=TasMetrics
                      -sALLOW_MEMORY_GROWTH=1 -sDISABLE_EXCEPTION_CATCHING=0)
  target_compile_options(tas_metrics_core PRIVATE -fexceptions)
  target_compile_options(tas_validator_core PRIVATE -fexceptions)
  target_compile_options(tas_metrics_wasm PRIVATE -fexceptions)
else()
  pybind11_add_module(tas_metrics metrics/src/bindings_py.cpp)
  target_link_libraries(tas_metrics PRIVATE tas_metrics_core)
  if(BUILD_TAS_VALIDATOR_TESTS)
    add_executable(tas_metrics_tests metrics/tests/test_metrics.cpp)
    target_link_libraries(tas_metrics_tests PRIVATE tas_metrics_core Catch2::Catch2WithMain)
  endif()
endif()
