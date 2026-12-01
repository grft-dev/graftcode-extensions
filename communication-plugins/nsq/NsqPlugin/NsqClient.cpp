#include "NsqClient.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace Graftcode::Plugins::Nsq;

namespace
{
	using Json = nlohmann::json;

#ifdef _WIN32
	using SocketHandle = SOCKET;
	constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
	using SocketHandle = int;
	constexpr SocketHandle kInvalidSocket = -1;
#endif

	constexpr std::uint32_t kFrameResponse = 0;
	constexpr std::uint32_t kFrameError = 1;
	constexpr std::uint32_t kFrameMessage = 2;
	constexpr std::uint32_t kMaxFrameSize = 16u * 1024u * 1024u;
	constexpr std::size_t kMaxNameLength = 64;
	constexpr std::size_t kMessageHeaderSize = 26;
	constexpr std::size_t kMaxInboundMessages = 64;

	std::atomic<std::uint64_t> tokenCounter{ 0 };

	std::int64_t NowMs()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	void CloseSocketHandle(SocketHandle socket)
	{
		if (socket == kInvalidSocket) {
			return;
		}
#ifdef _WIN32
		closesocket(socket);
#else
		::shutdown(socket, SHUT_RDWR);
		::close(socket);
#endif
	}

	bool FinishConnect(SocketHandle socket)
	{
		fd_set writeSet;
		FD_ZERO(&writeSet);
		FD_SET(socket, &writeSet);
		timeval timeout{};
		timeout.tv_sec = 5;
		timeout.tv_usec = 0;
#ifdef _WIN32
		const int selected = ::select(0, nullptr, &writeSet, nullptr, &timeout);
#else
		const int selected = ::select(static_cast<int>(socket) + 1, nullptr, &writeSet, nullptr, &timeout);
#endif
		if (selected <= 0) {
			return false;
		}
		int soError = 0;
#ifdef _WIN32
		int length = sizeof(soError);
		if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &length) != 0 || soError != 0) {
			return false;
		}
#else
		socklen_t length = sizeof(soError);
		if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, &soError, &length) != 0 || soError != 0) {
			return false;
		}
