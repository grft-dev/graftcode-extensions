#include "BullClient.h"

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

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace Graftcode::Plugins::Bull;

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

	constexpr std::int64_t kMaxBulk = 64 * 1024 * 1024;
	constexpr std::int64_t kMaxArray = 1024;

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

	void ValidateSingleLine(const std::string& value, const char* what)
	{
		if (value.empty() || value.find('\n') != std::string::npos || value.find('\r') != std::string::npos) {
			throw std::runtime_error(std::string("Bull: invalid ") + what);
		}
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

	bool LooksLikeBull(const Json& node)
	{
		if (!node.is_object()) {
			return false;
		}
		if (node.contains("requestQueue")) {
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
			&& !node.contains("tube")
			&& !node.contains("brokers")) {
			return true;
		}
		return false;
	}

	const Json* FindBullNode(const Json& node, bool isRoot)
	{
		if (!node.is_object() && !node.is_array()) {
			return nullptr;
		}
		if (node.is_object()) {
			if (LooksLikeBull(node)) {
				return &node;
			}
			if (isRoot && !node.contains("configurations")
				&& (node.contains("name") || node.contains("host") || node.contains("port")
					|| node.contains("rpcTimeoutMs") || node.contains("queue") || node.contains("requestQueue"))) {
				return &node;
			}
			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindBullNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}
		for (const auto& item : node) {
			const Json* found = FindBullNode(item, false);
			if (found != nullptr) {
				return found;
			}
		}
		return nullptr;
	}

	void ApplyBullConfig(const Json& node, BullClientConfig& config)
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

		const auto requestQueueIt = node.find("requestQueue");
		if (requestQueueIt != node.end() && requestQueueIt->is_string()) {
			config.requestQueue = requestQueueIt->get<std::string>();
		}
		else {
			const auto queueIt = node.find("queue");
			if (queueIt != node.end() && queueIt->is_string()) {
				config.requestQueue = queueIt->get<std::string>();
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

	std::atomic<std::uint64_t> tokenCounter{ 0 };

	std::string MakeToken()
	{
		static const unsigned salt = std::random_device{}();
		const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto sequence = tokenCounter.fetch_add(1, std::memory_order_relaxed);
		std::ostringstream oss;
		oss << std::hex << salt << now << sequence;
		return oss.str();
	}

	int ReceiveSome(SocketHandle socket, char* buffer, int capacity)
	{
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Bull: connection is closed");
		}
#ifdef _WIN32
		const int received = ::recv(socket, buffer, capacity, 0);
#else
		const ssize_t received = ::recv(socket, buffer, static_cast<std::size_t>(capacity), 0);
#endif
		if (received <= 0) {
			throw std::runtime_error("Bull: connection closed while reading");
		}
		return static_cast<int>(received);
	}
}

struct BullConnection::SocketState
{
#ifdef _WIN32
	SocketState()
	{
		WSADATA wsaData{};
		if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
			throw std::runtime_error("Bull: WSAStartup failed");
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

	SocketHandle Handle() const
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

	mutable std::mutex mutex_;
	SocketHandle socket_{ kInvalidSocket };
#ifdef _WIN32
	bool started_{ false };
#endif
};

struct BullConnection::RespValue
{
	enum class Kind { Simple, Error, Integer, Bulk, Array, Null };
	Kind kind{ Kind::Null };
	std::string text;
	std::int64_t integer{ 0 };
	std::vector<byte> bulk;
	std::vector<RespValue> elements;
};

std::vector<byte> Graftcode::Plugins::Bull::EncodeEnvelope(const BullEnvelope& envelope)
{
	ValidateSingleLine(envelope.correlationId, "correlation id");
	ValidateSingleLine(envelope.replyList, "reply list");

	std::vector<byte> body;
	body.reserve(envelope.correlationId.size() + envelope.replyList.size() + envelope.payload.size() + 2);
	body.insert(body.end(), envelope.correlationId.begin(), envelope.correlationId.end());
	body.push_back(static_cast<byte>('\n'));
	body.insert(body.end(), envelope.replyList.begin(), envelope.replyList.end());
	body.push_back(static_cast<byte>('\n'));
	body.insert(body.end(), envelope.payload.begin(), envelope.payload.end());
	return body;
}

BullEnvelope Graftcode::Plugins::Bull::DecodeEnvelope(const byte* data, std::size_t size)
{
	if (data == nullptr && size > 0) {
		throw std::runtime_error("Bull: message body is missing");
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
		throw std::runtime_error("Bull: message body is missing the correlation header");
	}

	BullEnvelope envelope;
	envelope.correlationId.assign(bytes, bytes + firstNewline);
	envelope.replyList.assign(bytes + firstNewline + 1, bytes + secondNewline);
	if (envelope.correlationId.empty() || envelope.replyList.empty()
		|| envelope.correlationId.find('\r') != std::string::npos
		|| envelope.replyList.find('\r') != std::string::npos) {
		throw std::runtime_error("Bull: message body is missing the correlation header");
	}
	const std::size_t payloadOffset = secondNewline + 1;
	if (payloadOffset < size) {
		envelope.payload.assign(data + payloadOffset, data + size);
	}
	return envelope;
}

std::string Graftcode::Plugins::Bull::WaitListName(const std::string& queue)
{
	ValidateSingleLine(queue, "queue name");
	return "bull:" + queue + ":wait";
}

std::uint32_t Graftcode::Plugins::Bull::BlpopSecondsFromTimeout(std::uint32_t rpcTimeoutMs)
{
	if (rpcTimeoutMs == 0) {
		rpcTimeoutMs = 30000;
	}
	const std::uint32_t seconds = rpcTimeoutMs / 1000;
	return seconds == 0 ? 1u : seconds;
}

bool Graftcode::Plugins::Bull::IsPluginName(const std::string& name)
{
	return name == "BullPlugin" || name == "libBullPlugin";
}

void Graftcode::Plugins::Bull::ApplyConfigSource(const std::string& configSource, BullClientConfig& config)
{
	const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
	if (!parsed.has_value()) {
		return;
	}
	const Json* node = FindBullNode(parsed.value(), true);
	if (node == nullptr) {
		return;
	}
	ApplyBullConfig(*node, config);
}

BullConnection::BullConnection()
	: socket_(std::make_unique<SocketState>())
{
}

BullConnection::~BullConnection()
{
	Close();
}

void BullConnection::Connect(const std::string& host, std::uint16_t port)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	if (host.empty() || port == 0) {
		throw std::runtime_error("Bull: host and port are required");
	}

	socket_->Close();
	incoming_.clear();

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;

	addrinfo* results = nullptr;
	const std::string portText = std::to_string(port);
	const int gaiResult = getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
	if (gaiResult != 0 || results == nullptr) {
		throw std::runtime_error("Bull: cannot resolve " + host + ":" + portText);
	}

	SocketHandle connected = kInvalidSocket;
	for (addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
		const SocketHandle candidate = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (candidate == kInvalidSocket) {
			continue;
		}
#ifdef SO_NOSIGPIPE
		int nosigpipe = 1;
		::setsockopt(candidate, SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, sizeof(nosigpipe));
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
			int one = 1;
#ifdef _WIN32
			::setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
#else
			::setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#endif
			connected = candidate;
			break;
		}
		CloseSocketHandle(candidate);
	}
	freeaddrinfo(results);

	if (connected == kInvalidSocket) {
		throw std::runtime_error("Bull: cannot connect to " + host + ":" + portText);
	}
	socket_->Adopt(connected);
}

