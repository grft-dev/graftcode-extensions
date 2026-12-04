#include "ActivemqClient.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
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
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <system_error>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>

using namespace Graftcode::Plugins::Activemq;

namespace
{
	using Json = nlohmann::json;

#ifdef _WIN32
	using SocketHandle = SOCKET;
	constexpr SocketHandle InvalidSocket = INVALID_SOCKET;
#else
	using SocketHandle = int;
	constexpr SocketHandle InvalidSocket = -1;
#endif

	constexpr int kConnectTimeoutMs = 2000;
	constexpr int kHandshakeTimeoutMs = 5000;
	constexpr int kProposedHeartbeatMs = 10000;
	// Artemis gives a STOMP connection with no client heart-beats a 60s connection TTL.
	// When the broker negotiates 0, optional EOLs still count as bytes on the wire.
	constexpr int kKeepAliveMs = 15000;
	constexpr std::size_t kMaxBodyBytes = 32u * 1024u * 1024u;
	constexpr int kReadChunk = 64 * 1024;

	class WsaLifetime
	{
	public:
		WsaLifetime()
		{
#ifdef _WIN32
			std::lock_guard<std::mutex> lock(Mutex());
			if (Count()++ == 0) {
				WSADATA data{};
				if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
					--Count();
					throw std::runtime_error("ActiveMQ: WSAStartup failed");
				}
			}
#endif
		}

		~WsaLifetime()
		{
#ifdef _WIN32
			std::lock_guard<std::mutex> lock(Mutex());
			if (--Count() == 0) {
				WSACleanup();
			}
#endif
		}

		WsaLifetime(const WsaLifetime&) = delete;
		WsaLifetime& operator=(const WsaLifetime&) = delete;

	private:
		static std::mutex& Mutex()
		{
			static std::mutex mutex;
			return mutex;
		}

		static int& Count()
		{
			static int count = 0;
			return count;
		}
	};

	std::int64_t NowMs()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	void CloseSocketHandle(SocketHandle socket)
	{
		if (socket == InvalidSocket) {
			return;
		}
#ifdef _WIN32
		closesocket(socket);
#else
		::close(socket);
#endif
	}

	void ShutdownSocketHandle(SocketHandle socket)
	{
		if (socket == InvalidSocket) {
			return;
		}
#ifdef _WIN32
		::shutdown(socket, SD_BOTH);
#else
		::shutdown(socket, SHUT_RDWR);
#endif
	}

	std::string SocketErrorText(const std::string& prefix)
	{
#ifdef _WIN32
		return prefix + " (WSA " + std::to_string(WSAGetLastError()) + ")";
#else
		return prefix + " (" + std::strerror(errno) + ")";
#endif
	}

	bool IsConnectInProgress()
	{
#ifdef _WIN32
		const int err = WSAGetLastError();
		return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEINVAL;
#else
		return errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EINTR;
#endif
	}

	void SetNonBlocking(SocketHandle socket, bool enabled)
	{
#ifdef _WIN32
		u_long mode = enabled ? 1u : 0u;
		if (ioctlsocket(socket, FIONBIO, &mode) != 0) {
			throw std::runtime_error(SocketErrorText("ActiveMQ: ioctlsocket failed"));
		}
#else
		int flags = fcntl(socket, F_GETFL, 0);
		if (flags < 0) {
			throw std::runtime_error(SocketErrorText("ActiveMQ: fcntl get failed"));
		}
		if (enabled) {
			flags |= O_NONBLOCK;
		}
		else {
			flags &= ~O_NONBLOCK;
		}
		if (fcntl(socket, F_SETFL, flags) != 0) {
			throw std::runtime_error(SocketErrorText("ActiveMQ: fcntl set failed"));
		}
#endif
	}

	int SocketSoError(SocketHandle socket)
	{
		int soError = 0;
#ifdef _WIN32
		int len = sizeof(soError);
		if (getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &len) != 0) {
			return WSAGetLastError();
		}
#else
		socklen_t len = sizeof(soError);
		if (getsockopt(socket, SOL_SOCKET, SO_ERROR, &soError, &len) != 0) {
			return errno;
		}
