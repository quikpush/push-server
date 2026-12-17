cmake_minimum_required(VERSION 3.20)

project(pushserver VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The static Windows triplets build the dependencies with the static MSVC runtime, so match it here
if(VCPKG_TARGET_TRIPLET MATCHES "windows-static$")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Every executable and library goes to bin/ (multi-config generators add a Debug/ or Release/ subfolder)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/bin)

find_package(nlohmann_json CONFIG REQUIRED)

source_group("" FILES
    src/pushserver/main.cpp
    vcpkg.json
)

add_executable(pushserver
    src/pushserver/main.cpp
    vcpkg.json
)

target_include_directories(pushserver PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(pushserver PRIVATE nlohmann_json::nlohmann_json)

if(MSVC)
    target_compile_options(pushserver PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(pushserver PRIVATE -Wall -Wextra -Wpedantic)
endif()

# The Visual Studio generator writes no compile_commands.json, so lint.cmake reads the include
# directories and definitions from this file instead
file(GENERATE
    OUTPUT "${CMAKE_BINARY_DIR}/lint-flags.cmake"
    CONTENT "set(LINT_INCLUDE_DIRS \"$<TARGET_PROPERTY:pushserver,INCLUDE_DIRECTORIES>\")\nset(LINT_DEFINITIONS \"$<TARGET_PROPERTY:pushserver,COMPILE_DEFINITIONS>\")\n"
)

# Coding standard checks (docs/CodingStandards.md): cmake --build build --target lint
add_custom_target(lint
    COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/lint.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    USES_TERMINAL
    VERBATIM
)

# Reformats every C++ file with clang-format: cmake --build build --target format
add_custom_target(format
    COMMAND ${CMAKE_COMMAND} -DFIX=ON -DSTEPS=format -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/lint.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    USES_TERMINAL
    VERBATIM
)
