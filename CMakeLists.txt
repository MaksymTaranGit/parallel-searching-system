cmake_minimum_required(VERSION 3.20)
project(ParallelSearchEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
include(FetchContent)

find_path(ASIO_INCLUDE_DIR asio.hpp)
if(NOT ASIO_INCLUDE_DIR)
    FetchContent_Declare(
        asio
        GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
        GIT_TAG asio-1-30-2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(asio)
    set(ASIO_INCLUDE_DIR "${asio_SOURCE_DIR}/asio/include" CACHE PATH "" FORCE)
endif()

set(CROW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CROW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    Crow
    GIT_REPOSITORY https://github.com/CrowCpp/Crow.git
    GIT_TAG v1.2.0
    GIT_SHALLOW TRUE
)

set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
    GIT_SHALLOW TRUE
)

set(HTTPLIB_COMPILE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.18.1
    GIT_SHALLOW TRUE
)

FetchContent_MakeAvailable(Crow nlohmann_json httplib)

option(BUILD_TESTS "Build unit tests" OFF)

add_library(search_core_lib STATIC
    src/core/thread_pool.cpp
    src/core/hash_table.cpp
    src/core/index_shard.cpp
    src/core/inverted_index.cpp
    src/nlp/tokenizer.cpp
    src/nlp/ollama_client.cpp
    src/engine/search_engine.cpp
)

target_include_directories(search_core_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(search_core_lib
    PUBLIC
        Threads::Threads
    PRIVATE
        nlohmann_json::nlohmann_json
        httplib::httplib
)

add_executable(search_server
    src/main.cpp
    src/api/server_controller.cpp
)

target_link_libraries(search_server PRIVATE
    search_core_lib
    Crow::Crow
    nlohmann_json::nlohmann_json
)

add_executable(search
    clients/cli/main.cpp
    clients/cli/cli_client.cpp
)

target_include_directories(search PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/clients/cli
)

target_link_libraries(search PRIVATE
    nlohmann_json::nlohmann_json
    httplib::httplib
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(search_core_lib PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(search_server PRIVATE -Wall -Wextra -Wpedantic)
elseif(MSVC)
    target_compile_options(search_core_lib PRIVATE /utf-8)
    target_compile_options(search_server PRIVATE /utf-8)
endif()
if(WIN32)
    target_compile_definitions(search_core_lib PUBLIC _WIN32_WINNT=0x0A00)
endif()

if(BUILD_TESTS)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(googletest)

    enable_testing()
    include(GoogleTest)

    add_executable(unit_tests
        tests/test_hash_table.cpp
        tests/test_thread_pool.cpp
        tests/test_inverted_index.cpp
        tests/test_tokenizer.cpp
        tests/test_search_engine.cpp
        tests/test_ollama_client.cpp
    )

    target_include_directories(unit_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )

    target_link_libraries(unit_tests PRIVATE
        search_core_lib
        GTest::gtest_main
        nlohmann_json::nlohmann_json
        httplib::httplib
        Threads::Threads
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(unit_tests PRIVATE -Wall -Wextra -Wpedantic)
    elseif(MSVC)
        target_compile_options(unit_tests PRIVATE /utf-8)
    endif()

    gtest_discover_tests(unit_tests DISCOVERY_TIMEOUT 30)
endif()