#endif
		return soError;
	}

	enum class WaitKind { Ready, Timeout, Error };

	WaitKind WaitWritable(SocketHandle socket, int timeoutMs)
	{
		fd_set writeSet;
		fd_set errSet;
		FD_ZERO(&writeSet);
		FD_ZERO(&errSet);
		FD_SET(socket, &writeSet);
		FD_SET(socket, &errSet);
		timeval timeout{};
		timeout.tv_sec = timeoutMs / 1000;
		timeout.tv_usec = (timeoutMs % 1000) * 1000;
#ifdef _WIN32
		const int result = ::select(0, nullptr, &writeSet, &errSet, &timeout);
#else
		const int result = ::select(socket + 1, nullptr, &writeSet, &errSet, &timeout);
#endif
		if (result > 0) {
			return WaitKind::Ready;
		}
		if (result == 0) {
			return WaitKind::Timeout;
		}
		return WaitKind::Error;
	}

	WaitKind WaitReadable(SocketHandle socket, int timeoutMs)
	{
		fd_set readSet;
		FD_ZERO(&readSet);
		FD_SET(socket, &readSet);
		timeval timeout{};
		timeout.tv_sec = timeoutMs / 1000;
		timeout.tv_usec = (timeoutMs % 1000) * 1000;
#ifdef _WIN32
		const int result = ::select(0, &readSet, nullptr, nullptr, &timeout);
#else
		const int result = ::select(socket + 1, &readSet, nullptr, nullptr, &timeout);
#endif
		if (result > 0 && FD_ISSET(socket, &readSet)) {
			return WaitKind::Ready;
		}
		if (result == 0) {
			return WaitKind::Timeout;
		}
		return WaitKind::Error;
	}

	void SendAll(SocketHandle socket, const unsigned char* data, std::size_t size)
	{
		std::size_t sentTotal = 0;
		while (sentTotal < size) {
#ifdef _WIN32
			const int sent = ::send(
				socket,
				reinterpret_cast<const char*>(data + sentTotal),
				static_cast<int>(size - sentTotal),
				0);
#else
			const ssize_t sent = ::send(
				socket,
				data + sentTotal,
				size - sentTotal,
#ifdef MSG_NOSIGNAL
				MSG_NOSIGNAL
#else
				0
#endif
			);
#endif
			if (sent <= 0) {
				throw std::runtime_error(SocketErrorText("ActiveMQ: socket send failed"));
			}
			sentTotal += static_cast<std::size_t>(sent);
		}
	}

	SocketHandle ConnectTcp(const std::string& host, std::uint16_t port, int timeoutMs)
	{
		addrinfo hints{};
		hints.ai_family = AF_UNSPEC;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;

		addrinfo* results = nullptr;
		const std::string portText = std::to_string(port);
		const int gai = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
		if (gai != 0 || results == nullptr) {
			throw std::runtime_error("ActiveMQ: getaddrinfo failed for " + host + ":" + portText);
		}

		struct AddrFree
		{
			addrinfo* pointer;
			~AddrFree()
			{
				if (pointer != nullptr) {
					freeaddrinfo(pointer);
				}
			}
		} guard{ results };

		for (addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
			const SocketHandle socket = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
			if (socket == InvalidSocket) {
				continue;
			}
			try {
				SetNonBlocking(socket, true);
				const int rc = ::connect(socket, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
				if (rc != 0 && !IsConnectInProgress()) {
					CloseSocketHandle(socket);
					continue;
				}
				if (rc != 0) {
					const WaitKind wait = WaitWritable(socket, timeoutMs);
					if (wait != WaitKind::Ready || SocketSoError(socket) != 0) {
						CloseSocketHandle(socket);
						continue;
					}
				}
				SetNonBlocking(socket, false);
#ifdef SO_NOSIGPIPE
				int one = 1;
				setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
				int noDelay = 1;
				setsockopt(
					socket,
					IPPROTO_TCP,
					TCP_NODELAY,
					reinterpret_cast<char*>(&noDelay),
					sizeof(noDelay));
				return socket;
			}
			catch (...) {
				CloseSocketHandle(socket);
				throw;
			}
		}

		throw std::runtime_error("ActiveMQ: cannot connect to " + host + ":" + portText);
	}

	std::string FrameErrorText(const StompFrame& frame)
	{
		const std::string message = frame.HeaderOrEmpty("message");
		std::string body(frame.body.begin(), frame.body.end());
		if (!message.empty() && !body.empty()) {
			return message + ": " + body;
		}
		if (!message.empty()) {
			return message;
		}
		if (!body.empty()) {
			return body;
		}
		return "broker sent ERROR";
	}

	bool ParseHeartbeatPair(const std::string& text, int& left, int& right)
	{
		const auto comma = text.find(',');
		if (comma == std::string::npos) {
			return false;
		}
		try {
			left = std::stoi(text.substr(0, comma));
			right = std::stoi(text.substr(comma + 1));
			return left >= 0 && right >= 0;
		}
		catch (...) {
			return false;
		}
	}

	std::string NewToken()
	{
		static std::atomic<std::uint64_t> sequence{ 0 };
		std::random_device device;
		std::mt19937_64 generator(device());
		std::ostringstream oss;
		oss << std::hex << generator() << sequence.fetch_add(1, std::memory_order_relaxed);
		return oss.str();
	}

	std::string NormalizeRelaxedJson(std::string jsonSource)
	{
		bool inString = false;
		char prev = '\0';
		for (char& c : jsonSource) {
			if (c == '"' && prev != '\\') {
				inString = !inString;
			}
			if (!inString && c == '=') {
				c = ':';
			}
			prev = c;
		}
		return jsonSource;
	}

	std::optional<Json> ParseJsonConfigSource(const std::string& configSource)
	{
		if (configSource.empty()) {
			return std::nullopt;
		}
		try {
			return Json::parse(NormalizeRelaxedJson(configSource));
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
			return Json::parse(NormalizeRelaxedJson(buffer.str()));
		}
		catch (...) {
			return std::nullopt;
		}
	}

	const Json* FindActivemqNode(const Json& node, bool isRoot = false)
	{
		if (node.is_object()) {
			const auto named = node.find("activemq");
			if (named != node.end() && named->is_object()) {
				return &(*named);
			}

			const bool hasDedicatedKeys = node.contains("queue")
				|| node.contains("user")
				|| node.contains("password")
				|| node.contains("rpcTimeoutMs");
			const bool hasHostAndPort = node.contains("host") && node.contains("port");
			const bool isPluginChannel = node.contains("type")
				&& node["type"].is_string()
				&& node["type"].get<std::string>() == "plugin";
			if (hasDedicatedKeys || (hasHostAndPort && (isPluginChannel || isRoot))) {
				return &node;
			}

			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindActivemqNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}

		if (node.is_array()) {
			for (const auto& item : node) {
				const Json* found = FindActivemqNode(item, false);
				if (found != nullptr) {
					return found;
				}
			}
		}
		return nullptr;
	}

	void ApplyJsonFields(const Json& node, ActivemqClientConfig& config, bool strict)
	{
		if (!node.is_object()) {
			if (strict) {
				throw std::runtime_error("ActiveMQ: configuration must be a JSON object");
			}
			return;
		}

		const auto applyString = [&](const char* key, std::string& target) {
			const auto it = node.find(key);
			if (it == node.end()) {
				return;
			}
			if (!it->is_string()) {
				if (strict) {
					throw std::runtime_error(std::string("ActiveMQ: field '") + key + "' must be a string");
				}
				return;
			}
			target = it->get<std::string>();
		};

		applyString("name", config.name);
		applyString("host", config.host);
		applyString("queue", config.queue);
		applyString("user", config.user);
		applyString("password", config.password);

		const auto portIt = node.find("port");
		if (portIt != node.end()) {
			if (!portIt->is_number_integer()) {
				if (strict) {
					throw std::runtime_error("ActiveMQ: field 'port' must be an integer");
				}
			}
			else {
				const auto parsed = portIt->get<std::int64_t>();
				if (parsed <= 0 || parsed > std::numeric_limits<std::uint16_t>::max()) {
					if (strict) {
						throw std::runtime_error("ActiveMQ: invalid port in configuration");
					}
				}
				else {
					config.port = static_cast<std::uint16_t>(parsed);
				}
			}
		}

		const auto timeoutIt = node.find("rpcTimeoutMs");
		if (timeoutIt != node.end()) {
			if (!timeoutIt->is_number_integer()) {
				if (strict) {
					throw std::runtime_error("ActiveMQ: field 'rpcTimeoutMs' must be an integer");
				}
			}
			else {
				const auto parsed = timeoutIt->get<std::int64_t>();
				if (parsed <= 0 || parsed > std::numeric_limits<std::uint32_t>::max()) {
					if (strict) {
						throw std::runtime_error("ActiveMQ: invalid rpcTimeoutMs in configuration");
					}
				}
				else {
					config.rpcTimeoutMs = static_cast<std::uint32_t>(parsed);
				}
			}
		}

		if (config.host.empty()) {
			if (strict) {
				throw std::runtime_error("ActiveMQ: host is empty");
			}
			config.host = "localhost";
		}
		if (config.queue.empty()) {
			if (strict) {
				throw std::runtime_error("ActiveMQ: queue is empty");
			}
			config.queue = "graft.requests";
		}
	}

	std::size_t FindByte(const unsigned char* data, std::size_t size, std::size_t from, unsigned char value)
	{
		for (std::size_t i = from; i < size; ++i) {
			if (data[i] == value) {
				return i;
			}
		}
		return std::string::npos;
	}
}

