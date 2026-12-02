#include "AeronServer.h"

#include "AeronFrame.h"
#include "AeronMediaDriver.h"

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#include <chrono>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

typedef unsigned char byte;

using namespace GraftcodeGateway;
using namespace Graftcode::Plugins::Aeron;

namespace
{
	std::mutex g_logMutex;

	void logInfo(const std::string& message)
	{
		std::lock_guard<std::mutex> lock(g_logMutex);
		std::cout << "[INFO] " << message << std::endl;
	}

	void logWarn(const std::string& message)
	{
		std::lock_guard<std::mutex> lock(g_logMutex);
		std::cout << "[WARN] " << message << std::endl;
	}
}

namespace Graftcode::Plugins::Aeron
{
	struct AeronServerPoll
	{
		static void OnAssembled(void* clientd, const std::uint8_t* buffer, std::size_t length, aeron_header_t*)
		{
			static_cast<AeronServer*>(clientd)->OnFragment(buffer, length);
		}
	};

	class AeronServer::Session
	{
	public:
		AeronMediaDriver driver;
		aeron_subscription_t* subscription{ nullptr };
		aeron_fragment_assembler_t* assembler{ nullptr };
		std::mutex publicationsMutex;
		std::map<std::string, aeron_publication_t*> replyPublications;

		~Session()
		{
			if (assembler != nullptr) {
				aeron_fragment_assembler_delete(assembler);
				assembler = nullptr;
			}
		}

		aeron_publication_t* ReplyPublication(const std::string& endpoint, std::int32_t streamId)
		{
			std::lock_guard<std::mutex> lock(publicationsMutex);
			const auto it = replyPublications.find(endpoint);
			if (it != replyPublications.end()) {
				return it->second;
			}
			aeron_publication_t* publication = AddPublication(driver.Client(), ChannelForEndpoint(endpoint), streamId);
			replyPublications.emplace(endpoint, publication);
			return publication;
		}
	};

	AeronServer::AeronServer() = default;

	AeronServer::~AeronServer()
	{
		stop();
		session_.reset();
	}

	void AeronServer::configure(const char* jsonConfig, ProcessMessageFn processMessage)
	{
		if (processMessage == nullptr) {
			throw std::runtime_error("Aeron server: processMessage callback is required");
		}
		AeronConfig config;
		ApplyServerConfig(jsonConfig != nullptr ? jsonConfig : "", config);
		std::lock_guard<std::mutex> lock(configMutex_);
		config_ = std::move(config);
		process_ = processMessage;
	}

	void AeronServer::OnFragment(const std::uint8_t* data, std::size_t length)
	{
		AeronFrame frame;
		if (!TryDecodeFrame(data, length, frame)) {
			logWarn("Aeron server: dropped a frame that is too short");
			return;
		}
		if (frame.correlationId.empty()) {
			logWarn("Aeron server: dropped a frame with an empty correlation id");
			return;
		}
		if (frame.replyEndpoint.empty()) {
			logWarn("Aeron server: dropped correlation id " + frame.correlationId + " with an empty reply endpoint");
			return;
		}

		const auto process = process_;
		if (process == nullptr) {
			throw std::runtime_error("Aeron server: processMessage callback is not configured");
		}

		std::vector<byte> response;
		auto writeResponse = [](void* context, const byte* responseData, std::size_t responseSize) {
			auto* out = static_cast<std::vector<byte>*>(context);
			if (out == nullptr) {
				return;
			}
			if (responseData == nullptr || responseSize == 0) {
				out->clear();
				return;
			}
			out->assign(responseData, responseData + responseSize);
		};
		if (!process(frame.payload.data(), frame.payload.size(), writeResponse, &response)) {
			logWarn("Aeron server: processMessage rejected correlation id " + frame.correlationId);
			return;
		}

		const std::vector<std::uint8_t> reply = EncodeFrame(
			"",
			frame.correlationId,
			response.empty() ? nullptr : response.data(),
			response.size());
		aeron_publication_t* publication = session_->ReplyPublication(frame.replyEndpoint, config_.replyStream);
		const auto timeout = std::chrono::milliseconds(config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs);
		if (!OfferMessage(publication, reply.data(), reply.size(), timeout, &stopRequested_)) {
			logWarn("Aeron server: failed to publish reply for correlation id " + frame.correlationId);
		}
	}

	void AeronServer::start()
	{
		if (process_ == nullptr) {
			throw std::runtime_error("Aeron server: configure() was not called");
		}
		if (running_.exchange(true, std::memory_order_acq_rel)) {
			throw std::runtime_error("Aeron server: already started");
		}
		stopRequested_.store(false, std::memory_order_release);

		try {
			auto session = std::make_unique<Session>();
			session->driver.Start();
			session->subscription = AddSubscription(
				session->driver.Client(),
				ChannelForEndpoint(config_.endpoint),
				config_.requestStream);
			if (aeron_fragment_assembler_create(&session->assembler, &AeronServerPoll::OnAssembled, this) < 0) {
				throw std::runtime_error(AeronError("aeron_fragment_assembler_create"));
			}
			logInfo(
				"Aeron server '" + config_.name + "' media driver directory " + session->driver.Directory() +
				" listening on " + config_.endpoint + " stream " + std::to_string(config_.requestStream));
			session_ = std::move(session);

			while (!stopRequested_.load(std::memory_order_acquire)) {
				const int fragments = aeron_subscription_poll(
					session_->subscription,
					aeron_fragment_assembler_handler,
					session_->assembler,
					8);
				if (fragments < 0) {
					throw std::runtime_error(AeronError("aeron_subscription_poll"));
				}
				if (fragments == 0) {
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
			}
		}
		catch (const std::exception& ex) {
			logWarn(std::string("Aeron server error: ") + ex.what());
			session_.reset();
			running_.store(false, std::memory_order_release);
			throw;
		}
		catch (...) {
			logWarn("Aeron server stopped with unknown error");
			session_.reset();
			running_.store(false, std::memory_order_release);
			throw;
		}

		session_.reset();
		running_.store(false, std::memory_order_release);
		logInfo("Aeron server stopped");
	}

	void AeronServer::stop()
	{
		stopRequested_.store(true, std::memory_order_release);
	}
}

#if defined(_WIN32)
#define AERON_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define AERON_PLUGIN_EXPORT extern "C"
#endif

AERON_PLUGIN_EXPORT GraftcodeGateway::IServer* CreateServer()
{
	return new Graftcode::Plugins::Aeron::AeronServer();
}

AERON_PLUGIN_EXPORT void DestroyServer(GraftcodeGateway::IServer* server)
{
	delete server;
}
