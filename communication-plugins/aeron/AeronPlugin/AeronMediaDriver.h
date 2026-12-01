#pragma once

#include "AeronProbe.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "aeronc.h"
#include "aeronmd.h"

namespace Graftcode::Plugins::Aeron
{
	// Embedded media driver plus the C client attached to that driver's aeron.dir.
	// aeron_driver_start runs only from Start(). Stop() calls aeron_driver_close.
	class AeronMediaDriver
	{
	public:
		AeronMediaDriver();
		~AeronMediaDriver();

		AeronMediaDriver(const AeronMediaDriver&) = delete;
		AeronMediaDriver& operator=(const AeronMediaDriver&) = delete;

		void Start();
		void Stop();
		bool Running() const { return running_; }
		const std::string& Directory() const { return directory_; }
		aeron_t* Client() const { return client_; }

	private:
		std::string directory_;
		aeron_driver_context_t* driverContext_{ nullptr };
		aeron_driver_t* driver_{ nullptr };
		aeron_context_t* clientContext_{ nullptr };
		aeron_t* client_{ nullptr };
		bool driverStarted_{ false };
		bool running_{ false };
	};

	aeron_subscription_t* AddSubscription(aeron_t* client, const std::string& channel, std::int32_t streamId);
	aeron_publication_t* AddPublication(aeron_t* client, const std::string& channel, std::int32_t streamId);

	bool OfferMessage(
		aeron_publication_t* publication,
		const std::uint8_t* data,
		std::size_t length,
		std::chrono::milliseconds timeout,
		const std::atomic_bool* stopFlag);

	std::string AeronError(const char* prefix);
}