#endif
		return true;
	}

	void SetBlocking(SocketHandle socket, bool blocking)
	{
#ifdef _WIN32
		u_long mode = blocking ? 0u : 1u;
		::ioctlsocket(socket, FIONBIO, &mode);
#else
		int flags = ::fcntl(socket, F_GETFL, 0);
		if (flags < 0) {
			return;
		}
		if (blocking) {
			::fcntl(socket, F_SETFL, flags & ~O_NONBLOCK);
		}
		else {
			::fcntl(socket, F_SETFL, flags | O_NONBLOCK);
		}
#endif
	}

	void EnableNoDelay(SocketHandle socket)
	{
		int one = 1;
#ifdef _WIN32
		::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
#else
		::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#endif
	}

	bool IsNameChar(unsigned char ch)
	{
		return (ch >= 'a' && ch <= 'z')
			|| (ch >= 'A' && ch <= 'Z')
			|| (ch >= '0' && ch <= '9')
			|| ch == '_'
			|| ch == '-';
	}

	bool IsSafeIdChar(unsigned char ch)
	{
		return ch > 32 && ch < 127;
	}

	void AppendBe32(std::vector<byte>& out, std::uint32_t value)
	{
		out.push_back(static_cast<byte>((value >> 24) & 0xffu));
		out.push_back(static_cast<byte>((value >> 16) & 0xffu));
		out.push_back(static_cast<byte>((value >> 8) & 0xffu));
		out.push_back(static_cast<byte>(value & 0xffu));
	}

	std::uint32_t ReadBe32(const byte* data)
	{
		return (static_cast<std::uint32_t>(data[0]) << 24)
			| (static_cast<std::uint32_t>(data[1]) << 16)
			| (static_cast<std::uint32_t>(data[2]) << 8)
			| static_cast<std::uint32_t>(data[3]);
	}

	std::uint16_t ReadBe16(const byte* data)
	{
		return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) | data[1]);
	}

	std::string FrameText(const std::vector<byte>& data)
	{
		std::string text;
		text.reserve(data.size());
		for (const byte value : data) {
			if (value == 0) {
				break;
			}
			text.push_back(static_cast<char>(value));
		}
		return text;
	}

	bool IsAsyncError(const std::string& text)
	{
		return text.rfind("E_FIN_FAILED", 0) == 0
			|| text.rfind("E_REQ_FAILED", 0) == 0
			|| text.rfind("E_TOUCH_FAILED", 0) == 0;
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

	bool LooksLikeNsq(const Json& node)
	{
		if (!node.is_object()) {
			return false;
		}
		if (node.contains("requestTopic")) {
			return true;
		}
		const auto nameIt = node.find("name");
		if (nameIt != node.end() && nameIt->is_string() && IsPluginName(nameIt->get<std::string>())) {
			return true;
		}
		if (node.contains("queue")
			&& (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))
			&& !node.contains("user")
			&& !node.contains("vhost")
			&& !node.contains("password")
			&& !node.contains("brokers")
			&& !node.contains("tube")) {
			return true;
		}
		return false;
	}

	const Json* FindNsqNode(const Json& node, bool isRoot)
	{
		if (!node.is_object() && !node.is_array()) {
			return nullptr;
		}
		if (node.is_object()) {
			if (LooksLikeNsq(node)) {
				return &node;
			}
			if (isRoot && !node.contains("configurations")
				&& ((node.contains("name") && node["name"].is_string())
					|| node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
				return &node;
			}
			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindNsqNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}
		for (const auto& item : node) {
			const Json* found = FindNsqNode(item, false);
			if (found != nullptr) {
				return found;
			}
		}
		return nullptr;
	}

	void ApplyNsqConfig(const Json& node, NsqClientConfig& config)
	{
		if (!node.is_object()) {
			return;
		}

		const auto nameIt = node.find("name");
		if (nameIt != node.end() && nameIt->is_string()) {
			config.name = nameIt->get<std::string>();
		}

		const auto hostIt = node.find("host");
		if (hostIt != node.end() && hostIt->is_string()) {
			config.host = hostIt->get<std::string>();
		}

		const auto portIt = node.find("port");
		if (portIt != node.end() && portIt->is_number_integer()) {
			const auto parsedPort = portIt->get<int64_t>();
			if (parsedPort > 0 && parsedPort <= std::numeric_limits<std::uint16_t>::max()) {
				config.port = static_cast<std::uint16_t>(parsedPort);
			}
		}

		const auto topicIt = node.find("requestTopic");
		if (topicIt != node.end() && topicIt->is_string()) {
			config.requestTopic = topicIt->get<std::string>();
		}
		else {
			const auto queueIt = node.find("queue");
			if (queueIt != node.end() && queueIt->is_string()) {
				config.requestTopic = queueIt->get<std::string>();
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

	std::string MakeToken()
	{
		const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto sequence = tokenCounter.fetch_add(1, std::memory_order_relaxed);
		std::random_device device;
		std::ostringstream oss;
		oss << std::hex << now << sequence << device();
		std::string token = oss.str();
		if (token.size() > 48) {
			token = token.substr(token.size() - 48);
		}
		if (token.empty()) {
			token = "0";
		}
		return token;
	}
}

struct NsqConnection::CommandWait
{
	bool done{ false };
	bool ok{ false };
	std::string error;
};

struct NsqConnection::SocketState
{
#ifdef _WIN32
	SocketState()
	{
		WSADATA wsaData{};
		if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
			throw std::runtime_error("NSQ: WSAStartup failed");
		}
		started_ = true;
	}

	~SocketState()
	{
		Close();
		if (started_) {
			WSACleanup();
		}
	}
#else
	SocketState() = default;
	~SocketState()
	{
		Close();
	}
#endif

	SocketState(const SocketState&) = delete;
	SocketState& operator=(const SocketState&) = delete;

	void Adopt(SocketHandle socket)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (socket_ != kInvalidSocket) {
			CloseSocketHandle(socket_);
		}
		socket_ = socket;
	}

	SocketHandle Handle()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return socket_;
	}

	void Close()
	{
		SocketHandle socket = kInvalidSocket;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			socket = socket_;
			socket_ = kInvalidSocket;
		}
		CloseSocketHandle(socket);
	}

	std::mutex mutex_;
	SocketHandle socket_{ kInvalidSocket };