void BullConnection::Close()
{
	if (socket_) {
		socket_->Close();
	}
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	incoming_.clear();
}

bool BullConnection::IsOpen() const
{
	return socket_ && socket_->Handle() != kInvalidSocket;
}

void BullConnection::EnsureOpen()
{
	if (socket_->Handle() == kInvalidSocket) {
		throw std::runtime_error("Bull: connection is closed");
	}
}

void BullConnection::SendAll(const void* data, std::size_t size)
{
	const auto* bytes = static_cast<const char*>(data);
	std::size_t sentTotal = 0;
	while (sentTotal < size) {
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Bull: connection is closed");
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
			throw std::runtime_error("Bull: socket send failed");
		}
		sentTotal += static_cast<std::size_t>(sent);
	}
}

void BullConnection::SetRecvTimeoutMs(std::uint32_t timeoutMs)
{
	const SocketHandle socket = socket_->Handle();
	if (socket == kInvalidSocket) {
		throw std::runtime_error("Bull: connection is closed");
	}
	const std::uint32_t capped = timeoutMs == 0 ? 1u : timeoutMs;
#ifdef _WIN32
	const DWORD milliseconds = capped;
	if (::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&milliseconds), sizeof(milliseconds)) != 0) {
		throw std::runtime_error("Bull: failed to set socket timeout");
	}
