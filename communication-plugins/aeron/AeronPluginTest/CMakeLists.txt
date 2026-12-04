# Aeron plugin tests

include(FetchContent)

add_executable(AeronPluginTests
	"AeronTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/AeronPlugin/TransportAeron.cpp"
	"${CMAKE_SOURCE_DIR}/AeronPlugin/AeronClient.cpp"
	"${CMAKE_SOURCE_DIR}/AeronPlugin/AeronServer.cpp"
	"${CMAKE_SOURCE_DIR}/AeronPlugin/AeronConfig.cpp"
	"${CMAKE_SOURCE_DIR}/AeronPlugin/AeronMediaDriver.cpp"
)

FetchContent_Declare(
	googletest
	GIT_REPOSITORY https://github.com/google/googletest.git
	GIT_TAG v1.17.0
)

# For Windows: Prevent overriding the parent project's compiler/linker settings
# Static /MT in the parent. ON would leave gtest on the DLL CRT and LNK2038.
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

target_include_directories(AeronPluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/AeronPlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_link_libraries(AeronPluginTests PRIVATE gtest_main aeron_driver_static nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(AeronPluginTests PRIVATE ws2_32 wsock32 iphlpapi)
endif()
if(CMAKE_THREAD_LIBS_INIT)
	target_link_libraries(AeronPluginTests PRIVATE ${CMAKE_THREAD_LIBS_INIT})
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(AeronPluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(AeronPluginTests)