std::string Graftcode::Plugins::Activemq::StompDestination(const std::string& queue)
{
	if (queue.empty()) {
		return "/queue/graft.requests";
	}
	if (queue.front() == '/') {
		return queue;
	}
	return "/queue/" + queue;
}

const std::string* StompFrame::FindHeader(const std::string& name) const
{
	for (const auto& header : headers) {
		if (header.first == name) {
			return &header.second;
		}
	}
	return nullptr;
}

std::string StompFrame::HeaderOrEmpty(const std::string& name) const
{
	const std::string* value = FindHeader(name);
	return value == nullptr ? std::string() : *value;
}

void StompFrame::SetHeader(const std::string& name, const std::string& value)
{
	for (auto& header : headers) {
		if (header.first == name) {
			header.second = value;
			return;
		}
	}
	headers.emplace_back(name, value);
}

std::string StompFrame::Escape(const std::string& value)
{
	std::string out;
	out.reserve(value.size());
	for (const unsigned char c : value) {
		switch (c) {
		case '\\': out += "\\\\"; break;
		case '\r': out += "\\r"; break;
		case '\n': out += "\\n"; break;
		case ':': out += "\\c"; break;
		default: out.push_back(static_cast<char>(c)); break;
		}
	}
	return out;
}

std::string StompFrame::Unescape(const std::string& value)
{
	std::string out;
	out.reserve(value.size());
	for (std::size_t i = 0; i < value.size(); ++i) {
		if (value[i] != '\\') {
			out.push_back(value[i]);
			continue;
		}
		if (i + 1 >= value.size()) {
			throw std::runtime_error("ActiveMQ: truncated STOMP header escape");
		}
		switch (value[++i]) {
		case '\\': out.push_back('\\'); break;
		case 'c': out.push_back(':'); break;
		case 'n': out.push_back('\n'); break;
		case 'r': out.push_back('\r'); break;
		default:
			throw std::runtime_error("ActiveMQ: unknown STOMP header escape");
		}
	}
	return out;
}