#else
	timeval timeout{};
	timeout.tv_sec = static_cast<long>(capped / 1000);
	timeout.tv_usec = static_cast<long>((capped % 1000) * 1000);
	if (::setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0) {
		throw std::runtime_error("Bull: failed to set socket timeout");
	}
#endif
}

char BullConnection::ReadByte()
{
	if (incoming_.empty()) {
		char buffer[4096];
		const int received = ReceiveSome(socket_->Handle(), buffer, static_cast<int>(sizeof(buffer)));
		incoming_.append(buffer, buffer + received);
	}
	const char value = incoming_.front();
	incoming_.erase(incoming_.begin());
	return value;
}

std::string BullConnection::ReadLine()
{
	while (true) {
		const auto newline = incoming_.find('\n');
		if (newline != std::string::npos) {
			std::string line = incoming_.substr(0, newline);
			incoming_.erase(0, newline + 1);
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			return line;
		}
		if (incoming_.size() > static_cast<std::size_t>(kMaxBulk)) {
			throw std::runtime_error("Bull: response line is too large");
		}
		char buffer[4096];
		const int received = ReceiveSome(socket_->Handle(), buffer, static_cast<int>(sizeof(buffer)));
		incoming_.append(buffer, buffer + received);
	}
}

void BullConnection::ReadExact(void* destination, std::size_t size)
{
	auto* out = static_cast<char*>(destination);
	std::size_t copied = 0;
	while (copied < size) {
		if (!incoming_.empty()) {
			const std::size_t take = std::min(incoming_.size(), size - copied);
			std::memcpy(out + copied, incoming_.data(), take);
			incoming_.erase(0, take);
			copied += take;
			continue;
		}
		char buffer[4096];
		const int received = ReceiveSome(socket_->Handle(), buffer, static_cast<int>(sizeof(buffer)));
		incoming_.append(buffer, buffer + received);
	}
}

void BullConnection::SendParts(const void* const* data, const std::size_t* sizes, std::size_t count)
{
	std::string frame;
	frame.reserve(32 + count * 16);
	frame += '*';
	frame += std::to_string(count);
	frame += "\r\n";
	for (std::size_t i = 0; i < count; ++i) {
		frame += '$';
		frame += std::to_string(sizes[i]);
		frame += "\r\n";
		if (sizes[i] > 0 && data[i] != nullptr) {
			frame.append(static_cast<const char*>(data[i]), sizes[i]);
		}
		frame += "\r\n";
	}
	SendAll(frame.data(), frame.size());
}

