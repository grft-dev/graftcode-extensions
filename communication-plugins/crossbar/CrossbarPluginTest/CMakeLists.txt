# Crossbar plugin tests

include(FetchContent)

add_executable(CrossbarPluginTests
	"CrossbarTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/CrossbarPlugin/TransportCrossbar.cpp"
	"${CMAKE_SOURCE_DIR}/CrossbarPlugin/CrossbarClient.cpp"
	"${CMAKE_SOURCE_DIR}/CrossbarPlugin/CrossbarServer.cpp"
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

target_include_directories(CrossbarPluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/CrossbarPlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_link_libraries(CrossbarPluginTests PRIVATE gtest_main nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(CrossbarPluginTests PRIVATE ws2_32)
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(CrossbarPluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(CrossbarPluginTests)