#ifdef _WIN32
	bool started_{ false };
#endif
};

void Graftcode::Plugins::Nsq::ValidateNsqName(const std::string& name, const char* what)
{
	const char* label = what != nullptr ? what : "name";
	if (name.empty() || name.size() > kMaxNameLength) {
		throw std::runtime_error(std::string("NSQ: invalid ") + label);
	}
	for (const unsigned char ch : name) {
		if (!IsNameChar(ch)) {
			throw std::runtime_error(std::string("NSQ: invalid ") + label);
		}
	}
}

std::vector<byte> Graftcode::Plugins::Nsq::ProtocolMagic()
{
	return { static_cast<byte>(' '), static_cast<byte>(' '), static_cast<byte>('V'), static_cast<byte>('2') };
}

std::string Graftcode::Plugins::Nsq::BuildSubscribeCommand(const std::string& topic, const std::string& channel)
{
	ValidateNsqName(topic, "topic");
	ValidateNsqName(channel, "channel");
	return "SUB " + topic + " " + channel + "\n";
}

std::string Graftcode::Plugins::Nsq::BuildReadyCommand(int count)
{
	if (count < 0) {
		throw std::runtime_error("NSQ: RDY count must be >= 0");
	}
	return "RDY " + std::to_string(count) + "\n";
}

std::string Graftcode::Plugins::Nsq::BuildFinishCommand(const std::string& messageId)
{
	if (messageId.size() != 16) {
		throw std::runtime_error("NSQ: message id must be 16 bytes");
	}
	for (const unsigned char ch : messageId) {
		if (!IsSafeIdChar(ch)) {
			throw std::runtime_error("NSQ: message id must be 16 bytes");
		}
	}
	return "FIN " + messageId + "\n";
}

std::string Graftcode::Plugins::Nsq::BuildNopCommand()
{
	return "NOP\n";
}

std::vector<byte> Graftcode::Plugins::Nsq::BuildPubCommand(const std::string& topic, const std::vector<byte>& body)
{
	ValidateNsqName(topic, "topic");
	if (body.size() > std::numeric_limits<std::uint32_t>::max()) {
		throw std::runtime_error("NSQ: message is too large");
	}
	const std::string line = "PUB " + topic + "\n";
	std::vector<byte> out(line.begin(), line.end());
	AppendBe32(out, static_cast<std::uint32_t>(body.size()));
	out.insert(out.end(), body.begin(), body.end());
	return out;
}

std::vector<byte> Graftcode::Plugins::Nsq::BuildMessageFrame(const std::string& messageId, const std::vector<byte>& body)
{
	if (messageId.size() != 16) {
		throw std::runtime_error("NSQ: message id must be 16 bytes");
	}
	std::vector<byte> payload(kMessageHeaderSize + body.size());
	payload[8] = 0;
	payload[9] = 1;
	std::memcpy(payload.data() + 10, messageId.data(), 16);
	if (!body.empty()) {
		std::memcpy(payload.data() + kMessageHeaderSize, body.data(), body.size());
	}
	const auto frameSize = static_cast<std::uint32_t>(4u + payload.size());
	std::vector<byte> frame;
	frame.reserve(4u + frameSize);
	AppendBe32(frame, frameSize);
	AppendBe32(frame, kFrameMessage);
	frame.insert(frame.end(), payload.begin(), payload.end());
	return frame;
}

std::size_t Graftcode::Plugins::Nsq::TryParseFrame(const byte* data, std::size_t size, NsqFrame& frame)
{
	if (data == nullptr || size < 4) {
		return 0;
	}
	const std::uint32_t frameSize = ReadBe32(data);
	if (frameSize < 4 || frameSize > kMaxFrameSize) {
		throw std::runtime_error("NSQ: illegal frame size");
	}
	const std::size_t total = static_cast<std::size_t>(frameSize) + 4u;
	if (size < total) {
		return 0;
	}
	frame.type = ReadBe32(data + 4);
	const std::size_t dataSize = static_cast<std::size_t>(frameSize) - 4u;
	frame.data.assign(data + 8, data + 8 + dataSize);
	return total;
}

