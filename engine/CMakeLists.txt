cmake_minimum_required(VERSION 3.25)
project(obl_engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(OBL_BUILD_TESTS "Build the engine test suite" ON)
option(OBL_BUILD_PYTHON "Build the Python extension module" OFF)
option(OBL_SANITIZE "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(OBL_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(obl_engine STATIC
  src/analytics.cpp
  src/decimal.cpp
  src/detector.cpp
  src/flow.cpp
  src/heatmap.cpp
  src/metrics.cpp
  src/order_book.cpp
  src/symbol_engine.cpp
  src/synchronizer.cpp)
target_include_directories(obl_engine PUBLIC include)
target_compile_options(obl_engine PRIVATE
  -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror
  # Fused multiply-add would make results depend on the CPU.
  -ffp-contract=off)

if(OBL_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(Catch2
    URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
    URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d)
  FetchContent_MakeAvailable(Catch2)
  list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)

  add_executable(obl_tests
    tests/test_analytics.cpp
    tests/test_decimal.cpp
    tests/test_detector.cpp
    tests/test_flow.cpp
    tests/test_heatmap.cpp
    tests/test_metrics.cpp
    tests/test_order_book.cpp
    tests/test_order_book_property.cpp
    tests/test_synchronizer.cpp
    tests/test_synchronizer_simulation.cpp)
  target_link_libraries(obl_tests PRIVATE obl_engine Catch2::Catch2WithMain)
  target_compile_options(obl_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Werror)

  enable_testing()
  include(Catch)
  catch_discover_tests(obl_tests)
endif()

if(OBL_BUILD_PYTHON)
  find_package(Python 3.12 REQUIRED COMPONENTS Interpreter Development.Module)
  find_package(nanobind CONFIG REQUIRED)
  set_target_properties(obl_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)
  nanobind_add_module(_core bindings/module.cpp)
  target_link_libraries(_core PRIVATE obl_engine)
  install(TARGETS _core LIBRARY DESTINATION obl_engine)
endif()
