# Beanstalk plugin tests

include(FetchContent)

add_executable(BeanstalkPluginTests
	"BeanstalkTransportTests.cpp"
	"${CMAKE_SOURCE_DIR}/BeanstalkPlugin/TransportBeanstalk.cpp"
	"${CMAKE_SOURCE_DIR}/BeanstalkPlugin/BeanstalkClient.cpp"
	"${CMAKE_SOURCE_DIR}/BeanstalkPlugin/BeanstalkServer.cpp"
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

target_include_directories(BeanstalkPluginTests PUBLIC
	"${CMAKE_SOURCE_DIR}/BeanstalkPlugin"
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)
target_link_libraries(BeanstalkPluginTests PRIVATE gtest_main nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(BeanstalkPluginTests PRIVATE ws2_32)
endif()

if(CMAKE_DL_LIBS)
	target_link_libraries(BeanstalkPluginTests PRIVATE ${CMAKE_DL_LIBS})
endif()

include(GoogleTest)
gtest_discover_tests(BeanstalkPluginTests)