std::vector<unsigned char> StompFrame::Encode() const
{
	std::string head = command;
	head.push_back('\n');
	for (const auto& header : headers) {
		head += Escape(header.first);
		head.push_back(':');
		head += Escape(header.second);
		head.push_back('\n');
	}
	head.push_back('\n');
	std::vector<unsigned char> bytes(head.begin(), head.end());
	bytes.insert(bytes.end(), body.begin(), body.end());
	bytes.push_back(0);
	return bytes;
}

StompDecodeResult Graftcode::Plugins::Activemq::DecodeStomp(const unsigned char* data, std::size_t size)
{
	StompDecodeResult result;
	if (data == nullptr || size == 0) {
		return result;
	}

	std::size_t index = 0;
	if (data[0] == '\n') {
		result.kind = StompDecodeKind::Heartbeat;
		result.consumed = 1;
		return result;
	}
	if (data[0] == '\r') {
		if (size < 2) {
			return result;
		}
		if (data[1] == '\n') {
			result.kind = StompDecodeKind::Heartbeat;
			result.consumed = 2;
			return result;
		}
		result.kind = StompDecodeKind::Error;
		result.error = "ActiveMQ: STOMP frame has a bare CR";
		return result;
	}

	const std::size_t commandEnd = FindByte(data, size, 0, '\n');
	if (commandEnd == std::string::npos) {
		return result;
	}
	std::string command(reinterpret_cast<const char*>(data), commandEnd);
	if (!command.empty() && command.back() == '\r') {
		command.pop_back();
	}
	if (command.empty()) {
		result.kind = StompDecodeKind::Error;
		result.error = "ActiveMQ: STOMP command is empty";
		return result;
	}
	index = commandEnd + 1;

	StompFrame frame;
	frame.command = std::move(command);
	bool headersDone = false;
	while (!headersDone) {
		const std::size_t lineEnd = FindByte(data, size, index, '\n');
		if (lineEnd == std::string::npos) {
			return result;
		}
		std::string line(reinterpret_cast<const char*>(data + index), lineEnd - index);
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		index = lineEnd + 1;
		if (line.empty()) {
			headersDone = true;
			break;
		}
		const auto colon = line.find(':');
		if (colon == std::string::npos) {
			result.kind = StompDecodeKind::Error;
			result.error = "ActiveMQ: STOMP header is missing ':'";
			return result;
		}
		try {
			const std::string name = StompFrame::Unescape(line.substr(0, colon));
			const std::string value = StompFrame::Unescape(line.substr(colon + 1));
			if (frame.FindHeader(name) == nullptr) {
				frame.headers.emplace_back(name, value);
			}
		}
		catch (const std::exception& ex) {
			result.kind = StompDecodeKind::Error;
			result.error = ex.what();
			return result;
		}
	}

	const std::string lengthText = frame.HeaderOrEmpty("content-length");
	if (!lengthText.empty()) {
		std::uint64_t length = 0;
		const char* begin = lengthText.data();
		const char* end = begin + lengthText.size();
		const auto parsed = std::from_chars(begin, end, length);
		if (parsed.ec != std::errc() || parsed.ptr != end) {
			result.kind = StompDecodeKind::Error;
			result.error = "ActiveMQ: invalid STOMP content-length";
			return result;
		}
		if (length > kMaxBodyBytes) {
			result.kind = StompDecodeKind::Error;
			result.error = "ActiveMQ: STOMP content-length is too large";
			return result;
		}
		if (size < index + static_cast<std::size_t>(length) + 1) {
			return result;
		}
		if (data[index + static_cast<std::size_t>(length)] != 0) {
			result.kind = StompDecodeKind::Error;
			result.error = "ActiveMQ: STOMP body is not terminated by NUL";
			return result;
		}
		frame.body.assign(data + index, data + index + static_cast<std::size_t>(length));
		result.kind = StompDecodeKind::Frame;
		result.consumed = index + static_cast<std::size_t>(length) + 1;
		result.frame = std::move(frame);
		return result;
	}

	const std::size_t nul = FindByte(data, size, index, 0);
	if (nul == std::string::npos) {
		return result;
	}
	if (nul - index > kMaxBodyBytes) {
		result.kind = StompDecodeKind::Error;
		result.error = "ActiveMQ: STOMP body is too large";
		return result;
	}
	frame.body.assign(data + index, data + nul);
	result.kind = StompDecodeKind::Frame;
	result.consumed = nul + 1;
	result.frame = std::move(frame);
	return result;
}