NsqMessage Graftcode::Plugins::Nsq::ParseNsqMessage(const byte* data, std::size_t size)
{
	if (data == nullptr || size < kMessageHeaderSize) {
		throw std::runtime_error("NSQ: message frame is too short");
	}
	(void)ReadBe16(data + 8);
	NsqMessage message;
	message.id.assign(reinterpret_cast<const char*>(data + 10), 16);
	if (size > kMessageHeaderSize) {
		message.body.assign(data + kMessageHeaderSize, data + size);
	}
	return message;
}

std::vector<byte> Graftcode::Plugins::Nsq::EncodeMessageBody(const MessageEnvelope& envelope)
{
	if (envelope.correlationId.empty()
		|| envelope.correlationId.find('\n') != std::string::npos
		|| envelope.correlationId.find('\r') != std::string::npos) {
		throw std::runtime_error("NSQ: correlation id must be a single line");
	}
	ValidateNsqName(envelope.replyTopic, "topic");

	std::vector<byte> body;
	body.reserve(envelope.correlationId.size() + envelope.replyTopic.size() + envelope.payload.size() + 2);
	body.insert(body.end(), envelope.correlationId.begin(), envelope.correlationId.end());
	body.push_back(static_cast<byte>('\n'));
	body.insert(body.end(), envelope.replyTopic.begin(), envelope.replyTopic.end());
	body.push_back(static_cast<byte>('\n'));
	body.insert(body.end(), envelope.payload.begin(), envelope.payload.end());
	return body;
}

MessageEnvelope Graftcode::Plugins::Nsq::DecodeMessageBody(const byte* data, std::size_t size)
{
	if (data == nullptr && size > 0) {
		throw std::runtime_error("NSQ: message body is missing the correlation header");
	}
	const auto* bytes = reinterpret_cast<const char*>(data);
	std::size_t firstNewline = std::string::npos;
	std::size_t secondNewline = std::string::npos;
	for (std::size_t i = 0; i < size; ++i) {
		if (bytes[i] != '\n') {
			continue;
		}
		if (firstNewline == std::string::npos) {
			firstNewline = i;
		}
		else {
			secondNewline = i;
			break;
		}
	}
	if (firstNewline == std::string::npos || secondNewline == std::string::npos || firstNewline == 0) {
		throw std::runtime_error("NSQ: message body is missing the correlation header");
	}

	MessageEnvelope envelope;
	envelope.correlationId.assign(bytes, bytes + firstNewline);
	envelope.replyTopic.assign(bytes + firstNewline + 1, bytes + secondNewline);
	if (envelope.correlationId.empty() || envelope.replyTopic.empty()) {
		throw std::runtime_error("NSQ: message body is missing the correlation header");
	}
	ValidateNsqName(envelope.replyTopic, "topic");
	const std::size_t payloadOffset = secondNewline + 1;
	if (payloadOffset < size) {
		envelope.payload.assign(data + payloadOffset, data + size);
	}
	return envelope;
}

std::uint32_t Graftcode::Plugins::Nsq::NopSilenceMs(std::uint32_t rpcTimeoutMs)
{
	if (rpcTimeoutMs == 0) {
		rpcTimeoutMs = kDefaultRpcTimeoutMs;
	}
	const std::uint32_t half = rpcTimeoutMs / 2u;
	return half == 0 ? 1u : half;
}

std::string Graftcode::Plugins::Nsq::MakeReplyTopic()
{
	const std::string topic = std::string(kReplyTopicPrefix) + MakeToken();
	ValidateNsqName(topic, "topic");
	return topic;
}

bool Graftcode::Plugins::Nsq::IsPluginName(const std::string& name)
{
	return name == "NsqPlugin" || name == "libNsqPlugin";
}

void Graftcode::Plugins::Nsq::ApplyConfigSource(const std::string& configSource, NsqClientConfig& config)
{
	const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
	if (!parsed.has_value()) {
		return;
	}
	const Json* node = FindNsqNode(parsed.value(), true);
	if (node == nullptr) {
		return;
	}
	ApplyNsqConfig(*node, config);
}

NsqConnection::NsqConnection()
	: socket_(std::make_unique<SocketState>())
{
}

NsqConnection::~NsqConnection()
{
	Close();
}

