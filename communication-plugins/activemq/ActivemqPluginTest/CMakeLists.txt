include(FetchContent)

add_executable(ActivemqPluginTests
	"ActivemqTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/ActivemqPlugin/TransportActivemq.cpp"
	"${CMAKE_SOURCE_DIR}/ActivemqPlugin/ActivemqClient.cpp"
	"${CMAKE_SOURCE_DIR}/ActivemqPlugin/ActivemqServer.cpp"
)

FetchContent_Declare(
	googletest
	GIT_REPOSITORY https://github.com/google/googletest.git
	GIT_TAG v1.17.0
)

set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
# Static /MT in the parent. ON would leave gtest on the DLL CRT and LNK2038.
set(gtest_force_shared_crt OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

target_include_directories(ActivemqPluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/ActivemqPlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_link_libraries(ActivemqPluginTests PRIVATE gtest_main nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(ActivemqPluginTests PRIVATE ws2_32)
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(ActivemqPluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(ActivemqPluginTests PROPERTIES TIMEOUT 120)