struct StompConnection::Impl
{
	WsaLifetime wsa;
	std::mutex writeMutex;
	std::mutex closeMutex;
	SocketHandle socket{ InvalidSocket };
	std::vector<unsigned char> incoming;
	std::deque<StompFrame> pendingFrames;
	std::atomic_bool stopping{ false };
	bool closed{ false };
	std::atomic<std::int64_t> sendIntervalMs{ kKeepAliveMs };
	std::atomic<std::int64_t> expectIntervalMs{ 0 };
	std::atomic<std::int64_t> lastReadMs{ 0 };
	std::atomic<std::int64_t> lastWriteMs{ 0 };
	std::thread heartbeat;

	~Impl()
	{
		Close();
	}

	void WriteRaw(const unsigned char* data, std::size_t size)
	{
		std::lock_guard<std::mutex> lock(writeMutex);
		if (socket == InvalidSocket) {
			throw std::runtime_error("ActiveMQ: connection is closed");
		}
		SendAll(socket, data, size);
		lastWriteMs.store(NowMs(), std::memory_order_release);
	}

	void WriteFrame(const StompFrame& frame)
	{
		const std::vector<unsigned char> bytes = frame.Encode();
		WriteRaw(bytes.data(), bytes.size());
	}

	void HeartbeatLoop()
	{
		while (!stopping.load(std::memory_order_acquire)) {
			std::int64_t interval = sendIntervalMs.load(std::memory_order_acquire);
			if (interval < 1000) {
				interval = 1000;
			}
			const std::int64_t idle = NowMs() - lastWriteMs.load(std::memory_order_acquire);
			if (idle >= interval) {
				try {
					const unsigned char newline = '\n';
					WriteRaw(&newline, 1);
				}
				catch (...) {
					return;
				}
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		}
	}

	void CheckReceiveTimeout()
	{
		const std::int64_t expect = expectIntervalMs.load(std::memory_order_acquire);
		if (expect <= 0) {
			return;
		}
		if (NowMs() - lastReadMs.load(std::memory_order_acquire) > expect * 2) {
			throw std::runtime_error("ActiveMQ: STOMP heartbeat timed out");
		}
	}

	void ApplyBrokerHeartbeat(const std::string& header)
	{
		int serverSend = 0;
		int serverReceive = 0;
		if (!ParseHeartbeatPair(header, serverSend, serverReceive)) {
			return;
		}
		int clientSend = (kProposedHeartbeatMs == 0 || serverReceive == 0)
			? 0
			: std::max(kProposedHeartbeatMs, serverReceive);
		const int brokerSend = (kProposedHeartbeatMs == 0 || serverSend == 0)
			? 0
			: std::max(kProposedHeartbeatMs, serverSend);
		if (clientSend == 0) {
			clientSend = kKeepAliveMs;
		}
		sendIntervalMs.store(clientSend, std::memory_order_release);
		expectIntervalMs.store(brokerSend, std::memory_order_release);
	}

	bool ReadFrame(StompFrame& frame, std::chrono::milliseconds timeout)
	{
		if (!pendingFrames.empty()) {
			frame = std::move(pendingFrames.front());
			pendingFrames.pop_front();
			return true;
		}
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		while (!stopping.load(std::memory_order_acquire)) {
			const StompDecodeResult decoded = DecodeStomp(incoming.data(), incoming.size());
			if (decoded.kind == StompDecodeKind::Error) {
				throw std::runtime_error(decoded.error);
			}
			if (decoded.kind == StompDecodeKind::Heartbeat || decoded.kind == StompDecodeKind::Frame) {
				incoming.erase(
					incoming.begin(),
					incoming.begin() + static_cast<std::ptrdiff_t>(decoded.consumed));
				lastReadMs.store(NowMs(), std::memory_order_release);
				if (decoded.kind == StompDecodeKind::Heartbeat) {
					CheckReceiveTimeout();
					continue;
				}
				frame = decoded.frame;
				return true;
			}

			CheckReceiveTimeout();
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline) {
				return false;
			}
			auto slice = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
			if (slice.count() > 200) {
				slice = std::chrono::milliseconds(200);
			}
			if (slice.count() < 1) {
				slice = std::chrono::milliseconds(1);
			}
			const WaitKind wait = WaitReadable(socket, static_cast<int>(slice.count()));
			if (stopping.load(std::memory_order_acquire)) {
				return false;
			}
			if (wait == WaitKind::Timeout) {
				continue;
			}
			if (wait == WaitKind::Error) {
				throw std::runtime_error(SocketErrorText("ActiveMQ: socket select failed"));
			}

			unsigned char chunk[kReadChunk];
#ifdef _WIN32
			const int bytes = ::recv(socket, reinterpret_cast<char*>(chunk), kReadChunk, 0);
#else
			const ssize_t bytes = ::recv(socket, chunk, kReadChunk, 0);
#endif
			if (bytes == 0) {
				throw std::runtime_error("ActiveMQ: broker closed the connection");
			}
			if (bytes < 0) {
				throw std::runtime_error(SocketErrorText("ActiveMQ: socket read failed"));
			}
			incoming.insert(incoming.end(), chunk, chunk + bytes);
		}
		return false;
	}