void NsqConnection::ShutdownUnlocked()
{
	stopping_.store(true, std::memory_order_release);
	keepaliveCv_.notify_all();
	socket_->Close();

	std::thread reader;
	std::thread keepalive;
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		reader = std::move(reader_);
		keepalive = std::move(keepalive_);
	}
	if (reader.joinable() && reader.get_id() != std::this_thread::get_id()) {
		reader.join();
	}
	if (keepalive.joinable() && keepalive.get_id() != std::this_thread::get_id()) {
		keepalive.join();
	}
	FailClosed("NSQ: connection is closed");
}

void NsqConnection::Connect(const std::string& host, std::uint16_t port, std::uint32_t rpcTimeoutMs)
{
	std::lock_guard<std::mutex> life(lifecycleMutex_);
	ShutdownUnlocked();

	if (host.empty() || port == 0) {
		throw std::runtime_error("NSQ: host and port are required");
	}

	stopping_.store(false, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(stateMutex_);
		closed_ = false;
		closedError_.clear();
		pending_.reset();
		while (!messages_.empty()) {
			messages_.pop();
		}
		buffer_.clear();
		bufferOffset_ = 0;
	}
	rpcTimeoutMs_ = rpcTimeoutMs == 0 ? kDefaultRpcTimeoutMs : rpcTimeoutMs;

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;

	addrinfo* results = nullptr;
	const std::string portText = std::to_string(port);
	const int gaiResult = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
	if (gaiResult != 0 || results == nullptr) {
		throw std::runtime_error("NSQ: cannot resolve " + host + ":" + portText);
	}

	struct AddrInfoFree
	{
		addrinfo* pointer;
		~AddrInfoFree()
		{
			if (pointer != nullptr) {
				::freeaddrinfo(pointer);
			}
		}
	} freeResults{ results };

	SocketHandle connected = kInvalidSocket;
	for (addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
		const SocketHandle candidate = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (candidate == kInvalidSocket) {
			continue;
		}
#ifdef SO_NOSIGPIPE
		int one = 1;
		::setsockopt(candidate, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
		SetBlocking(candidate, false);
		const int connectResult = ::connect(candidate, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
		bool established = connectResult == 0;
		if (!established) {
#ifdef _WIN32
			const int err = WSAGetLastError();
			if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) {
				established = FinishConnect(candidate);
			}
#else
			if (errno == EINPROGRESS || errno == EWOULDBLOCK) {
				established = FinishConnect(candidate);
			}
#endif
		}
		if (established) {
			SetBlocking(candidate, true);
			EnableNoDelay(candidate);
			connected = candidate;
			break;
		}
		CloseSocketHandle(candidate);
	}

	if (connected == kInvalidSocket) {
		stopping_.store(true, std::memory_order_release);
		FailClosed("NSQ: cannot connect to " + host + ":" + portText);
		throw std::runtime_error("NSQ: cannot connect to " + host + ":" + portText);
	}

	socket_->Adopt(connected);
	const std::vector<byte> magic = ProtocolMagic();
	SendAll(magic.data(), magic.size());
	NoteActivity();

	reader_ = std::thread([this] { ReaderLoop(); });
	keepalive_ = std::thread([this] { KeepaliveLoop(); });
}

void NsqConnection::Close()
{
	std::lock_guard<std::mutex> life(lifecycleMutex_);
	ShutdownUnlocked();
}

void NsqConnection::SendAll(const void* data, std::size_t size)
{
	const auto* bytes = static_cast<const char*>(data);
	std::size_t sentTotal = 0;
	while (sentTotal < size) {
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("NSQ: connection is closed");
		}
#ifdef _WIN32
		const int sent = ::send(socket, bytes + sentTotal, static_cast<int>(size - sentTotal), 0);
#else
		const int flags =
#ifdef MSG_NOSIGNAL
			MSG_NOSIGNAL
#else
			0
#endif
			;
		const ssize_t sent = ::send(socket, bytes + sentTotal, size - sentTotal, flags);
#endif
		if (sent <= 0) {
			throw std::runtime_error("NSQ: socket send failed");
		}
		sentTotal += static_cast<std::size_t>(sent);
	}
}

void NsqConnection::SendLine(const std::string& line)
{
	std::lock_guard<std::mutex> lock(writeMutex_);
	SendAll(line.data(), line.size());
	NoteActivity();
}

