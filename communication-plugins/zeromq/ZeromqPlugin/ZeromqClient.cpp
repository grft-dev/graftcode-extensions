#include "ZeromqClient.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include <zmq.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Graftcode::Plugins::Zeromq
{
	namespace
	{
		using Json = nlohmann::json;
		constexpr std::chrono::milliseconds kPollSlice{ 50 };

		std::string MakeCorrelationId()
		{
			static std::atomic<std::uint64_t> sequence{ 0 };
			const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
			std::ostringstream stream;
			stream << std::hex << stamp << "-" << sequence.fetch_add(1, std::memory_order_relaxed)
				<< "-" << std::this_thread::get_id();
			return stream.str();
		}

		std::optional<Json> ParseJsonConfigSource(const std::string& configSource)
		{
			if (configSource.empty()) {
				return std::nullopt;
			}
			try {
				return Json::parse(configSource);
			}
			catch (...) {
			}
			try {
				const std::filesystem::path sourcePath(configSource);
				if (!std::filesystem::exists(sourcePath)) {
					return std::nullopt;
				}
				std::ifstream file(sourcePath);
				if (!file.good()) {
					return std::nullopt;
				}
				std::stringstream buffer;
				buffer << file.rdbuf();
				return Json::parse(buffer.str());
			}
			catch (...) {
				return std::nullopt;
			}
		}

		bool LooksLikeOtherBroker(const Json& node)
		{
			return node.contains("queue")
				|| node.contains("user")
				|| node.contains("password")
				|| node.contains("vhost")
				|| node.contains("tube")
				|| node.contains("requestTopic")
				|| node.contains("replyTopic")
				|| node.contains("subject")
				|| node.contains("service")
				|| node.contains("brokers")
				|| node.contains("requestQueue")
				|| node.contains("procedure")
				|| node.contains("realm")
				|| node.contains("serviceUrl");
		}

		const Json* FindZeromqNode(const Json& node, bool isRoot)
		{
			if (node.is_object()) {
				const auto nameIt = node.find("name");
				if (nameIt != node.end() && nameIt->is_string() && IsPluginName(nameIt->get<std::string>())) {
					return &node;
				}
				for (auto it = node.begin(); it != node.end(); ++it) {
					const Json* found = FindZeromqNode(*it, false);
					if (found != nullptr) {
						return found;
					}
				}
				if (isRoot && !LooksLikeOtherBroker(node)
					&& (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
					return &node;
				}
				return nullptr;
			}
			if (node.is_array()) {
				for (const auto& item : node) {
					const Json* found = FindZeromqNode(item, false);
					if (found != nullptr) {
						return found;
					}
				}
			}
			return nullptr;
		}

		void ApplyZeromqConfig(const Json& node, ZeromqClientConfig& config)
		{
			if (!node.is_object()) {
				return;
			}
			const auto nameIt = node.find("name");
			if (nameIt != node.end() && nameIt->is_string()) {
				config.name = nameIt->get<std::string>();
			}
			const auto hostIt = node.find("host");
			if (hostIt != node.end() && hostIt->is_string() && !hostIt->get<std::string>().empty()) {
				config.host = hostIt->get<std::string>();
			}
			const auto portIt = node.find("port");
			if (portIt != node.end() && portIt->is_number_integer()) {
				const auto parsedPort = portIt->get<int64_t>();
				if (parsedPort > 0 && parsedPort <= std::numeric_limits<std::uint16_t>::max()) {
					config.port = static_cast<std::uint16_t>(parsedPort);
				}
			}
			const auto timeoutIt = node.find("rpcTimeoutMs");
			if (timeoutIt != node.end() && timeoutIt->is_number_integer()) {
				const auto parsedTimeout = timeoutIt->get<int64_t>();
				if (parsedTimeout > 0 && parsedTimeout <= std::numeric_limits<std::uint32_t>::max()) {
					config.rpcTimeoutMs = static_cast<std::uint32_t>(parsedTimeout);
				}
			}
		}

		std::vector<unsigned char> CopyFrame(const zmq::message_t& incoming)
		{
			std::vector<unsigned char> frame(incoming.size());
			if (!frame.empty()) {
				std::memcpy(frame.data(), incoming.data(), frame.size());
			}
			return frame;
		}

		std::vector<std::vector<unsigned char>> RecvFrames(zmq::socket_t& socket)
		{
			std::vector<std::vector<unsigned char>> frames;
			while (true) {
				zmq::message_t incoming;
				const auto received = socket.recv(incoming, zmq::recv_flags::none);
				if (!received.has_value()) {
					throw std::runtime_error("ZeroMQ recv failed");
				}
				const bool more = incoming.more();
				frames.push_back(CopyFrame(incoming));
				if (!more) {
					break;
				}
			}
			return frames;
		}

		void SendFrames(zmq::socket_t& socket, const std::vector<std::vector<unsigned char>>& frames)
		{
			if (frames.empty()) {
				throw std::runtime_error("ZeroMQ send failed: empty message");
			}
			for (std::size_t i = 0; i < frames.size(); ++i) {
				zmq::message_t outgoing(frames[i].size());
				if (!frames[i].empty()) {
					std::memcpy(outgoing.data(), frames[i].data(), frames[i].size());
				}
				const auto flags = (i + 1 < frames.size()) ? zmq::send_flags::sndmore : zmq::send_flags::none;
				if (!socket.send(outgoing, flags)) {
					throw std::runtime_error("ZeroMQ send failed");
				}
			}
		}

		bool PollIn(zmq::socket_t& socket, std::chrono::milliseconds timeout)
		{
			zmq_pollitem_t item{};
			item.socket = socket.handle();
			item.events = ZMQ_POLLIN;
			try {
				zmq::poll(&item, 1, timeout);
			}
			catch (const zmq::error_t& error) {
				if (error.num() == EINTR) {
					return false;
				}
				throw;
			}
			return (item.revents & ZMQ_POLLIN) != 0;
		}

		std::vector<unsigned char> JoinTail(const std::vector<std::vector<unsigned char>>& frames, std::size_t first)
		{
			std::size_t total = 0;
			for (std::size_t i = first; i < frames.size(); ++i) {
				total += frames[i].size();
			}
			std::vector<unsigned char> payload;
			payload.reserve(total);
			for (std::size_t i = first; i < frames.size(); ++i) {
				payload.insert(payload.end(), frames[i].begin(), frames[i].end());
			}
			return payload;
		}
	}

	bool IsPluginName(const std::string& name)
	{
		return name == "ZeromqPlugin" || name == "libZeromqPlugin";
	}

	void ApplyConfigSource(const std::string& configSource, ZeromqClientConfig& config)
	{
		const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
		if (!parsed.has_value()) {
			return;
		}
		const Json* node = FindZeromqNode(*parsed, true);
		if (node == nullptr) {
			return;
		}
		ApplyZeromqConfig(*node, config);
	}

	class ZeromqClient::Session
	{
	public:
		Session(std::string host, std::uint16_t port, Concurrency::PendingReplies& pending)
			: host_(std::move(host)), port_(port), pending_(pending)
		{
		}

		~Session()
		{
			RequestStop();
		}

		Session(const Session&) = delete;
		Session& operator=(const Session&) = delete;

		bool Broken() const
		{
			return broken_.load(std::memory_order_acquire);
		}

		void Start()
		{
			if (io_.joinable()) {
				return;
			}
			io_ = std::thread([this] { IoLoop(); });
		}

		void RequestStop()
		{
			stop_.store(true, std::memory_order_release);
			if (io_.joinable()) {
				io_.join();
			}
		}

		void Enqueue(std::string correlationId, std::vector<unsigned char> payload)
		{
			if (Broken()) {
				throw std::runtime_error(BrokenError());
			}
			std::lock_guard<std::mutex> lock(outboundMutex_);
			if (Broken()) {
				throw std::runtime_error(BrokenError());
			}
			outbound_.push_back(Outbound{ std::move(correlationId), std::move(payload) });
		}

	private:
		struct Outbound
		{
			std::string correlationId;
			std::vector<unsigned char> payload;
		};

		struct SocketState
		{
			zmq::context_t context{ 1 };
			std::unique_ptr<zmq::socket_t> dealer;
		};

		void Fail(const std::string& error)
		{
			{
				std::lock_guard<std::mutex> lock(errorMutex_);
				if (brokenError_.empty()) {
					brokenError_ = error;
				}
			}
			broken_.store(true, std::memory_order_release);
			stop_.store(true, std::memory_order_release);
			pending_.FailAll(error);
		}

		std::string BrokenError() const
		{
			std::lock_guard<std::mutex> lock(errorMutex_);
			return brokenError_.empty() ? std::string("ZeroMQ connection is not available") : brokenError_;
		}

		void EnsureSocket()
		{
			if (sockets_ && sockets_->dealer) {
				return;
			}
			sockets_ = std::make_unique<SocketState>();
			sockets_->dealer = std::make_unique<zmq::socket_t>(sockets_->context, zmq::socket_type::dealer);
			sockets_->dealer->set(zmq::sockopt::linger, 0);
			sockets_->dealer->set(zmq::sockopt::sndtimeo, 1000);
			const std::string endpoint = "tcp://" + host_ + ":" + std::to_string(port_);
			sockets_->dealer->connect(endpoint);
		}

		void DrainOutbound()
		{
			std::deque<Outbound> local;
			{
				std::lock_guard<std::mutex> lock(outboundMutex_);
				local.swap(outbound_);
			}
			for (auto& item : local) {
				std::vector<unsigned char> correlation(item.correlationId.begin(), item.correlationId.end());
				SendFrames(*sockets_->dealer, { std::move(correlation), std::move(item.payload) });
			}
		}

		void HandleReply(const std::vector<std::vector<unsigned char>>& frames)
		{
			// DEALER receives [correlation-id][payload]. Extra frames stay part of the payload.
			if (frames.size() < 2) {
				return;
			}
			const std::string correlationId(frames[0].begin(), frames[0].end());
			if (correlationId.empty()) {
				return;
			}
			pending_.Complete(correlationId, JoinTail(frames, 1));
		}

		void IoLoop()
		{
			try {
				EnsureSocket();
				while (!stop_.load(std::memory_order_acquire) && !broken_.load(std::memory_order_acquire)) {
					DrainOutbound();
					if (PollIn(*sockets_->dealer, kPollSlice)) {
						HandleReply(RecvFrames(*sockets_->dealer));
					}
				}
			}
			catch (const std::exception& ex) {
				Fail(ex.what());
			}
			catch (...) {
				Fail("ZeroMQ connection failed");
			}
		}

		std::string host_;
		std::uint16_t port_;
		Concurrency::PendingReplies& pending_;
		std::unique_ptr<SocketState> sockets_;
		std::mutex outboundMutex_;
		std::deque<Outbound> outbound_;
		mutable std::mutex errorMutex_;
		std::string brokenError_;
		std::thread io_;
		std::atomic_bool stop_{ false };
		std::atomic_bool broken_{ false };
	};

	ZeromqClient::ZeromqClient(ZeromqClientConfig config)
		: config_(std::move(config))
	{
	}

	ZeromqClient::~ZeromqClient()
	{
		std::shared_ptr<Session> session;
		{
			std::lock_guard<std::mutex> lock(sessionMutex_);
			session = std::move(session_);
		}
		if (session) {
			session->RequestStop();
		}
		pending_.Close("ZeroMQ client is shutting down");
	}

	std::shared_ptr<ZeromqClient::Session> ZeromqClient::EnsureSession()
	{
		std::lock_guard<std::mutex> lock(sessionMutex_);
		if (session_ && !session_->Broken()) {
			return session_;
		}
		if (session_) {
			session_->RequestStop();
			session_.reset();
		}
		if (!config_.name.empty() && !IsPluginName(config_.name)) {
			throw std::runtime_error("ZeroMQ client: name must be ZeromqPlugin or libZeromqPlugin");
		}
		if (config_.host.empty() || config_.port == 0) {
			throw std::runtime_error("ZeroMQ host and port are required");
		}
		auto session = std::make_shared<Session>(config_.host, config_.port, pending_);
		session->Start();
		session_ = session;
		return session_;
	}

	std::vector<unsigned char> ZeromqClient::Call(const unsigned char* payload, std::size_t payloadSize)
	{
		if (payloadSize > 0 && payload == nullptr) {
			throw std::invalid_argument("ZeroMQ client: null payload with non-zero length");
		}
		const std::shared_ptr<Session> session = EnsureSession();
		const std::string correlationId = MakeCorrelationId();
		auto ticket = pending_.Register(correlationId);
		std::vector<unsigned char> body;
		if (payloadSize > 0) {
			body.assign(payload, payload + payloadSize);
		}
		session->Enqueue(correlationId, std::move(body));

		const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
		std::vector<unsigned char> response;
		if (!ticket.Wait(std::chrono::milliseconds(timeoutMs), response)) {
			throw std::runtime_error("ZeroMQ RPC timed out after " + std::to_string(timeoutMs)
				+ " ms waiting for correlation id " + correlationId);
		}
		return response;
	}
}
