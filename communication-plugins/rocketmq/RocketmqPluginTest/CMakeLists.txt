include(FetchContent)

add_executable(RocketmqPluginTests
	"RocketmqTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/RocketmqPlugin/TransportRocketmq.cpp"
	"${CMAKE_SOURCE_DIR}/RocketmqPlugin/RocketmqConfig.cpp"
	"${CMAKE_SOURCE_DIR}/RocketmqPlugin/RocketmqClient.cpp"
	"${CMAKE_SOURCE_DIR}/RocketmqPlugin/RocketmqServer.cpp"
)

FetchContent_Declare(
	googletest
	GIT_REPOSITORY https://github.com/google/googletest.git
	GIT_TAG v1.17.0
)

# Static /MT in the parent. ON would leave gtest on the DLL CRT and LNK2038.
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

target_include_directories(RocketmqPluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/RocketmqPlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_compile_definitions(RocketmqPluginTests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
	target_compile_options(RocketmqPluginTests PRIVATE /bigobj)
endif()

target_link_libraries(RocketmqPluginTests PRIVATE gtest_main rocketmq api nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(RocketmqPluginTests PRIVATE ws2_32 crypt32 bcrypt rpcrt4)
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(RocketmqPluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(RocketmqPluginTests DISCOVERY_MODE PRE_TEST)
