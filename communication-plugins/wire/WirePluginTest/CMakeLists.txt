include(FetchContent)

FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
    GIT_SHALLOW TRUE
)
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

enable_testing()

add_executable(WirePluginTests
    WireTransportTests.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../WirePlugin/TransportWire.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../WirePlugin/WireClient.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../WirePlugin/WireServer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../WirePlugin/WireNet.cpp"
)

target_include_directories(WirePluginTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../GraftcodePluginsInterfaces"
    "${CMAKE_CURRENT_SOURCE_DIR}/../WirePlugin"
)

target_link_libraries(WirePluginTests PRIVATE GTest::gtest_main nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(WirePluginTests PRIVATE ws2_32)
endif()

include(GoogleTest)
gtest_discover_tests(WirePluginTests DISCOVERY_MODE PRE_TEST)
