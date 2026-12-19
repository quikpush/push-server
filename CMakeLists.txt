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

find_package(asio CONFIG REQUIRED)
find_package(Catch2 CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(Drogon CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(stduuid CONFIG REQUIRED)
find_package(toml11 CONFIG REQUIRED)
find_package(yaml-cpp CONFIG REQUIRED)

set(PUSHSERVER_FILES
    src/pushserver/auth/httpsessionvalidator.cpp
    src/pushserver/auth/httpsessionvalidator.hpp
    src/pushserver/auth/isessionvalidator.hpp
    src/pushserver/auth/sessionidentity.cpp
    src/pushserver/auth/sessionidentity.hpp
    src/pushserver/data/ipushdevicestore.hpp
    src/pushserver/data/pushdevicerepository.cpp
    src/pushserver/data/pushdevicerepository.hpp
    src/pushserver/http/httpapi.cpp
    src/pushserver/http/httpapi.hpp
    src/pushserver/http/requests.cpp
    src/pushserver/http/requests.hpp
    src/pushserver/kratos/kratosclient.cpp
    src/pushserver/kratos/kratosclient.hpp
    src/pushserver/kratos/kratosyamlconfig.cpp
    src/pushserver/kratos/kratosyamlconfig.hpp
    src/pushserver/kratos/types.hpp
    src/pushserver/net/httpclientpool.cpp
    src/pushserver/net/httpclientpool.hpp
    src/pushserver/net/url.cpp
    src/pushserver/net/url.hpp
    src/pushserver/options.cpp
    src/pushserver/options.hpp
    src/pushserver/push/devicetokenhash.cpp
    src/pushserver/push/devicetokenhash.hpp
    src/pushserver/push/httpfcmtransport.cpp
    src/pushserver/push/httpfcmtransport.hpp
    src/pushserver/push/ifcmtransport.hpp
    src/pushserver/push/pushserver.cpp
    src/pushserver/push/pushserver.hpp
    src/pushserver/push/serviceaccountjwt.cpp
    src/pushserver/push/serviceaccountjwt.hpp
    src/pushserver/utils/base64.cpp
    src/pushserver/utils/base64.hpp
    src/pushserver/utils/error.hpp
    src/pushserver/utils/json.cpp
    src/pushserver/utils/json.hpp
    src/pushserver/utils/hash.hpp
    src/pushserver/utils/logger.cpp
    src/pushserver/utils/logger.hpp
    src/pushserver/utils/operationlimiter.cpp
    src/pushserver/utils/operationlimiter.hpp
    src/pushserver/utils/secret.cpp
    src/pushserver/utils/secret.hpp
)

set(PUSHSERVER_TEST_FILES
    src/tests/support/fakefcmtransport.cpp
    src/tests/support/fakefcmtransport.hpp
    src/tests/support/fakekratos.cpp
    src/tests/support/fakekratos.hpp
    src/tests/support/fakepushdevicestore.cpp
    src/tests/support/fakepushdevicestore.hpp
    src/tests/support/fakesessionvalidator.cpp
    src/tests/support/fakesessionvalidator.hpp
    src/tests/support/gate.cpp
    src/tests/support/gate.hpp
    src/tests/support/signingkey.cpp
    src/tests/support/signingkey.hpp
    src/tests/test_devicetokenhash.cpp
    src/tests/test_httpapi.cpp
    src/tests/test_httpapi_auth.cpp
    src/tests/test_httpserver.cpp
    src/tests/test_kratosclient.cpp
    src/tests/test_kratosyamlconfig.cpp
    src/tests/test_options.cpp
    src/tests/test_pushdevicerepository.cpp
    src/tests/test_pushserver.cpp
    src/tests/test_requests.cpp
    src/tests/test_sessionidentity.cpp
    src/tests/test_utils.cpp
)

source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/src FILES ${PUSHSERVER_FILES} ${PUSHSERVER_TEST_FILES})

# Everything but main.cpp, so the tests link the same code as the executable
add_library(pushserver-core STATIC ${PUSHSERVER_FILES})
target_include_directories(pushserver-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(pushserver-core PUBLIC
    asio::asio
    Drogon::Drogon
    fmt::fmt
    nlohmann_json::nlohmann_json
    OpenSSL::Crypto
    OpenSSL::SSL
    stduuid
    toml11::toml11
    yaml-cpp::yaml-cpp
)

if(WIN32)
    target_link_libraries(pushserver-core PUBLIC ws2_32 wsock32)
    target_compile_definitions(pushserver-core PUBLIC _WIN32_WINNT=0x0601 INCL_EXTRA_HTON_FUNCTIONS)
endif()

add_executable(pushserver
    src/pushserver/main.cpp
    vcpkg.json
)
target_link_libraries(pushserver PRIVATE pushserver-core CLI11::CLI11)

add_executable(pushserver-tests ${PUSHSERVER_TEST_FILES})
target_link_libraries(pushserver-tests PRIVATE pushserver-core Catch2::Catch2WithMain)
target_compile_definitions(pushserver-tests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:_CRT_SECURE_NO_WARNINGS>) # for std::getenv

foreach(target IN ITEMS pushserver-core pushserver pushserver-tests)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

enable_testing()
add_test(NAME pushserver-tests COMMAND pushserver-tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# The Visual Studio generator writes no compile_commands.json, so lint.cmake reads the include
# directories and definitions from this file instead
file(GENERATE
    OUTPUT "${CMAKE_BINARY_DIR}/lint-flags.cmake"
    CONTENT "set(LINT_INCLUDE_DIRS \"$<TARGET_PROPERTY:pushserver,INCLUDE_DIRECTORIES>;$<TARGET_PROPERTY:pushserver-tests,INCLUDE_DIRECTORIES>\")\nset(LINT_DEFINITIONS \"$<TARGET_PROPERTY:pushserver,COMPILE_DEFINITIONS>;$<TARGET_PROPERTY:pushserver-tests,COMPILE_DEFINITIONS>\")\n"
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