cmake_minimum_required(VERSION 3.21)
project(LFHFT LANGUAGES CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

add_library(lfhft_core STATIC
    src/quant.cpp
    src/scenario.cpp
    src/analysis.cpp
    src/factor_model.cpp
)
target_include_directories(lfhft_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")

add_executable(lfhft src/main.cpp)
target_link_libraries(lfhft PRIVATE lfhft_core)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(lfhft_core PUBLIC -Wall -Wextra -Wpedantic "$<$<CONFIG:Release>:-O2>")
endif()
if(MINGW)
    target_link_options(lfhft_core INTERFACE -static-libgcc -static-libstdc++)
endif()

if(BUILD_TESTING)
    add_executable(native-test tests/native.cpp)
    target_link_libraries(native-test PRIVATE lfhft_core)

    # The native suite uses assertions for both checks and test operations.
    if(MSVC)
        target_compile_options(native-test PRIVATE /UNDEBUG)
    else()
        target_compile_options(native-test PRIVATE -UNDEBUG)
    endif()

    set(native_test_directory "${CMAKE_BINARY_DIR}/test-run")
    file(MAKE_DIRECTORY "${native_test_directory}/data")
    add_test(NAME native_replay COMMAND native-test)
    set_tests_properties(native_replay PROPERTIES WORKING_DIRECTORY "${native_test_directory}")

    find_program(NODE_EXECUTABLE NAMES node node.exe)
    if(NODE_EXECUTABLE)
        add_test(NAME node_research
            COMMAND "${NODE_EXECUTABLE}" --test tests/mcp.test.mjs tests/analysis.test.mjs)
        set_tests_properties(node_research PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    else()
        message(WARNING "Node.js was not found. Only native CTest tests will be registered.")
    endif()
endif()
