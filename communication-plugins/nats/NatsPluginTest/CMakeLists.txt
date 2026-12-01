# NATS plugin tests

include(FetchContent)

add_executable(NatsPluginTests
	"NatsTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/NatsPlugin/TransportNats.cpp"
	"${CMAKE_SOURCE_DIR}/NatsPlugin/NatsClient.cpp"
	"${CMAKE_SOURCE_DIR}/NatsPlugin/NatsServer.cpp"
)

FetchContent_Declare(
	googletest
	GIT_REPOSITORY https://github.com/google/googletest.git
	GIT_TAG v1.17.0
)

# For Windows: Prevent overriding the parent project's compiler/linker settings
# Static /MT in the parent. ON would leave gtest on the DLL CRT and LNK2038.
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

target_include_directories(NatsPluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/NatsPlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_link_libraries(NatsPluginTests PRIVATE gtest_main nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(NatsPluginTests PRIVATE ws2_32)
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(NatsPluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(NatsPluginTests)
