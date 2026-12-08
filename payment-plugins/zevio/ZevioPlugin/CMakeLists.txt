# payment.zevio - Graftcode Gateway payment provider plugin (GraftcodePluginsInterfaces/PaymentProviderAbi.h).
# The Gateway maps plugin id "payment.zevio" to the library name payment_zevio, so the output name is fixed.
set(target_name payment_zevio)

add_library(${target_name} SHARED
        "ZevioProvider.cpp"
        "ZevioMoney.cpp"
        "ZevioProductPayment.cpp"
        "ZevioCustomer.cpp"
        "HttpClient.cpp"
)

target_include_directories(${target_name} PRIVATE
    "${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
)

include(FetchContent)

FetchContent_Declare(
	json
	GIT_REPOSITORY https://github.com/nlohmann/json.git
	GIT_TAG v3.12.0
	GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(json)

find_package(CURL REQUIRED)
find_package(Threads REQUIRED)

target_link_libraries(${target_name} PRIVATE nlohmann_json::nlohmann_json CURL::libcurl Threads::Threads)
# Unit tests of the payer e-mail rules: cmake -DZEVIO_BUILD_TESTS=ON, then run payment_zevio_tests.
option(ZEVIO_BUILD_TESTS "Build payment_zevio_tests" OFF)
if(ZEVIO_BUILD_TESTS)
	add_executable(payment_zevio_tests
		"../Tests/ZevioCustomerTests.cpp"
		"ZevioCustomer.cpp"
		"ZevioProductPayment.cpp"
		"ZevioMoney.cpp"
	)
	target_include_directories(payment_zevio_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
	target_link_libraries(payment_zevio_tests PRIVATE nlohmann_json::nlohmann_json)
	enable_testing()
	add_test(NAME payment_zevio_tests COMMAND payment_zevio_tests)
endif()

if(WIN32)
	target_link_libraries(${target_name} PRIVATE winhttp urlmon ole32)
endif()

get_target_property(_curl_type CURL::libcurl TYPE)
if(_curl_type STREQUAL "STATIC_LIBRARY")
	target_compile_definitions(${target_name} PRIVATE CURL_STATICLIB)
endif()
