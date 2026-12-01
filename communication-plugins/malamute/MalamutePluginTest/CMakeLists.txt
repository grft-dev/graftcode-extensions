include(FetchContent)

add_executable(MalamutePluginTests
	"MalamuteTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/MalamutePlugin/TransportMalamute.cpp"
	"${CMAKE_SOURCE_DIR}/MalamutePlugin/MalamuteClient.cpp"
	"${CMAKE_SOURCE_DIR}/MalamutePlugin/MalamuteServer.cpp"
	"${CMAKE_SOURCE_DIR}/MalamutePlugin/MalamuteProtocol.cpp"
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

target_include_directories(MalamutePluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/MalamutePlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
	"${MALAMUTE_CPPZMQ_INCLUDE}"
)
target_compile_definitions(MalamutePluginTests PRIVATE ZMQ_STATIC)
target_link_libraries(MalamutePluginTests PRIVATE gtest_main libzmq-static nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(MalamutePluginTests PRIVATE ws2_32 iphlpapi rpcrt4)
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(MalamutePluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(MalamutePluginTests)