BullConnection::RespValue BullConnection::ReadValue()
{
	const char prefix = ReadByte();
	if (prefix == '+' || prefix == '-') {
		RespValue value;
		value.kind = prefix == '+' ? RespValue::Kind::Simple : RespValue::Kind::Error;
		value.text = ReadLine();
		return value;
	}
	if (prefix == ':') {
		RespValue value;
		value.kind = RespValue::Kind::Integer;
		try {
			value.integer = std::stoll(ReadLine());
		}
		catch (const std::exception&) {
			throw std::runtime_error("Bull: malformed RESP integer");
		}
		return value;
	}
	if (prefix == '$') {
		std::int64_t length = 0;
		try {
			length = std::stoll(ReadLine());
		}
		catch (const std::exception&) {
			throw std::runtime_error("Bull: malformed RESP bulk string");
		}
		RespValue value;
		if (length < 0) {
			value.kind = RespValue::Kind::Null;
			return value;
		}
		if (length > kMaxBulk) {
			throw std::runtime_error("Bull: bulk string is too large");
		}
		value.kind = RespValue::Kind::Bulk;
		value.bulk.resize(static_cast<std::size_t>(length));
		if (length > 0) {
			ReadExact(value.bulk.data(), value.bulk.size());
		}
		if (!ReadLine().empty()) {
			throw std::runtime_error("Bull: expected CRLF after bulk string");
		}
		return value;
	}
	if (prefix == '*') {
		std::int64_t length = 0;
		try {
			length = std::stoll(ReadLine());
		}
		catch (const std::exception&) {
			throw std::runtime_error("Bull: malformed RESP array");
		}
		RespValue value;
		if (length < 0) {
			value.kind = RespValue::Kind::Null;
			return value;
		}
		if (length > kMaxArray) {
			throw std::runtime_error("Bull: array is too large");
		}
		value.kind = RespValue::Kind::Array;
		value.elements.reserve(static_cast<std::size_t>(length));
		for (std::int64_t i = 0; i < length; ++i) {
			value.elements.push_back(ReadValue());
		}
		return value;
	}
	throw std::runtime_error("Bull: unknown RESP prefix");
}

std::int64_t BullConnection::RPush(const std::string& key, const std::vector<byte>& value)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	if (key.empty()) {
		throw std::runtime_error("Bull: Redis key is empty");
	}
	EnsureOpen();
	SetRecvTimeoutMs(15000);
	const char* command = "RPUSH";
	const void* data[] = {
		command,
		key.data(),
		value.empty() ? nullptr : static_cast<const void*>(value.data())
	};
	const std::size_t sizes[] = { 5u, key.size(), value.size() };
	SendParts(data, sizes, 3);

	const RespValue response = ReadValue();
	if (response.kind == RespValue::Kind::Error) {
		throw std::runtime_error("Bull: RPUSH failed: " + response.text);
	}
	if (response.kind != RespValue::Kind::Integer) {
		throw std::runtime_error("Bull: RPUSH returned an unexpected response");
	}
	return response.integer;
}

std::optional<BullPop> BullConnection::BlPop(const std::string& key, std::uint32_t timeoutSeconds)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	if (key.empty()) {
		throw std::runtime_error("Bull: Redis key is empty");
	}
	if (timeoutSeconds == 0) {
		throw std::runtime_error("Bull: BLPOP timeout must be at least 1 second");
	}
	EnsureOpen();
	const std::uint64_t waitMs = (static_cast<std::uint64_t>(timeoutSeconds) + 10ull) * 1000ull;
	const std::uint32_t socketTimeout = waitMs > 2147483647ull ? 2147483647u : static_cast<std::uint32_t>(waitMs);
	SetRecvTimeoutMs(socketTimeout);

	const std::string timeoutText = std::to_string(timeoutSeconds);
	const char* command = "BLPOP";
	const void* data[] = { command, key.data(), timeoutText.data() };
	const std::size_t sizes[] = { 5u, key.size(), timeoutText.size() };
	SendParts(data, sizes, 3);

	const RespValue response = ReadValue();
	if (response.kind == RespValue::Kind::Null) {
		return std::nullopt;
	}
	if (response.kind == RespValue::Kind::Error) {
		throw std::runtime_error("Bull: BLPOP failed: " + response.text);
	}
	if (response.kind != RespValue::Kind::Array || response.elements.size() != 2
		|| response.elements[0].kind != RespValue::Kind::Bulk
		|| response.elements[1].kind != RespValue::Kind::Bulk) {
		throw std::runtime_error("Bull: BLPOP returned an unexpected response");
	}

	BullPop pop;
	pop.key.assign(reinterpret_cast<const char*>(response.elements[0].bulk.data()), response.elements[0].bulk.size());
	pop.value = response.elements[1].bulk;
	return pop;
}