	StompFrame ReadUntil(const std::string& command, std::chrono::milliseconds timeout)
	{
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		while (std::chrono::steady_clock::now() < deadline) {
			const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
				deadline - std::chrono::steady_clock::now());
			StompFrame frame;
			if (!ReadFrame(frame, remaining)) {
				break;
			}
			if (frame.command == "ERROR") {
				throw std::runtime_error("ActiveMQ: " + FrameErrorText(frame));
			}
			if (frame.command == command) {
				return frame;
			}
		}
		throw std::runtime_error("ActiveMQ: timed out waiting for STOMP " + command);
	}

	void Connect(const ActivemqClientConfig& config)
	{
		socket = ConnectTcp(config.host, config.port, kConnectTimeoutMs);
		const std::int64_t now = NowMs();
		lastReadMs.store(now, std::memory_order_release);
		lastWriteMs.store(now, std::memory_order_release);
		heartbeat = std::thread([this] { HeartbeatLoop(); });

		try {
			StompFrame connect;
			connect.command = "CONNECT";
			connect.SetHeader("accept-version", "1.2");
			connect.SetHeader("host", config.host);
			connect.SetHeader("login", config.user);
			connect.SetHeader("passcode", config.password);
			connect.SetHeader(
				"heart-beat",
				std::to_string(kProposedHeartbeatMs) + "," + std::to_string(kProposedHeartbeatMs));
			WriteFrame(connect);

			const StompFrame connected = ReadUntil("CONNECTED", std::chrono::milliseconds(kHandshakeTimeoutMs));
			const std::string version = connected.HeaderOrEmpty("version");
			if (version != "1.2") {
				throw std::runtime_error(
					"ActiveMQ: broker STOMP version is '" + version + "', expected 1.2");
			}
			ApplyBrokerHeartbeat(connected.HeaderOrEmpty("heart-beat"));
		}
		catch (...) {
			Close();
			throw;
		}
	}

	void Subscribe(const std::string& destination)
	{
		StompFrame frame;
		frame.command = "SUBSCRIBE";
		frame.SetHeader("id", "graft-0");
		frame.SetHeader("destination", destination);
		frame.SetHeader("ack", "auto");
		frame.SetHeader("subscription-type", "ANYCAST");
		frame.SetHeader("receipt", "graft-sub-0");
		WriteFrame(frame);

		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kHandshakeTimeoutMs);
		while (std::chrono::steady_clock::now() < deadline) {
			const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
				deadline - std::chrono::steady_clock::now());
			StompFrame incomingFrame;
			if (!ReadFrame(incomingFrame, remaining)) {
				break;
			}
			if (incomingFrame.command == "ERROR") {
				throw std::runtime_error("ActiveMQ: " + FrameErrorText(incomingFrame));
			}
			if (incomingFrame.command == "RECEIPT"
				&& incomingFrame.HeaderOrEmpty("receipt-id") == "graft-sub-0") {
				return;
			}
			if (incomingFrame.command == "MESSAGE") {
				pendingFrames.push_back(std::move(incomingFrame));
			}
		}
		throw std::runtime_error("ActiveMQ: timed out waiting for STOMP SUBSCRIBE receipt");
	}

	void SendBytes(
		const std::string& destination,
		const std::vector<std::pair<std::string, std::string>>& extraHeaders,
		const unsigned char* body,
		std::size_t size)
	{
		if (size > 0 && body == nullptr) {
			throw std::invalid_argument("ActiveMQ: null STOMP body");
		}
		if (size > kMaxBodyBytes) {
			throw std::runtime_error("ActiveMQ: STOMP body is too large");
		}
		StompFrame frame;
		frame.command = "SEND";
		frame.SetHeader("destination", destination);
		frame.SetHeader("destination-type", "ANYCAST");
		frame.SetHeader("content-type", "application/octet-stream");
		frame.SetHeader("content-length", std::to_string(size));
		for (const auto& header : extraHeaders) {
			if (!header.second.empty()) {
				frame.SetHeader(header.first, header.second);
			}
		}
		if (size > 0) {
			frame.body.assign(body, body + size);
		}
		WriteFrame(frame);
	}

	void Close()
	{
		std::lock_guard<std::mutex> lock(closeMutex);
		if (closed) {
			return;
		}
		closed = true;
		try {
			if (socket != InvalidSocket) {
				StompFrame disconnect;
				disconnect.command = "DISCONNECT";
				disconnect.SetHeader("receipt", "bye");
				WriteFrame(disconnect);
			}
		}
		catch (...) {
		}
		stopping.store(true, std::memory_order_release);
		ShutdownSocketHandle(socket);
		if (heartbeat.joinable() && heartbeat.get_id() != std::this_thread::get_id()) {
			heartbeat.join();
		}
		CloseSocketHandle(socket);
		socket = InvalidSocket;
	}
};

