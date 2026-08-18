cmake_minimum_required(VERSION 3.20)

project(async_forward_proxy VERSION 1.0.0 LANGUAGES CXX)

if(POLICY CMP0167)
    cmake_policy(SET CMP0167 NEW)
endif()

option(PROXY_BUILD_TESTS "Enable integration tests" ON)

find_package(Boost 1.74 REQUIRED)
find_package(Threads REQUIRED)

add_executable(async-forward-proxy
    src/main.cpp
    src/config.cpp
    src/logger.cpp
    src/proxy_server.cpp
)

target_include_directories(async-forward-proxy PRIVATE include ${Boost_INCLUDE_DIRS})
target_compile_features(async-forward-proxy PRIVATE cxx_std_20)
target_compile_definitions(async-forward-proxy PRIVATE
    BOOST_ASIO_NO_DEPRECATED
    BOOST_ERROR_CODE_HEADER_ONLY
)
target_link_libraries(async-forward-proxy PRIVATE Threads::Threads)

if(MSVC)
    target_compile_options(async-forward-proxy PRIVATE /W4 /permissive-)
else()
    target_compile_options(async-forward-proxy PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS async-forward-proxy RUNTIME DESTINATION bin)

if(PROXY_BUILD_TESTS)
    enable_testing()
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(
            NAME proxy-integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration_test.py
                    $<TARGET_FILE:async-forward-proxy>
        )
        set_tests_properties(proxy-integration PROPERTIES TIMEOUT 30)
    endif()
endif()