void NsqConnection::SendBytes(const std::vector<byte>& bytes)
{
	std::lock_guard<std::mutex> lock(writeMutex_);
	if (!bytes.empty()) {
		SendAll(bytes.data(), bytes.size());
	}
	NoteActivity();
}

void NsqConnection::NoteActivity()
{
	lastActivityMs_.store(NowMs(), std::memory_order_relaxed);
}

void NsqConnection::FailClosed(const std::string& error)
{
	std::lock_guard<std::mutex> lock(stateMutex_);
	if (!closed_) {
		closed_ = true;
		closedError_ = error;
	}
	if (pending_) {
		pending_->done = true;
		pending_->ok = false;
		if (pending_->error.empty()) {
			pending_->error = closed_ ? closedError_ : error;
		}
		pending_.reset();
	}
	commandCv_.notify_all();
	messageCv_.notify_all();
}

std::shared_ptr<NsqConnection::CommandWait> NsqConnection::ArmCommand()
{
	auto wait = std::make_shared<CommandWait>();
	std::lock_guard<std::mutex> lock(stateMutex_);
	if (closed_) {
		throw std::runtime_error(closedError_.empty() ? "NSQ: connection is closed" : closedError_);
	}
	if (pending_) {
		throw std::runtime_error("NSQ: another command is waiting for a response");
	}
	pending_ = wait;
	return wait;
}

void NsqConnection::Disarm(const std::shared_ptr<CommandWait>& wait)
{
	std::lock_guard<std::mutex> lock(stateMutex_);
	if (pending_ == wait) {
		pending_.reset();
	}
}

void NsqConnection::WaitForCommand(const std::shared_ptr<CommandWait>& wait)
{
	std::unique_lock<std::mutex> lock(stateMutex_);
	const auto timeout = std::chrono::milliseconds(rpcTimeoutMs_ == 0 ? kDefaultRpcTimeoutMs : rpcTimeoutMs_);
	commandCv_.wait_for(lock, timeout, [&] { return wait->done || closed_; });
	if (!wait->done) {
		if (pending_ == wait) {
			pending_.reset();
		}
		if (closed_) {
			throw std::runtime_error(closedError_.empty() ? "NSQ: connection is closed" : closedError_);
		}
		throw std::runtime_error("NSQ: timed out waiting for nsqd");
	}
	if (!wait->ok) {
		throw std::runtime_error(wait->error.empty() ? "NSQ: nsqd rejected the command" : wait->error);
	}
}

void NsqConnection::Subscribe(const std::string& topic, const std::string& channel)
{
	std::lock_guard<std::mutex> commands(commandMutex_);
	const std::string line = BuildSubscribeCommand(topic, channel);
	const auto wait = ArmCommand();
	try {
		SendLine(line);
		WaitForCommand(wait);
	}
	catch (...) {
		Disarm(wait);
		throw;
	}
}

void NsqConnection::Ready(int count)
{
	SendLine(BuildReadyCommand(count));
}

void NsqConnection::Finish(const std::string& messageId)
{
	SendLine(BuildFinishCommand(messageId));
}

void NsqConnection::Publish(const std::string& topic, const std::vector<byte>& body)
{
	std::lock_guard<std::mutex> commands(commandMutex_);
	const std::vector<byte> command = BuildPubCommand(topic, body);
	const auto wait = ArmCommand();
	try {
		SendBytes(command);
		WaitForCommand(wait);
	}
	catch (...) {
		Disarm(wait);
		throw;
	}
}

std::optional<NsqMessage> NsqConnection::WaitMessage(std::chrono::milliseconds timeout)
{
	std::unique_lock<std::mutex> lock(stateMutex_);
	messageCv_.wait_for(lock, timeout, [&] { return closed_ || !messages_.empty(); });
	if (!messages_.empty()) {
		NsqMessage message = std::move(messages_.front());
		messages_.pop();
		return message;
	}
	if (closed_) {
		throw std::runtime_error(closedError_.empty() ? "NSQ: connection is closed" : closedError_);
	}
	return std::nullopt;
}

