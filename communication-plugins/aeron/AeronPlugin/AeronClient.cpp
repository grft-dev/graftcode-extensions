#include "AeronClient.h"

#include "AeronFrame.h"
#include "AeronMediaDriver.h"

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

#include <chrono>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace Graftcode::Plugins::Aeron
{
	namespace
	{
		std::atomic<std::uint64_t> correlationCounter{ 0 };

		std::string BuildCorrelationId()
		{
			const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
			const auto sequence = correlationCounter.fetch_add(1, std::memory_order_relaxed);
			std::ostringstream oss;
			oss << std::this_thread::get_id() << "-" << now << "-" << sequence;
			return oss.str();
		}

	}

	struct AeronClientPoll
	{
		explicit AeronClientPoll(AeronRpcClient* owner) : owner_(owner) {}

		static void OnAssembled(void* clientd, const std::uint8_t* buffer, std::size_t length, aeron_header_t*)
		{
			static_cast<AeronClientPoll*>(clientd)->owner_->OnFragment(buffer, length);
		}

		AeronRpcClient* owner_;
	};

	class AeronRpcClient::Session
	{
	public:
		~Session()
		{
			if (assembler != nullptr) {
				aeron_fragment_assembler_delete(assembler);
				assembler = nullptr;
			}
		}

		AeronMediaDriver driver;
		aeron_subscription_t* subscription{ nullptr };
		aeron_publication_t* publication{ nullptr };
		aeron_fragment_assembler_t* assembler{ nullptr };
		std::unique_ptr<AeronClientPoll> bridge;
	};

	AeronRpcClient::AeronRpcClient(AeronConfig config)
		: config_(std::move(config))
	{
	}

	AeronRpcClient::~AeronRpcClient()
	{
		stopping_.store(true, std::memory_order_release);
		if (pollThread_.joinable()) {
			pollThread_.join();
		}
		pending_.Close("Aeron client is shutting down");
		session_.reset();
	}

	void AeronRpcClient::OnFragment(const std::uint8_t* data, std::size_t length)
	{
		AeronFrame frame;
		if (!TryDecodeFrame(data, length, frame) || frame.correlationId.empty()) {
			return;
		}
		pending_.Complete(frame.correlationId, std::move(frame.payload));
	}

	void AeronRpcClient::PollLoop()
	{
		while (!stopping_.load(std::memory_order_acquire)) {
			if (session_ == nullptr || session_->subscription == nullptr || session_->assembler == nullptr) {
				break;
			}
			const int fragments = aeron_subscription_poll(
				session_->subscription,
				aeron_fragment_assembler_handler,
				session_->assembler,
				8);
			if (fragments < 0) {
				pending_.FailAll(AeronError("aeron_subscription_poll"));
				return;
			}
			if (fragments == 0) {
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
		}
	}

	void AeronRpcClient::EnsureStarted()
	{
		std::lock_guard<std::mutex> lock(startMutex_);
		if (started_) {
			return;
		}
		if (config_.replyEndpoint.empty()) {
			throw std::runtime_error("Aeron client: replyEndpoint is not configured");
		}

		auto session = std::make_unique<Session>();
		session->bridge = std::make_unique<AeronClientPoll>(this);
		session->driver.Start();
		session->subscription = AddSubscription(
			session->driver.Client(),
			ChannelForEndpoint(config_.replyEndpoint),
			config_.replyStream);
		session->publication = AddPublication(
			session->driver.Client(),
			ChannelForEndpoint(config_.endpoint),
			config_.requestStream);
		if (aeron_fragment_assembler_create(&session->assembler, &AeronClientPoll::OnAssembled, session->bridge.get()) < 0) {
			throw std::runtime_error(AeronError("aeron_fragment_assembler_create"));
		}
		session_ = std::move(session);
		started_ = true;
		pollThread_ = std::thread(&AeronRpcClient::PollLoop, this);
	}

	std::vector<byte> AeronRpcClient::Call(const byte* payload, std::size_t payloadSize)
	{
		if (payloadSize > 0 && payload == nullptr) {
			throw std::invalid_argument("Aeron client: null payload with non-zero length");
		}
		EnsureStarted();

		const std::string correlationId = BuildCorrelationId();
		auto ticket = pending_.Register(correlationId);
		const std::vector<std::uint8_t> frame = EncodeFrame(
			config_.replyEndpoint,
			correlationId,
			payload,
			payloadSize);
		const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
		const auto timeout = std::chrono::milliseconds(timeoutMs);
		const auto started = std::chrono::steady_clock::now();
		if (!OfferMessage(session_->publication, frame.data(), frame.size(), timeout, &stopping_)) {
			throw std::runtime_error("Aeron RPC failed to publish correlation id " + correlationId);
		}
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
		const auto remaining = timeout > elapsed ? timeout - elapsed : std::chrono::milliseconds(0);
		std::vector<byte> response;
		if (!ticket.Wait(remaining, response)) {
			throw std::runtime_error(
				"Aeron RPC timed out after " + std::to_string(timeoutMs) + " ms waiting for correlation id " + correlationId);
		}
		return response;
	}
}
