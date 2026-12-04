#include "AeronMediaDriver.h"

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace Graftcode::Plugins::Aeron
{
	namespace
	{
		std::atomic<int> g_mediaDriverStartCalls{ 0 };
		std::atomic<int> g_mediaDriverCloseCalls{ 0 };

		std::string MakeAeronDirectory()
		{
			static std::atomic<std::uint64_t> sequence{ 0 };
			const auto id = sequence.fetch_add(1, std::memory_order_relaxed);
#ifdef _WIN32
			const auto pid = _getpid();
#else
			const auto pid = static_cast<int>(::getpid());
#endif
			const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
			const auto path = std::filesystem::temp_directory_path() /
				("graftcode-aeron-" + std::to_string(pid) + "-" + std::to_string(id) + "-" + std::to_string(stamp));
			return path.string();
		}

		void CheckAeron(int result, const char* prefix)
		{
			if (result < 0) {
				throw std::runtime_error(AeronError(prefix));
			}
		}
	}

	std::atomic<int>& MediaDriverStartCalls()
	{
		return g_mediaDriverStartCalls;
	}

	std::atomic<int>& MediaDriverCloseCalls()
	{
		return g_mediaDriverCloseCalls;
	}

	std::string AeronError(const char* prefix)
	{
		const char* message = aeron_errmsg();
		return std::string(prefix) + ": " + (message != nullptr && message[0] != '\0' ? message : "unknown Aeron error");
	}

	AeronMediaDriver::AeronMediaDriver()
		: directory_(MakeAeronDirectory())
	{
	}

	AeronMediaDriver::~AeronMediaDriver()
	{
		try {
			Stop();
		}
		catch (...) {
		}
	}

	void AeronMediaDriver::Start()
	{
		if (running_) {
			return;
		}

		directory_ = MakeAeronDirectory();
		try {
			CheckAeron(aeron_driver_context_init(&driverContext_), "aeron_driver_context_init");
			CheckAeron(aeron_driver_context_set_dir(driverContext_, directory_.c_str()), "aeron_driver_context_set_dir");
			CheckAeron(aeron_driver_context_set_dir_warn_if_exists(driverContext_, false), "aeron_driver_context_set_dir_warn_if_exists");
			CheckAeron(aeron_driver_context_set_dir_delete_on_start(driverContext_, true), "aeron_driver_context_set_dir_delete_on_start");
			CheckAeron(aeron_driver_context_set_dir_delete_on_shutdown(driverContext_, true), "aeron_driver_context_set_dir_delete_on_shutdown");
			CheckAeron(aeron_driver_context_set_threading_mode(driverContext_, AERON_THREADING_MODE_SHARED), "aeron_driver_context_set_threading_mode");
			CheckAeron(aeron_driver_context_set_shared_idle_strategy(driverContext_, "sleeping"), "aeron_driver_context_set_shared_idle_strategy");
			CheckAeron(aeron_driver_context_set_term_buffer_sparse_file(driverContext_, true), "aeron_driver_context_set_term_buffer_sparse_file");
			CheckAeron(aeron_driver_context_set_term_buffer_length(driverContext_, 4u * 1024u * 1024u), "aeron_driver_context_set_term_buffer_length");
			CheckAeron(aeron_driver_context_set_ipc_term_buffer_length(driverContext_, 4u * 1024u * 1024u), "aeron_driver_context_set_ipc_term_buffer_length");
			CheckAeron(aeron_driver_init(&driver_, driverContext_), "aeron_driver_init");
			driverContext_ = nullptr;

			MediaDriverStartCalls().fetch_add(1, std::memory_order_relaxed);
			if (aeron_driver_start(driver_, false) < 0) {
				const std::string error = AeronError("aeron_driver_start");
				aeron_driver_close(driver_);
				MediaDriverCloseCalls().fetch_add(1, std::memory_order_relaxed);
				driver_ = nullptr;
				throw std::runtime_error(error);
			}
			driverStarted_ = true;

			CheckAeron(aeron_context_init(&clientContext_), "aeron_context_init");
			CheckAeron(aeron_context_set_dir(clientContext_, directory_.c_str()), "aeron_context_set_dir");
			CheckAeron(aeron_context_set_idle_sleep_duration_ns(clientContext_, 16ull * 1000ull * 1000ull), "aeron_context_set_idle_sleep_duration_ns");
			CheckAeron(aeron_init(&client_, clientContext_), "aeron_init");
			clientContext_ = nullptr;
			CheckAeron(aeron_start(client_), "aeron_start");
			running_ = true;
		}
		catch (...) {
			Stop();
			throw;
		}
	}

	void AeronMediaDriver::Stop()
	{
		if (client_ != nullptr) {
			aeron_close(client_);
			client_ = nullptr;
		}
		if (clientContext_ != nullptr) {
			aeron_context_close(clientContext_);
			clientContext_ = nullptr;
		}
		if (driver_ != nullptr) {
			aeron_driver_close(driver_);
			if (driverStarted_) {
				MediaDriverCloseCalls().fetch_add(1, std::memory_order_relaxed);
			}
			driver_ = nullptr;
			driverStarted_ = false;
		}
		if (driverContext_ != nullptr) {
			aeron_driver_context_close(driverContext_);
			driverContext_ = nullptr;
		}
		running_ = false;
		std::error_code removeError;
		std::filesystem::remove_all(directory_, removeError);
	}

	aeron_subscription_t* AddSubscription(aeron_t* client, const std::string& channel, std::int32_t streamId)
	{
		aeron_async_add_subscription_t* async = nullptr;
		CheckAeron(
			aeron_async_add_subscription(&async, client, channel.c_str(), streamId, nullptr, nullptr, nullptr, nullptr),
			"aeron_async_add_subscription");
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		aeron_subscription_t* subscription = nullptr;
		for (;;) {
			const int result = aeron_async_add_subscription_poll(&subscription, async);
			if (result == 1) {
				return subscription;
			}
			if (result < 0) {
				throw std::runtime_error(AeronError("aeron_async_add_subscription_poll"));
			}
			if (std::chrono::steady_clock::now() >= deadline) {
				throw std::runtime_error("Aeron: timed out adding subscription " + channel);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}

	aeron_publication_t* AddPublication(aeron_t* client, const std::string& channel, std::int32_t streamId)
	{
		aeron_async_add_publication_t* async = nullptr;
		CheckAeron(
			aeron_async_add_publication(&async, client, channel.c_str(), streamId),
			"aeron_async_add_publication");
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		aeron_publication_t* publication = nullptr;
		for (;;) {
			const int result = aeron_async_add_publication_poll(&publication, async);
			if (result == 1) {
				return publication;
			}
			if (result < 0) {
				throw std::runtime_error(AeronError("aeron_async_add_publication_poll"));
			}
			if (std::chrono::steady_clock::now() >= deadline) {
				throw std::runtime_error("Aeron: timed out adding publication " + channel);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}

	bool OfferMessage(
		aeron_publication_t* publication,
		const std::uint8_t* data,
		std::size_t length,
		std::chrono::milliseconds timeout,
		const std::atomic_bool* stopFlag)
	{
		if (publication == nullptr) {
			throw std::runtime_error("Aeron: publication is not open");
		}
		if (length > 0 && data == nullptr) {
			throw std::invalid_argument("Aeron: null offer buffer");
		}
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		while (std::chrono::steady_clock::now() < deadline) {
			if (stopFlag != nullptr && stopFlag->load(std::memory_order_acquire)) {
				return false;
			}
			const std::int64_t result = aeron_publication_offer(publication, data, length, nullptr, nullptr);
			if (result > 0) {
				return true;
			}
			if (result == AERON_PUBLICATION_BACK_PRESSURED ||
				result == AERON_PUBLICATION_ADMIN_ACTION ||
				result == AERON_PUBLICATION_NOT_CONNECTED) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
				continue;
			}
			throw std::runtime_error(
				"Aeron: publication offer failed (" + std::to_string(result) + ") " + AeronError("aeron_publication_offer"));
		}
		return false;
	}
}