void NsqConnection::HandleFrame(const NsqFrame& frame)
{
	if (frame.type == kFrameResponse) {
		const std::string text = FrameText(frame.data);
		if (text == "_heartbeat_") {
			try {
				SendLine(BuildNopCommand());
			}
			catch (const std::exception&) {
				if (!stopping_.load(std::memory_order_acquire)) {
					FailClosed("NSQ: failed to answer heartbeat");
				}
			}
			return;
		}

		std::lock_guard<std::mutex> lock(stateMutex_);
		if (!pending_) {
			return;
		}
		pending_->done = true;
		pending_->ok = text == "OK";
		if (!pending_->ok) {
			pending_->error = text.empty() ? "NSQ: nsqd rejected the command" : ("NSQ: " + text);
		}
		pending_.reset();
		commandCv_.notify_all();
		return;
	}

	if (frame.type == kFrameError) {
		const std::string text = FrameText(frame.data);
		if (IsAsyncError(text)) {
			return;
		}
		std::lock_guard<std::mutex> lock(stateMutex_);
		if (!pending_) {
			return;
		}
		pending_->done = true;
		pending_->ok = false;
		pending_->error = text.empty() ? "NSQ: nsqd rejected the command" : ("NSQ: " + text);
		pending_.reset();
		commandCv_.notify_all();
		return;
	}

	if (frame.type == kFrameMessage) {
		NsqMessage message = ParseNsqMessage(frame.data.data(), frame.data.size());
		std::lock_guard<std::mutex> lock(stateMutex_);
		if (messages_.size() >= kMaxInboundMessages) {
			closed_ = true;
			closedError_ = "NSQ: inbound queue overflow";
			commandCv_.notify_all();
			messageCv_.notify_all();
			return;
		}
		messages_.push(std::move(message));
		messageCv_.notify_one();
	}
}

void NsqConnection::ReaderLoop()
{
	try {
		std::vector<byte> chunk(64 * 1024);
		while (!stopping_.load(std::memory_order_acquire)) {
			bool parsed = false;
			do {
				parsed = false;
				NsqFrame frame;
				const byte* data = buffer_.empty() || bufferOffset_ >= buffer_.size()
					? nullptr
					: buffer_.data() + bufferOffset_;
				const std::size_t available = buffer_.empty() || bufferOffset_ >= buffer_.size()
					? 0
					: buffer_.size() - bufferOffset_;
				const std::size_t consumed = available == 0 ? 0 : TryParseFrame(data, available, frame);
				if (consumed == 0) {
					break;
				}
				bufferOffset_ += consumed;
				if (bufferOffset_ == buffer_.size()) {
					buffer_.clear();
					bufferOffset_ = 0;
				}
				NoteActivity();
				HandleFrame(frame);
				parsed = true;
			} while (parsed && !stopping_.load(std::memory_order_acquire));

			if (stopping_.load(std::memory_order_acquire)) {
				break;
			}

			const SocketHandle socket = socket_->Handle();
			if (socket == kInvalidSocket) {
				throw std::runtime_error("NSQ: connection is closed");
			}
#ifdef _WIN32
			const int received = ::recv(socket, reinterpret_cast<char*>(chunk.data()), static_cast<int>(chunk.size()), 0);
#else
			const ssize_t received = ::recv(socket, reinterpret_cast<char*>(chunk.data()), chunk.size(), 0);
#endif
			if (received <= 0) {
				throw std::runtime_error("NSQ: connection closed while reading");
			}
			if (bufferOffset_ > 4096 && bufferOffset_ * 2 > buffer_.size()) {
				buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(bufferOffset_));
				bufferOffset_ = 0;
			}
			buffer_.insert(buffer_.end(), chunk.begin(), chunk.begin() + received);
			NoteActivity();
		}
	}
	catch (const std::exception& ex) {
		FailClosed(stopping_.load(std::memory_order_acquire) ? "NSQ: connection is closed" : ex.what());
		return;
	}
	catch (...) {
		FailClosed("NSQ: connection is closed");
		return;
	}
	FailClosed("NSQ: connection is closed");
}

void NsqConnection::KeepaliveLoop()
{
	while (!stopping_.load(std::memory_order_acquire)) {
		const auto silence = std::chrono::milliseconds(NopSilenceMs(rpcTimeoutMs_));
		const auto idleMs = NowMs() - lastActivityMs_.load(std::memory_order_relaxed);
		if (idleMs >= silence.count()) {
			try {
				SendLine(BuildNopCommand());
			}
			catch (const std::exception&) {
				break;
			}
			continue;
		}
		const auto remaining = silence - std::chrono::milliseconds(idleMs);
		std::unique_lock<std::mutex> lock(keepaliveMutex_);
		keepaliveCv_.wait_for(lock, remaining, [this] { return stopping_.load(std::memory_order_acquire); });
	}
}