StompConnection::StompConnection()
	: impl_(std::make_unique<Impl>())
{
}

StompConnection::~StompConnection() = default;

void StompConnection::Connect(const ActivemqClientConfig& config)
{
	impl_->Connect(config);
}

void StompConnection::Subscribe(const std::string& destination)
{
	impl_->Subscribe(destination);
}

void StompConnection::SendBytes(
	const std::string& destination,
	const std::vector<std::pair<std::string, std::string>>& extraHeaders,
	const unsigned char* body,
	std::size_t size)
{
	impl_->SendBytes(destination, extraHeaders, body, size);
}

bool StompConnection::ReadFrame(StompFrame& frame, std::chrono::milliseconds timeout)
{
	return impl_->ReadFrame(frame, timeout);
}

void StompConnection::Close()
{
	impl_->Close();
}

void ActivemqClient::ApplyConfigSource(const std::string& configSource, ActivemqClientConfig& config)
{
	const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
	if (!parsed.has_value()) {
		return;
	}
	const Json* node = FindActivemqNode(parsed.value(), true);
	if (node == nullptr) {
		return;
	}
	ApplyJsonFields(*node, config, false);
}

ActivemqClientConfig ActivemqClient::ParseServerConfig(const std::string& jsonSource)
{
	if (jsonSource.empty()) {
		throw std::runtime_error("ActiveMQ: empty configuration JSON");
	}
	Json parsed;
	try {
		parsed = Json::parse(NormalizeRelaxedJson(jsonSource));
	}
	catch (const std::exception& ex) {
		throw std::runtime_error(std::string("ActiveMQ: configuration JSON is invalid: ") + ex.what());
	}
	ActivemqClientConfig config;
	ApplyJsonFields(parsed, config, true);
	return config;
}

