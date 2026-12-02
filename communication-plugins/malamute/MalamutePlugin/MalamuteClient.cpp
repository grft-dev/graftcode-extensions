#include "MalamuteClient.h"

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
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace Graftcode::Plugins::Malamute
{
	namespace
	{
		using Json = nlohmann::json;
		constexpr std::chrono::milliseconds kPollSlice{ 100 };
		constexpr std::chrono::seconds kPingInterval{ 5 };
		constexpr std::uint16_t kInitialCredit = 1000;
		constexpr const char* kMatchAll = ".*";
		constexpr const char* kSubject = "graft";

		std::string MakeAddress(char prefix)
		{
			std::random_device device;
			std::uniform_int_distribution<int> nibble(0, 15);
			static constexpr char kHex[] = "0123456789abcdef";
			std::string address(1, prefix);
			address.reserve(17);
			for (int i = 0; i < 16; ++i) {
				address.push_back(kHex[nibble(device)]);
			}
			return address;
		}

		std::string MakeTracker()
		{
			static std::atomic<std::uint64_t> sequence{ 0 };
			const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
			std::ostringstream stream;
			stream << std::hex << stamp << "-" << sequence.fetch_add(1, std::memory_order_relaxed);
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

		bool LooksLikeMalamute(const Json& node)
		{
			if (!node.is_object()) {
				return false;
			}
			if (node.contains("service")) {
				return true;
			}
			const auto nameIt = node.find("name");
			if (nameIt != node.end() && nameIt->is_string() && IsPluginName(nameIt->get<std::string>())) {
				return true;
			}
			if (node.contains("queue")
				&& !node.contains("tube")
				&& !node.contains("user")
				&& !node.contains("password")
				&& !node.contains("vhost")
				&& (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
				return true;
			}
			return false;
		}

		const Json* FindMalamuteNode(const Json& node, bool isRoot)
		{
			if (node.is_object()) {
				if (LooksLikeMalamute(node)) {
					return &node;
				}
				if (isRoot && !node.contains("configurations")
					&& (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
					return &node;
				}
				for (auto it = node.begin(); it != node.end(); ++it) {
					const Json* found = FindMalamuteNode(*it, false);
					if (found != nullptr) {
						return found;
					}
				}
				return nullptr;
			}
			if (node.is_array()) {
				for (const auto& item : node) {
					const Json* found = FindMalamuteNode(item, false);
					if (found != nullptr) {
						return found;
					}
				}
			}
			return nullptr;
		}

		void ApplyMalamuteConfig(const Json& node, MalamuteClientConfig& config)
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
			const auto serviceIt = node.find("service");
			if (serviceIt != node.end() && serviceIt->is_string() && !serviceIt->get<std::string>().empty()) {
				config.service = serviceIt->get<std::string>();
			}
			else {
				const auto queueIt = node.find("queue");
				if (queueIt != node.end() && queueIt->is_string() && !queueIt->get<std::string>().empty()) {
					config.service = queueIt->get<std::string>();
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
	}

	bool IsPluginName(const std::string& name)
	{
		return name == "MalamutePlugin" || name == "libMalamutePlugin";
	}

	void ApplyConfigSource(const std::string& configSource, MalamuteClientConfig& config)
	{
		const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
		if (!parsed.has_value()) {
			return;
		}
		const Json* node = FindMalamuteNode(*parsed, true);
		if (node == nullptr) {
			return;
		}
		ApplyMalamuteConfig(*node, config);
	}

	struct MalamuteSession::SocketState
	{
		zmq::context_t context{ 1 };
		std::unique_ptr<zmq::socket_t> dealer;
	};

	MalamuteSession::MalamuteSession(std::string host, std::uint16_t port, std::string clientAddress, std::uint32_t rpcTimeoutMs)
		: host_(std::move(host)),
		port_(port),
		clientAddress_(std::move(clientAddress)),
		rpcTimeoutMs_(rpcTimeoutMs == 0 ? 30000u : rpcTimeoutMs)
	{
	}

	MalamuteSession::~MalamuteSession()
	{
		RequestStop();
		sockets_.reset();
	}

	void MalamuteSession::EnsureSocket()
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

	void MalamuteSession::SendFrames(const std::vector<std::vector<unsigned char>>& frames)
	{
		if (!sockets_ || !sockets_->dealer) {
			throw std::runtime_error("Malamute socket is not open");
		}
		for (std::size_t i = 0; i < frames.size(); ++i) {
			zmq::message_t outgoing(frames[i].size());
			if (!frames[i].empty()) {
				std::memcpy(outgoing.data(), frames[i].data(), frames[i].size());
			}
			const auto flags = (i + 1 < frames.size()) ? zmq::send_flags::sndmore : zmq::send_flags::none;
			if (!sockets_->dealer->send(outgoing, flags)) {
				throw std::runtime_error("Malamute send failed");
			}
		}
	}

	void MalamuteSession::Enqueue(MalamuteMessage message)
	{
		Outbound outbound;
		outbound.frames = Encode(message);
		std::lock_guard<std::mutex> lock(outboundMutex_);
		outbound_.push_back(std::move(outbound));
	}

	void MalamuteSession::DrainOutbound()
	{
		std::deque<Outbound> local;
		{
			std::lock_guard<std::mutex> lock(outboundMutex_);
			local.swap(outbound_);
		}
		for (const auto& item : local) {
			SendFrames(item.frames);
		}
	}

	bool MalamuteSession::Poll(std::chrono::milliseconds timeout)
	{
		if (!sockets_ || !sockets_->dealer) {
			return false;
		}
		zmq_pollitem_t item{};
		item.socket = sockets_->dealer->handle();
		item.events = ZMQ_POLLIN;
		const int ready = zmq::poll(&item, 1, timeout);
		if (ready < 0) {
			throw std::runtime_error("Malamute poll failed");
		}
		return (item.revents & ZMQ_POLLIN) != 0;
	}

	MalamuteMessage MalamuteSession::RecvMessage()
	{
		std::vector<std::vector<unsigned char>> frames;
		while (true) {
			zmq::message_t incoming;
			const auto received = sockets_->dealer->recv(incoming, zmq::recv_flags::none);
			if (!received.has_value()) {
				throw std::runtime_error("Malamute recv failed");
			}
			std::vector<unsigned char> frame(incoming.size());
			if (!frame.empty()) {
				std::memcpy(frame.data(), incoming.data(), frame.size());
			}
			int more = 0;
			std::size_t moreSize = sizeof(more);
			sockets_->dealer->getsockopt(ZMQ_RCVMORE, &more, &moreSize);
			frames.push_back(std::move(frame));
			if (more == 0) {
				break;
			}
		}
		return Decode(frames);
	}

	MalamuteMessage MalamuteSession::WaitForControl()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(rpcTimeoutMs_);
		while (!stop_.load(std::memory_order_acquire)) {
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline) {
				break;
			}
			auto slice = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
			if (slice > kPollSlice) {
				slice = kPollSlice;
			}
			if (!Poll(slice)) {
				continue;
			}
			const MalamuteMessage message = RecvMessage();
			if (message.id == kOk || message.id == kError) {
				return message;
			}
			if (message.id == kConnectionPing) {
				MalamuteMessage pong;
				pong.id = kConnectionPong;
				SendFrames(Encode(pong));
			}
		}
		if (stop_.load(std::memory_order_acquire)) {
			throw std::runtime_error("Malamute session stopped");
		}
		throw std::runtime_error(
			"Malamute timed out waiting for the broker at " + host_ + ":" + std::to_string(port_));
	}

	void MalamuteSession::Handshake(const std::string& serviceName)
	{
		if (host_.empty() || port_ == 0) {
			throw std::runtime_error("Malamute host and port are required");
		}
		if (serviceName.empty() || serviceName.size() > kMaxStringBytes) {
			throw std::runtime_error("Malamute service name is invalid");
		}
		EnsureSocket();

		MalamuteMessage open;
		open.id = kConnectionOpen;
		open.address = clientAddress_;
		SendFrames(Encode(open));
		const MalamuteMessage opened = WaitForControl();
		if (opened.id == kError) {
			throw std::runtime_error("Malamute broker rejected CONNECTION-OPEN: " + opened.statusReason);
		}

		// Current malamute accepts CREDIT and ignores the amount. CONFIRM is not
		// sent: the broker treats it as unimplemented and disconnects the client.
		MalamuteMessage credit;
		credit.id = kCredit;
		credit.credit = kInitialCredit;
		SendFrames(Encode(credit));

		MalamuteMessage offer;
		offer.id = kServiceOffer;
		offer.address = serviceName;
		offer.pattern = kMatchAll;
		SendFrames(Encode(offer));
		const MalamuteMessage offered = WaitForControl();
		if (offered.id == kError) {
			throw std::runtime_error("Malamute broker rejected SERVICE-OFFER: " + offered.statusReason);
		}
	}

	void MalamuteSession::HandleMessage(const MalamuteMessage& message)
	{
		if (message.id == kServiceDeliver) {
			if (onDeliver_) {
				onDeliver_(*this, message);
			}
			return;
		}
		if (message.id == kError) {
			Fail(message.statusReason.empty()
				? std::string("Malamute broker returned ERROR")
				: "Malamute broker error: " + message.statusReason);
			return;
		}
		if (message.id == kConnectionPing) {
			MalamuteMessage pong;
			pong.id = kConnectionPong;
			SendFrames(Encode(pong));
		}
	}

	void MalamuteSession::Fail(const std::string& error)
	{
		if (broken_.load(std::memory_order_acquire)) {
			return;
		}
		brokenError_ = error;
		broken_.store(true, std::memory_order_release);
		stop_.store(true, std::memory_order_release);
		if (onBroken_) {
			onBroken_(error);
		}
	}

	void MalamuteSession::IoLoop()
	{
		auto nextPing = std::chrono::steady_clock::now() + kPingInterval;
		try {
			while (!stop_.load(std::memory_order_acquire)) {
				DrainOutbound();
				if (Poll(kPollSlice)) {
					HandleMessage(RecvMessage());
				}
				if (broken_.load(std::memory_order_acquire) || stop_.load(std::memory_order_acquire)) {
					break;
				}
				DrainOutbound();
				if (std::chrono::steady_clock::now() >= nextPing) {
					MalamuteMessage ping;
					ping.id = kConnectionPing;
					SendFrames(Encode(ping));
					nextPing = std::chrono::steady_clock::now() + kPingInterval;
				}
			}
		}
		catch (const std::exception& ex) {
			Fail(ex.what());
		}
		catch (...) {
			Fail("Malamute connection failed");
		}
	}

	void MalamuteSession::Run(const std::string& serviceName, DeliverHandler onDeliver, BrokenHandler onBroken)
	{
		onDeliver_ = std::move(onDeliver);
		onBroken_ = std::move(onBroken);
		if (stop_.load(std::memory_order_acquire)) {
			return;
		}
		Handshake(serviceName);
		if (stop_.load(std::memory_order_acquire)) {
			return;
		}
		std::cout << "[INFO] Malamute service offered " << serviceName << std::endl;
		IoLoop();
	}

	void MalamuteSession::StartBackground(const std::string& serviceName, DeliverHandler onDeliver, BrokenHandler onBroken)
	{
		onDeliver_ = std::move(onDeliver);
		onBroken_ = std::move(onBroken);
		Handshake(serviceName);
		if (stop_.load(std::memory_order_acquire)) {
			throw std::runtime_error("Malamute session stopped during connect");
		}
		io_ = std::thread([this] { IoLoop(); });
	}

	void MalamuteSession::RequestStop()
	{
		stop_.store(true, std::memory_order_release);
		if (io_.joinable()) {
			io_.join();
		}
	}

	void MalamuteSession::SendService(
		const std::string& service,
		const std::string& subject,
		const std::string& tracker,
		std::uint32_t timeoutMs,
		std::vector<unsigned char> payload)
	{
		if (Broken()) {
			throw std::runtime_error(brokenError_.empty() ? std::string("Malamute connection is not available") : brokenError_);
		}
		MalamuteMessage message;
		message.id = kServiceSend;
		message.address = service;
		message.subject = subject.empty() ? kSubject : subject;
		message.tracker = tracker;
		message.timeout = timeoutMs;
		message.content.push_back(std::move(payload));
		Enqueue(std::move(message));
	}

	MalamuteClient::MalamuteClient(MalamuteClientConfig config)
		: config_(std::move(config))
	{
	}

	MalamuteClient::~MalamuteClient()
	{
		std::shared_ptr<MalamuteSession> session;
		{
			std::lock_guard<std::mutex> lock(sessionMutex_);
			session = std::move(session_);
		}
		if (session) {
			session->RequestStop();
		}
		pending_.Close("Malamute client is shutting down");
	}

	std::shared_ptr<MalamuteSession> MalamuteClient::EnsureSession()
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
			throw std::runtime_error("Malamute client: name must be MalamutePlugin or libMalamutePlugin");
		}
		if (config_.service.empty()) {
			throw std::runtime_error("Malamute service is not configured");
		}

		auto session = std::make_shared<MalamuteSession>(
			config_.host,
			config_.port,
			MakeAddress('c'),
			config_.rpcTimeoutMs);
		session->StartBackground(
			session->ClientAddress(),
			[this](MalamuteSession&, const MalamuteMessage& message) {
				if (message.tracker.empty()) {
					return;
				}
				pending_.Complete(message.tracker, JoinContent(message));
			},
			[this](const std::string& error) {
				pending_.FailAll(error);
			});
		session_ = session;
		return session_;
	}

	std::vector<unsigned char> MalamuteClient::Call(const unsigned char* payload, std::size_t payloadSize)
	{
		if (payloadSize > 0 && payload == nullptr) {
			throw std::invalid_argument("Malamute client: null payload with non-zero length");
		}
		const std::shared_ptr<MalamuteSession> session = EnsureSession();
		const std::string tracker = MakeTracker();
		auto ticket = pending_.Register(tracker);
		std::vector<unsigned char> body;
		if (payloadSize > 0) {
			body.assign(payload, payload + payloadSize);
		}
		session->SendService(config_.service, kSubject, tracker, config_.rpcTimeoutMs, std::move(body));

		std::vector<unsigned char> response;
		if (!ticket.Wait(std::chrono::milliseconds(config_.rpcTimeoutMs), response)) {
			throw std::runtime_error(
				"Malamute RPC timed out after " + std::to_string(config_.rpcTimeoutMs)
				+ " ms waiting for tracker " + tracker);
		}
		return response;
	}
}
