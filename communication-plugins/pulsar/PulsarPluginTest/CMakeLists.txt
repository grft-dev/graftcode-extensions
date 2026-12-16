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
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

target_include_directories(PulsarPluginTests BEFORE PRIVATE
    "${googletest_SOURCE_DIR}/googletest/include"
)
# gtest publishes its headers as SYSTEM. Homebrew's -I/usr/local/include
# (OpenSSL, protobuf, Boost) is searched first, and the macOS 26 image has a
# newer gtest there. That header calls PrintStringTo(string_view), which
# v1.17.0 does not define. The bundled include has to win.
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
