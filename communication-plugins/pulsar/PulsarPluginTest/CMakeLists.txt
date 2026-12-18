include(FetchContent)

add_executable(PulsarPluginTests
    PulsarTransportTests.cpp
    "${CMAKE_SOURCE_DIR}/PulsarPlugin/TransportPulsar.cpp"
    "${CMAKE_SOURCE_DIR}/PulsarPlugin/PulsarClient.cpp"
    "${CMAKE_SOURCE_DIR}/PulsarPlugin/PulsarServer.cpp"
)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
)

# Static /MT in the parent. ON would leave gtest on the DLL CRT and LNK2038.
# gmock is unused. On macOS 26 its sources pick up a newer gtest from
# /usr/local/include and fail to compile.
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# gtest publishes this same directory as SYSTEM. CMake then keeps it as
# -isystem, which is searched after Homebrew's -I/usr/local/include. The
# macOS 26 image has a newer gtest there, and that header calls
# testing::internal::PrintStringTo(string_view), which v1.17.0 does not
# define. A different path stays a normal -I and is searched first.
# Copy, rather than adding the original directory: that path is already a
# SYSTEM include, and CMake keeps the SYSTEM entry.
set(_bundled_gtest "${CMAKE_CURRENT_BINARY_DIR}/bundled-gtest-include")
file(MAKE_DIRECTORY "${_bundled_gtest}")
file(COPY "${googletest_SOURCE_DIR}/googletest/include/gtest" DESTINATION "${_bundled_gtest}")
if(NOT EXISTS "${_bundled_gtest}/gtest/gtest.h")
    message(FATAL_ERROR "bundled gtest headers were not copied to ${_bundled_gtest}")
endif()
target_include_directories(PulsarPluginTests BEFORE PRIVATE "${_bundled_gtest}")
target_include_directories(PulsarPluginTests PRIVATE
    "${CMAKE_SOURCE_DIR}/PulsarPlugin"
    "${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_link_libraries(PulsarPluginTests PRIVATE
    gtest_main
    pulsar_static
    nlohmann_json::nlohmann_json
)
target_compile_definitions(PulsarPluginTests PRIVATE PULSAR_STATIC)

if(WIN32)
    target_link_libraries(PulsarPluginTests PRIVATE ws2_32)
endif()

include(GoogleTest)
gtest_discover_tests(PulsarPluginTests PROPERTIES TIMEOUT 60)