BullRpcClient::BullRpcClient(BullClientConfig config)
	: config_(std::move(config)),
	replyList_(WaitListName(std::string("graft.replies.") + MakeToken()))
{
	if (!config_.name.empty() && !IsPluginName(config_.name)) {
		throw std::runtime_error("Bull: unsupported plugin name \"" + config_.name + "\"");
	}
}

BullRpcClient::~BullRpcClient()
{
	stopping_.store(true, std::memory_order_release);
	replies_.Close();
	commands_.Close();
	if (reader_.joinable()) {
		reader_.join();
	}
	pending_.Close("Bull client is shutting down");
}

void BullRpcClient::EnsureStarted()
{
	std::lock_guard<std::mutex> lock(startMutex_);
	if (reader_.joinable() && readerAlive_.load(std::memory_order_acquire)) {
		if (!commands_.IsOpen()) {
			commands_.Connect(config_.host, config_.port);
		}
		return;
	}
	if (reader_.joinable()) {
		reader_.join();
	}

	stopping_.store(false, std::memory_order_release);
	commands_.Close();
	replies_.Close();
	try {
		commands_.Connect(config_.host, config_.port);
		replies_.Connect(config_.host, config_.port);
	}
	catch (...) {
		commands_.Close();
		replies_.Close();
		throw;
	}
	readerAlive_.store(true, std::memory_order_release);
	reader_ = std::thread([this] { ReadLoop(); });
}

void BullRpcClient::ReadLoop()
{
	try {
		const std::uint32_t seconds = BlpopSecondsFromTimeout(config_.rpcTimeoutMs);
		while (!stopping_.load(std::memory_order_acquire)) {
			const std::optional<BullPop> pop = replies_.BlPop(replyList_, seconds);
			if (!pop.has_value()) {
				continue;
			}
			try {
				const BullEnvelope envelope = DecodeEnvelope(pop->value.data(), pop->value.size());
				pending_.Complete(envelope.correlationId, envelope.payload);
			}
			catch (const std::exception&) {
			}
		}
	}
	catch (const std::exception& ex) {
		if (!stopping_.load(std::memory_order_acquire)) {
			pending_.FailAll(ex.what());
		}
	}
	readerAlive_.store(false, std::memory_order_release);
}

std::vector<byte> BullRpcClient::Call(const byte* payload, std::size_t payloadSize)
{
	if (config_.requestQueue.empty()) {
		throw std::runtime_error("Bull request queue is not configured");
	}
	if (payloadSize > 0 && payload == nullptr) {
		throw std::invalid_argument("Bull client: null payload with non-zero length");
	}

	EnsureStarted();

	const std::string correlationId = MakeToken();
	auto ticket = pending_.Register(correlationId);

	BullEnvelope envelope;
	envelope.correlationId = correlationId;
	envelope.replyList = replyList_;
	if (payloadSize > 0) {
		envelope.payload.assign(payload, payload + payloadSize);
	}
	const std::vector<byte> body = EncodeEnvelope(envelope);
	try {
		commands_.RPush(WaitListName(config_.requestQueue), body);
	}
	catch (...) {
		commands_.Close();
		throw;
	}

	const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
	std::vector<byte> response;
	if (!ticket.Wait(std::chrono::milliseconds(timeoutMs), response)) {
		throw std::runtime_error("Bull RPC timed out after " + std::to_string(timeoutMs)
			+ " ms waiting for correlation id " + correlationId);
	}
	return response;
}