NsqRpcClient::NsqRpcClient(NsqClientConfig config)
	: config_(std::move(config)),
	replyTopic_(MakeReplyTopic())
{
	if (!config_.name.empty() && !IsPluginName(config_.name)) {
		throw std::runtime_error("NSQ: unsupported plugin name \"" + config_.name + "\"");
	}
	if (config_.host.empty()) {
		config_.host = "localhost";
	}
	if (config_.port == 0) {
		config_.port = kDefaultPort;
	}
	if (config_.requestTopic.empty()) {
		config_.requestTopic = kDefaultRequestTopic;
	}
	if (config_.rpcTimeoutMs == 0) {
		config_.rpcTimeoutMs = kDefaultRpcTimeoutMs;
	}
	ValidateNsqName(config_.requestTopic, "topic");
	ValidateNsqName(replyTopic_, "topic");
}

NsqRpcClient::~NsqRpcClient()
{
	stopping_.store(true, std::memory_order_release);
	connection_.Close();
	if (reader_.joinable()) {
		reader_.join();
	}
	pending_.Close("NSQ client is shutting down");
}

void NsqRpcClient::EnsureStarted()
{
	std::lock_guard<std::mutex> lock(startMutex_);
	if (reader_.joinable()) {
		if (readerAlive_.load(std::memory_order_acquire)) {
			return;
		}
		reader_.join();
	}

	stopping_.store(false, std::memory_order_release);
	try {
		connection_.Connect(config_.host, config_.port, config_.rpcTimeoutMs);
		connection_.Subscribe(replyTopic_, kClientChannel);
		connection_.Ready(1);
	}
	catch (...) {
		connection_.Close();
		throw;
	}
	readerAlive_.store(true, std::memory_order_release);
	reader_ = std::thread([this] { ReadLoop(); });
}

void NsqRpcClient::ReadLoop()
{
	try {
		while (!stopping_.load(std::memory_order_acquire)) {
			std::optional<NsqMessage> message = connection_.WaitMessage(std::chrono::milliseconds(500));
			if (!message.has_value()) {
				continue;
			}
			try {
				const MessageEnvelope envelope = DecodeMessageBody(message->body.data(), message->body.size());
				pending_.Complete(envelope.correlationId, envelope.payload);
			}
			catch (const std::exception&) {
			}
			connection_.Finish(message->id);
			connection_.Ready(1);
		}
	}
	catch (const std::exception& ex) {
		if (!stopping_.load(std::memory_order_acquire)) {
			pending_.FailAll(ex.what());
		}
	}
	readerAlive_.store(false, std::memory_order_release);
}

std::vector<byte> NsqRpcClient::Call(const byte* payload, std::size_t payloadSize)
{
	if (config_.requestTopic.empty()) {
		throw std::runtime_error("NSQ request topic is not configured");
	}
	if (payloadSize > 0 && payload == nullptr) {
		throw std::invalid_argument("NSQ client: null payload with non-zero length");
	}
	ValidateNsqName(config_.requestTopic, "topic");

	EnsureStarted();

	const std::string correlationId = MakeToken();
	auto ticket = pending_.Register(correlationId);

	MessageEnvelope envelope;
	envelope.correlationId = correlationId;
	envelope.replyTopic = replyTopic_;
	if (payloadSize > 0) {
		envelope.payload.assign(payload, payload + payloadSize);
	}
	const std::vector<byte> body = EncodeMessageBody(envelope);
	connection_.Publish(config_.requestTopic, body);

	const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? kDefaultRpcTimeoutMs : config_.rpcTimeoutMs;
	std::vector<byte> response;
	if (!ticket.Wait(std::chrono::milliseconds(timeoutMs), response)) {
		throw std::runtime_error("NSQ RPC timed out after " + std::to_string(timeoutMs)
			+ " ms waiting for correlation id " + correlationId);
	}
	return response;
}
