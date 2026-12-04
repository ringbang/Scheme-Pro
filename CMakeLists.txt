cmake_minimum_required(VERSION 4.1.2)
project(SchemePro LANGUAGES CXX)

# C++ standard and compiler baseline settings
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile_commands.json for IDE and language server support
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Core utility library
add_library(UTILITY
    src/Exception.cpp
    src/Frame.cpp
    src/Datum.cpp
)
target_include_directories(UTILITY PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# Scheme interpreter library (depends on UTILITY)
add_library(SCHEME_LIB
    src/Reader.cpp
    src/Analyzer.cpp
    src/Evaluator.cpp
    src/Expander.cpp
)
target_include_directories(SCHEME_LIB PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(SCHEME_LIB PUBLIC
    UTILITY
)

# Main interpreter executable (depends on SCHEME_LIB)
add_executable(SCHEME_INT
    src/main.cpp
)
target_link_libraries(SCHEME_INT PRIVATE
    SCHEME_LIB
)

# OJ driver executable placed in repository root
add_executable(code
    src/oj_main.cpp
)
target_link_libraries(code PRIVATE
    SCHEME_LIB
)
target_compile_options(code PRIVATE ${SCHEME_WARNING_FLAGS})
set_target_properties(code PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Enable compiler warnings for project targets only
if(MSVC)
    set(SCHEME_WARNING_FLAGS /W4)
else()
    set(SCHEME_WARNING_FLAGS -Wall -Wextra)
endif()

target_compile_options(UTILITY PRIVATE ${SCHEME_WARNING_FLAGS})
target_compile_options(SCHEME_LIB PRIVATE ${SCHEME_WARNING_FLAGS})
target_compile_options(SCHEME_INT PRIVATE ${SCHEME_WARNING_FLAGS})