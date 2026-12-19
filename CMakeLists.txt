cmake_minimum_required(VERSION 3.16)
project(spaghetti_bench LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(ncnn CONFIG REQUIRED)

add_executable(spaghetti-bench src/bench.cpp)
target_link_libraries(spaghetti-bench PRIVATE ncnn)

add_executable(spaghetti-snapshot src/snapshot.cpp)
target_include_directories(spaghetti-snapshot PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/deps/ncnn/src")
target_link_libraries(spaghetti-snapshot PRIVATE ncnn)

add_executable(spaghetti-standard src/standard.c src/snapshot.cpp)
target_compile_features(spaghetti-standard PRIVATE c_std_99)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" SPAGHETTI_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
target_compile_definitions(spaghetti-standard PRIVATE SPAGHETTI_CASCADE SPAGHETTI_VERSION="${SPAGHETTI_VERSION}")
if(NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    target_compile_definitions(spaghetti-standard PRIVATE SPAGHETTI_VIDEO)
endif()
target_include_directories(spaghetti-standard PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/deps/ncnn/src")
target_link_libraries(spaghetti-standard PRIVATE ncnn)

include(CTest)
if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME service_signals
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_service_signals.py"
                $<TARGET_FILE:spaghetti-standard>)
    set_tests_properties(service_signals PROPERTIES TIMEOUT 180)
endif()