class ActivemqRpcClient::Link
{
public:
	Link(const ActivemqClientConfig& config, Concurrency::PendingReplies& pending)
		: pending_(pending),
		requestDestination_(StompDestination(config.queue)),
		replyQueue_("graft.replies." + NewToken()),
		connection_(std::make_unique<StompConnection>())
	{
		connection_->Connect(config);
		connection_->Subscribe(StompDestination(replyQueue_));
		reader_ = std::thread([this] { Run(); });
	}

	~Link()
	{
		stopping_.store(true, std::memory_order_release);
		if (connection_) {
			connection_->Close();
		}
		if (reader_.joinable()) {
			reader_.join();
		}
	}

	Link(const Link&) = delete;
	Link& operator=(const Link&) = delete;

	bool Broken() const
	{
		return broken_.load(std::memory_order_acquire);
	}

	void Publish(const std::string& correlationId, const unsigned char* payload, std::size_t payloadSize)
	{
		if (Broken()) {
			throw std::runtime_error(BrokenError());
		}
		connection_->SendBytes(
			requestDestination_,
			{
				{ "correlation-id", correlationId },
				{ "reply-to", StompDestination(replyQueue_) },
			},
			payload,
			payloadSize);
	}

private:
	void Run()
	{
		while (!stopping_.load(std::memory_order_acquire) && !Broken()) {
			try {
				StompFrame frame;
				if (!connection_->ReadFrame(frame, std::chrono::milliseconds(200))) {
					continue;
				}
				if (frame.command == "MESSAGE") {
					const std::string correlationId = frame.HeaderOrEmpty("correlation-id");
					if (!correlationId.empty()) {
						pending_.Complete(correlationId, std::move(frame.body));
					}
				}
				else if (frame.command == "ERROR") {
					Fail(FrameErrorText(frame));
					return;
				}
			}
			catch (const std::exception& ex) {
				if (!stopping_.load(std::memory_order_acquire)) {
					Fail(ex.what());
				}
				return;
			}
		}
	}

	void Fail(const std::string& error)
	{
		{
			std::lock_guard<std::mutex> lock(errorMutex_);
			if (brokenError_.empty()) {
				brokenError_ = error;
			}
		}
		broken_.store(true, std::memory_order_release);
		pending_.FailAll(error);
	}

	std::string BrokenError() const
	{
		std::lock_guard<std::mutex> lock(errorMutex_);
		return brokenError_.empty() ? std::string("ActiveMQ: connection is not available") : brokenError_;
	}

	Concurrency::PendingReplies& pending_;
	std::string requestDestination_;
	std::string replyQueue_;
	std::unique_ptr<StompConnection> connection_;
	std::thread reader_;
	std::atomic_bool stopping_{ false };
	std::atomic_bool broken_{ false };
	mutable std::mutex errorMutex_;
	std::string brokenError_;
};

ActivemqRpcClient::ActivemqRpcClient(ActivemqClientConfig config)
	: config_(std::move(config))
{
}

ActivemqRpcClient::~ActivemqRpcClient()
{
	pending_.Close("ActiveMQ client is shutting down");
	std::lock_guard<std::mutex> lock(linkMutex_);
	link_.reset();
}

std::shared_ptr<ActivemqRpcClient::Link> ActivemqRpcClient::CurrentLink()
{
	std::lock_guard<std::mutex> lock(linkMutex_);
	if (!link_ || link_->Broken()) {
		link_.reset();
		link_ = std::make_shared<Link>(config_, pending_);
	}
	return link_;
}

std::vector<unsigned char> ActivemqRpcClient::Call(const unsigned char* payload, std::size_t payloadSize)
{
	if (config_.queue.empty()) {
		throw std::runtime_error("ActiveMQ queue is not configured");
	}
	if (payloadSize > 0 && payload == nullptr) {
		throw std::invalid_argument("ActiveMQ: null payload with non-zero length");
	}

	const std::shared_ptr<Link> link = CurrentLink();
	const std::string correlationId = NewToken();
	auto ticket = pending_.Register(correlationId);
	link->Publish(correlationId, payload, payloadSize);

	const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
	std::vector<unsigned char> response;
	if (!ticket.Wait(std::chrono::milliseconds(timeoutMs), response)) {
		throw std::runtime_error(
			"ActiveMQ RPC timed out after " + std::to_string(timeoutMs)
			+ " ms waiting for correlation id " + correlationId);
	}
	return response;
}
