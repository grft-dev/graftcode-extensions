#include "NatsClient.h"

#ifdef _WIN32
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

#ifdef max
#undef max
#endif
#ifdef min
#undef min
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

using namespace Graftcode::Plugins::Nats;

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

	constexpr int kConnectTimeoutMs = 5000;
	constexpr int kHandshakeTimeoutMs = 5000;
	constexpr std::size_t kDefaultMaxPayload = 1024 * 1024;
	constexpr std::size_t kHardMaxPayload = 64 * 1024 * 1024;
	constexpr std::size_t kMaxControlLine = 8192;
	// headers + no_responders: a PUB with nobody listening comes back as HMSG 503
	// instead of sitting on the inbox until rpcTimeoutMs.
	constexpr char kConnectCommand[] =
		"CONNECT {\"verbose\":false,\"pedantic\":false,\"tls_required\":false,"
		"\"lang\":\"cpp\",\"version\":\"1.0.0\",\"protocol\":1,\"echo\":false,"
		"\"headers\":true,\"no_responders\":true}\r\n";

	std::string Trim(const std::string& value)
	{
		std::size_t begin = 0;
		while (begin < value.size() && (value[begin] == ' ' || value[begin] == '\t')) {
			++begin;
		}
		std::size_t end = value.size();
		while (end > begin && (value[end - 1] == ' ' || value[end - 1] == '\t')) {
			--end;
		}
		return value.substr(begin, end - begin);
	}

	std::string RelaxJson(std::string jsonSource)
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

	std::vector<std::string> SplitWs(const std::string& line)
	{
		std::vector<std::string> parts;
		std::string current;
		for (const char ch : line) {
			if (ch == ' ' || ch == '\t') {
				if (!current.empty()) {
					parts.push_back(current);
					current.clear();
				}
			}
			else {
				current.push_back(ch);
			}
		}
		if (!current.empty()) {
			parts.push_back(current);
		}
		return parts;
	}

	void ValidateSubject(const std::string& subject, bool allowWildcard)
	{
		if (subject.empty() || subject.front() == '.' || subject.back() == '.') {
			throw std::runtime_error("NATS: invalid subject \"" + subject + "\"");
		}
		if (subject.find("..") != std::string::npos) {
			throw std::runtime_error("NATS: invalid subject \"" + subject + "\"");
		}
		for (const unsigned char ch : subject) {
			if (ch <= ' ') {
				throw std::runtime_error("NATS: invalid subject \"" + subject + "\"");
			}
			if (!allowWildcard && (ch == '*' || ch == '>')) {
				throw std::runtime_error("NATS: invalid subject \"" + subject + "\"");
			}
		}
	}

	std::uint64_t ParseSizeToken(const std::string& token, std::size_t maxPayload)
	{
		if (token.empty()) {
			throw std::runtime_error("NATS: missing payload size");
		}
		for (const char ch : token) {
			if (ch < '0' || ch > '9') {
				throw std::runtime_error("NATS: invalid payload size \"" + token + "\"");
			}
		}
		unsigned long long value = 0;
		try {
			value = std::stoull(token);
		}
		catch (const std::exception&) {
			throw std::runtime_error("NATS: invalid payload size \"" + token + "\"");
		}
		if (value > maxPayload) {
			throw std::runtime_error("NATS: payload exceeds max_payload");
		}
		return value;
	}

	std::string LastSocketError(const std::string& prefix)
	{
#ifdef _WIN32
		return prefix + " (WSA error " + std::to_string(WSAGetLastError()) + ")";
#else
		return prefix + " (" + std::string(std::strerror(errno)) + ")";
#endif
	}

	bool IsInterrupted()
	{
#ifdef _WIN32
		return WSAGetLastError() == WSAEINTR;
#else
		return errno == EINTR;
#endif
	}

	void EnsureWinsock()
	{
#ifdef _WIN32
		static bool started = false;
		if (!started) {
			WSADATA wsaData{};
			if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
				throw std::runtime_error("NATS: WSAStartup failed");
			}
			started = true;
		}
#endif
	}

	void SetBlocking(SocketHandle socket, bool blocking)
	{
#ifdef _WIN32
		u_long mode = blocking ? 0UL : 1UL;
		if (ioctlsocket(socket, FIONBIO, &mode) != 0) {
			throw std::runtime_error(LastSocketError("NATS: failed to set socket mode"));
		}
#else
		int flags = ::fcntl(socket, F_GETFL, 0);
		if (flags < 0) {
			throw std::runtime_error(LastSocketError("NATS: failed to read socket flags"));
		}
		if (blocking) {
			flags &= ~O_NONBLOCK;
		}
		else {
			flags |= O_NONBLOCK;
		}
		if (::fcntl(socket, F_SETFL, flags) != 0) {
			throw std::runtime_error(LastSocketError("NATS: failed to set socket mode"));
		}
#endif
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

	bool WaitSocket(SocketHandle socket, bool forWrite, int timeoutMs)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 0));
		for (;;) {
			const auto now = std::chrono::steady_clock::now();
			if (now >= deadline) {
				return false;
			}
			const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
			fd_set set;
			FD_ZERO(&set);
			FD_SET(socket, &set);
			timeval timeout{};
			timeout.tv_sec = static_cast<long>(remaining.count() / 1000);
			timeout.tv_usec = static_cast<long>((remaining.count() % 1000) * 1000);
#ifdef _WIN32
			const int result = ::select(0, forWrite ? nullptr : &set, forWrite ? &set : nullptr, nullptr, &timeout);
#else
			const int result = ::select(
				static_cast<int>(socket) + 1,
				forWrite ? nullptr : &set,
				forWrite ? &set : nullptr,
				nullptr,
				&timeout);
#endif
			if (result > 0) {
				return true;
			}
			if (result == 0) {
				return false;
			}
			if (IsInterrupted()) {
				continue;
			}
			throw std::runtime_error(LastSocketError("NATS: select failed"));
		}
	}

	struct ParsedUrl
	{
		std::string host;
		std::uint16_t port{ 0 };
		bool hasHost{ false };
		bool hasPort{ false };
	};

	std::uint16_t ParsePortToken(const std::string& token)
	{
		if (token.empty()) {
			throw std::runtime_error("NATS: invalid url port");
		}
		for (const char ch : token) {
			if (ch < '0' || ch > '9') {
				throw std::runtime_error("NATS: invalid url port");
			}
		}
		unsigned long value = 0;
		try {
			value = std::stoul(token);
		}
		catch (const std::exception&) {
			throw std::runtime_error("NATS: invalid url port");
		}
		if (value == 0 || value > std::numeric_limits<std::uint16_t>::max()) {
			throw std::runtime_error("NATS: invalid url port");
		}
		return static_cast<std::uint16_t>(value);
	}

	ParsedUrl ParseNatsUrl(const std::string& url)
	{
		std::string rest = Trim(url);
		if (rest.empty()) {
			throw std::runtime_error("NATS: empty url");
		}
		const auto scheme = rest.find("://");
		if (scheme != std::string::npos) {
			const std::string name = rest.substr(0, scheme);
			if (name != "nats") {
				throw std::runtime_error("NATS plugin supports plaintext nats:// only");
			}
			rest = rest.substr(scheme + 3);
		}
		const auto at = rest.rfind('@');
		if (at != std::string::npos) {
			rest = rest.substr(at + 1);
		}
		const auto slash = rest.find('/');
		if (slash != std::string::npos) {
			rest = rest.substr(0, slash);
		}
		if (rest.empty()) {
			throw std::runtime_error("NATS: invalid url \"" + url + "\"");
		}

		ParsedUrl parsed;
		if (rest.front() == '[') {
			const auto end = rest.find(']');
			if (end == std::string::npos) {
				throw std::runtime_error("NATS: invalid url \"" + url + "\"");
			}
			parsed.host = rest.substr(1, end - 1);
			if (parsed.host.empty()) {
				throw std::runtime_error("NATS: invalid url \"" + url + "\"");
			}
			parsed.hasHost = true;
			if (end + 1 < rest.size()) {
				if (rest[end + 1] != ':') {
					throw std::runtime_error("NATS: invalid url \"" + url + "\"");
				}
				parsed.port = ParsePortToken(rest.substr(end + 2));
				parsed.hasPort = true;
			}
			return parsed;
		}

		const auto colon = rest.rfind(':');
		if (colon != std::string::npos) {
			if (rest.find(':') != colon) {
				throw std::runtime_error("NATS: invalid url \"" + url + "\"");
			}
			parsed.host = rest.substr(0, colon);
			parsed.port = ParsePortToken(rest.substr(colon + 1));
			parsed.hasPort = true;
		}
		else {
			parsed.host = rest;
		}
		if (parsed.host.empty()) {
			throw std::runtime_error("NATS: invalid url \"" + url + "\"");
		}
		parsed.hasHost = true;
		return parsed;
	}

	std::optional<Json> ParseJsonConfigSource(const std::string& configSource)
	{
		try {
			return Json::parse(RelaxJson(configSource));
		}
		catch (...) {
		}

		try {
			const std::filesystem::path sourcePath(configSource);
			if (!std::filesystem::exists(sourcePath) || std::filesystem::is_directory(sourcePath)) {
				return std::nullopt;
			}
			std::ifstream file(sourcePath);
			if (!file.good()) {
				return std::nullopt;
			}
			std::stringstream buffer;
			buffer << file.rdbuf();
			return Json::parse(RelaxJson(buffer.str()));
		}
		catch (...) {
			return std::nullopt;
		}
	}

	bool LooksLikeNats(const Json& node, bool isRoot)
	{
		if (!node.is_object()) {
			return false;
		}
		const auto nameIt = node.find("name");
		if (nameIt != node.end() && nameIt->is_string()) {
			return true;
		}
		if (node.contains("subject") || node.contains("url")) {
			return true;
		}
		const bool rabbitLike = node.contains("user") || node.contains("password") || node.contains("vhost");
		if (node.contains("queue") && !rabbitLike) {
			return true;
		}
		if (isRoot && !rabbitLike && (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
			return true;
		}
		return false;
	}

	const Json* FindNatsNode(const Json& node, bool isRoot)
	{
		if (node.is_object()) {
			if (LooksLikeNats(node, isRoot)) {
				return &node;
			}
			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindNatsNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}
		if (node.is_array()) {
			for (const auto& item : node) {
				const Json* found = FindNatsNode(item, false);
				if (found != nullptr) {
					return found;
				}
			}
		}
		return nullptr;
	}

	std::uint16_t ReadPortField(const Json& value)
	{
		if (!value.is_number_integer() && !value.is_number_unsigned()) {
			throw std::runtime_error("NATS: invalid port in configuration");
		}
		const auto parsed = value.get<int64_t>();
		if (parsed <= 0 || parsed > std::numeric_limits<std::uint16_t>::max()) {
			throw std::runtime_error("NATS: invalid port in configuration");
		}
		return static_cast<std::uint16_t>(parsed);
	}

	std::uint32_t ReadTimeoutField(const Json& value)
	{
		if (!value.is_number_integer() && !value.is_number_unsigned()) {
			throw std::runtime_error("NATS: invalid rpcTimeoutMs in configuration");
		}
		const auto parsed = value.get<int64_t>();
		if (parsed <= 0 || parsed > std::numeric_limits<std::uint32_t>::max()) {
			throw std::runtime_error("NATS: invalid rpcTimeoutMs in configuration");
		}
		return static_cast<std::uint32_t>(parsed);
	}

	void ApplyNatsConfig(const Json& root, NatsClientConfig& config)
	{
		const Json* node = FindNatsNode(root, true);
		if (node == nullptr) {
			return;
		}

		const auto nameIt = node->find("name");
		if (nameIt != node->end()) {
			if (!nameIt->is_string()) {
				throw std::runtime_error("NATS: \"name\" must be a string");
			}
			config.name = nameIt->get<std::string>();
		}

		bool hostFromField = false;
		const auto hostIt = node->find("host");
		if (hostIt != node->end()) {
			if (!hostIt->is_string() || hostIt->get<std::string>().empty()) {
				throw std::runtime_error("NATS: invalid host in configuration");
			}
			config.host = hostIt->get<std::string>();
			hostFromField = true;
		}

		bool portFromField = false;
		const auto portIt = node->find("port");
		if (portIt != node->end()) {
			config.port = ReadPortField(*portIt);
			portFromField = true;
		}

		const auto urlIt = node->find("url");
		if (urlIt != node->end()) {
			if (!urlIt->is_string()) {
				throw std::runtime_error("NATS: \"url\" must be a string");
			}
			config.url = urlIt->get<std::string>();
			const ParsedUrl parsed = ParseNatsUrl(config.url);
			if (!hostFromField && parsed.hasHost) {
				config.host = parsed.host;
			}
			if (!portFromField && parsed.hasPort) {
				config.port = parsed.port;
			}
		}

		const auto subjectIt = node->find("subject");
		if (subjectIt != node->end()) {
			if (!subjectIt->is_string() || subjectIt->get<std::string>().empty()) {
				throw std::runtime_error("NATS: invalid subject in configuration");
			}
			config.subject = subjectIt->get<std::string>();
		}
		else {
			const auto queueIt = node->find("queue");
			if (queueIt != node->end()) {
				if (!queueIt->is_string() || queueIt->get<std::string>().empty()) {
					throw std::runtime_error("NATS: invalid subject in configuration");
				}
				config.subject = queueIt->get<std::string>();
			}
		}

		const auto timeoutIt = node->find("rpcTimeoutMs");
		if (timeoutIt != node->end()) {
			config.rpcTimeoutMs = ReadTimeoutField(*timeoutIt);
		}
	}

	void FinalizeConfig(NatsClientConfig& config, const std::string& fallbackHost, unsigned short fallbackPort)
	{
		if (config.host.empty() && !fallbackHost.empty()) {
			config.host = fallbackHost;
		}
		if (config.port == 0 && fallbackPort != 0) {
			config.port = fallbackPort;
		}
		if (config.host.empty()) {
			config.host = "localhost";
		}
		if (config.port == 0) {
			config.port = 4222;
		}
		if (config.subject.empty()) {
			config.subject = "graft.requests";
		}
		if (config.rpcTimeoutMs == 0) {
			config.rpcTimeoutMs = 30000;
		}
		ValidateSubject(config.subject, false);
		if (config.url.empty()) {
			config.url = "nats://" + config.host + ":" + std::to_string(config.port);
		}
	}

	std::string MakeToken()
	{
		static const auto salt = std::random_device{}();
		static std::atomic<std::uint64_t> counter{ 0 };
		const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto sequence = counter.fetch_add(1, std::memory_order_relaxed);
		std::ostringstream oss;
		oss << std::hex << salt << now << sequence;
		return oss.str();
	}

	void ApplyInfoPayload(const std::string& text, std::size_t& maxPayload)
	{
		if (Trim(text).empty()) {
			return;
		}
		try {
			const Json info = Json::parse(text);
			if (!info.is_object() || !info.contains("max_payload")) {
				return;
			}
			const auto& value = info["max_payload"];
			if (!value.is_number_integer() && !value.is_number_unsigned()) {
				return;
			}
			const auto parsed = value.get<int64_t>();
			if (parsed <= 0) {
				return;
			}
			const auto capped = static_cast<std::uint64_t>(parsed) > kHardMaxPayload
				? kHardMaxPayload
				: static_cast<std::size_t>(parsed);
			maxPayload = capped;
		}
		catch (const std::exception&) {
		}
	}
}

bool Graftcode::Plugins::Nats::IsPluginName(const std::string& name)
{
	return name == "NatsPlugin" || name == "libNatsPlugin";
}

NatsClientConfig Graftcode::Plugins::Nats::LoadClientConfig(
	const std::string& fallbackHost,
	unsigned short fallbackPort,
	const std::string& configSource)
{
	NatsClientConfig config;
	if (!configSource.empty()) {
		const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
		if (!parsed.has_value()) {
			throw std::runtime_error("NATS: invalid configuration JSON");
		}
		ApplyNatsConfig(parsed.value(), config);
	}
	FinalizeConfig(config, fallbackHost, fallbackPort);
	if (!config.name.empty() && !IsPluginName(config.name)) {
		throw std::runtime_error("NATS: \"name\" must be NatsPlugin or libNatsPlugin");
	}
	return config;
}

NatsFrame Graftcode::Plugins::Nats::DecodeNats(const byte* data, std::size_t size, std::size_t maxPayload)
{
	NatsFrame frame;
	if (data == nullptr || size == 0) {
		return frame;
	}

	const auto* begin = reinterpret_cast<const char*>(data);
	const auto* end = begin + size;
	const char crlf[] = { '\r', '\n' };
	const auto* split = std::search(begin, end, crlf, crlf + 2);
	if (split == end) {
		if (size > kMaxControlLine) {
			throw std::runtime_error("NATS: control line too long");
		}
		return frame;
	}

	const std::string line(begin, split);
	const std::size_t headerBytes = static_cast<std::size_t>(split - begin) + 2;
	auto control = [&](NatsFrameKind kind) {
		frame.kind = kind;
		frame.consumed = headerBytes;
		return frame;
	};
	if (line == "PING") {
		return control(NatsFrameKind::Ping);
	}
	if (line == "PONG") {
		return control(NatsFrameKind::Pong);
	}
	if (line == "+OK" || line.empty()) {
		return control(NatsFrameKind::Ok);
	}
	if (line.rfind("-ERR", 0) == 0) {
		frame.kind = NatsFrameKind::Err;
		frame.consumed = headerBytes;
		frame.text = Trim(line.size() > 4 ? line.substr(4) : std::string());
		return frame;
	}
	if (line.rfind("INFO", 0) == 0) {
		frame.kind = NatsFrameKind::Info;
		frame.consumed = headerBytes;
		frame.text = Trim(line.size() > 4 ? line.substr(4) : std::string());
		return frame;
	}

	const bool hmsg = line.rfind("HMSG ", 0) == 0;
	const bool msg = line.rfind("MSG ", 0) == 0;
	if (!hmsg && !msg) {
		throw std::runtime_error("NATS: unexpected protocol line");
	}

	const std::vector<std::string> parts = SplitWs(line);
	std::size_t headerLen = 0;
	std::uint64_t totalLen = 0;
	if (msg) {
		if (parts.size() == 4) {
			frame.subject = parts[1];
			frame.sid = parts[2];
			totalLen = ParseSizeToken(parts[3], maxPayload);
		}
		else if (parts.size() == 5) {
			frame.subject = parts[1];
			frame.sid = parts[2];
			frame.replyTo = parts[3];
			totalLen = ParseSizeToken(parts[4], maxPayload);
		}
		else {
			throw std::runtime_error("NATS: malformed MSG");
		}
	}
	else if (parts.size() == 5) {
		frame.subject = parts[1];
		frame.sid = parts[2];
		headerLen = static_cast<std::size_t>(ParseSizeToken(parts[3], maxPayload));
		totalLen = ParseSizeToken(parts[4], maxPayload);
	}
	else if (parts.size() == 6) {
		frame.subject = parts[1];
		frame.sid = parts[2];
		frame.replyTo = parts[3];
		headerLen = static_cast<std::size_t>(ParseSizeToken(parts[4], maxPayload));
		totalLen = ParseSizeToken(parts[5], maxPayload);
	}
	else {
		throw std::runtime_error("NATS: malformed HMSG");
	}
	if (headerLen > totalLen) {
		throw std::runtime_error("NATS: header longer than message");
	}
	if (size < headerBytes + static_cast<std::size_t>(totalLen) + 2) {
		return NatsFrame{};
	}
	const std::size_t bodyEnd = headerBytes + static_cast<std::size_t>(totalLen);
	if (data[bodyEnd] != '\r' || data[bodyEnd + 1] != '\n') {
		throw std::runtime_error("NATS: message is not terminated by CRLF");
	}

	frame.kind = NatsFrameKind::Msg;
	frame.consumed = bodyEnd + 2;
	const std::size_t payloadStart = headerBytes + headerLen;
	frame.payload.assign(data + payloadStart, data + bodyEnd);
	if (headerLen >= 12) {
		const std::string status(reinterpret_cast<const char*>(data + headerBytes), headerLen);
		if (status.rfind("NATS/1.0 503", 0) == 0) {
			frame.noResponders = true;
		}
	}
	return frame;
}

std::string Graftcode::Plugins::Nats::EncodeConnect()
{
	return kConnectCommand;
}

std::string Graftcode::Plugins::Nats::EncodeSub(const std::string& subject, const std::string& queueGroup, int sid)
{
	ValidateSubject(subject, true);
	if (!queueGroup.empty()) {
		for (const unsigned char ch : queueGroup) {
			if (ch <= ' ' || ch == '*' || ch == '>') {
				throw std::runtime_error("NATS: invalid queue group");
			}
		}
	}
	if (sid <= 0) {
		throw std::runtime_error("NATS: invalid subscription id");
	}
	std::string line = "SUB " + subject;
	if (!queueGroup.empty()) {
		line += " " + queueGroup;
	}
	line += " " + std::to_string(sid) + "\r\n";
	return line;
}

std::vector<byte> Graftcode::Plugins::Nats::EncodePub(
	const std::string& subject,
	const std::string& replyTo,
	const byte* data,
	std::size_t size)
{
	ValidateSubject(subject, false);
	if (!replyTo.empty()) {
		ValidateSubject(replyTo, false);
	}
	if (size > 0 && data == nullptr) {
		throw std::invalid_argument("NATS: null payload with non-zero length");
	}
	std::string header = "PUB " + subject;
	if (!replyTo.empty()) {
		header += " " + replyTo;
	}
	header += " " + std::to_string(size) + "\r\n";
	std::vector<byte> bytes;
	bytes.reserve(header.size() + size + 2);
	bytes.insert(bytes.end(), header.begin(), header.end());
	if (size > 0) {
		bytes.insert(bytes.end(), data, data + size);
	}
	bytes.push_back('\r');
	bytes.push_back('\n');
	return bytes;
}

struct NatsConnection::SocketState
{
	std::mutex mutex;
	SocketHandle socket{ kInvalidSocket };
};

NatsConnection::NatsConnection()
	: socket_(std::make_unique<SocketState>())
{
}

NatsConnection::~NatsConnection()
{
	Close();
}

void NatsConnection::FailIfClosed(const std::string& what) const
{
	std::lock_guard<std::mutex> lock(socket_->mutex);
	if (socket_->socket == kInvalidSocket) {
		throw std::runtime_error(what);
	}
}

void NatsConnection::SendAll(const void* data, std::size_t size)
{
	std::lock_guard<std::mutex> writeLock(writeMutex_);
	const auto* bytes = static_cast<const char*>(data);
	std::size_t sentTotal = 0;
	while (sentTotal < size) {
		SocketHandle socket = kInvalidSocket;
		{
			std::lock_guard<std::mutex> lock(socket_->mutex);
			socket = socket_->socket;
		}
		if (socket == kInvalidSocket) {
			throw std::runtime_error("NATS: connection closed");
		}
#ifdef _WIN32
		const int flags = 0;
#else
#ifdef MSG_NOSIGNAL
		const int flags = MSG_NOSIGNAL;
#else
		const int flags = 0;
#endif
#endif
#ifdef _WIN32
		const int sent = ::send(socket, bytes + sentTotal, static_cast<int>(size - sentTotal), flags);
#else
		const ssize_t sent = ::send(socket, bytes + sentTotal, size - sentTotal, flags);
#endif
		if (sent > 0) {
			sentTotal += static_cast<std::size_t>(sent);
			continue;
		}
		if (sent < 0 && IsInterrupted()) {
			continue;
		}
		throw std::runtime_error(LastSocketError("NATS: socket send failed"));
	}
}

void NatsConnection::Open(const std::string& host, std::uint16_t port)
{
	Close();
	incoming_.clear();
	maxPayload_ = kDefaultMaxPayload;
	nextSid_ = 1;
	if (host.empty() || port == 0) {
		throw std::runtime_error("NATS: host and port are required");
	}

	EnsureWinsock();
	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;
	addrinfo* results = nullptr;
	const std::string portText = std::to_string(port);
	const int gai = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
	if (gai != 0 || results == nullptr) {
		throw std::runtime_error("NATS: cannot resolve " + host + ":" + portText);
	}

	SocketHandle connected = kInvalidSocket;
	std::string connectError = "NATS: cannot connect to " + host + ":" + portText;
	for (addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
		SocketHandle socket = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if (socket == kInvalidSocket) {
			continue;
		}
		const int nodelay = 1;
		::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
#ifndef _WIN32
#ifndef MSG_NOSIGNAL
		const int noSigPipe = 1;
		::setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif
#endif
		try {
			SetBlocking(socket, false);
			const int connectResult = ::connect(socket, ai->ai_addr, static_cast<int>(ai->ai_addrlen));
			if (connectResult != 0) {
#ifdef _WIN32
				const int err = WSAGetLastError();
				const bool pending = err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEINVAL;
#else
				const bool pending = errno == EINPROGRESS || errno == EINTR;
#endif
				if (!pending) {
					throw std::runtime_error(LastSocketError("NATS: connect failed"));
				}
				if (!WaitSocket(socket, true, kConnectTimeoutMs)) {
					throw std::runtime_error("NATS: timed out connecting to " + host + ":" + portText);
				}
				int soError = 0;
#ifdef _WIN32
				int soLen = sizeof(soError);
				if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &soLen) != 0 || soError != 0) {
					throw std::runtime_error("NATS: connect failed to " + host + ":" + portText);
				}
#else
				socklen_t soLen = sizeof(soError);
				if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, &soError, &soLen) != 0 || soError != 0) {
					throw std::runtime_error("NATS: connect failed to " + host + ":" + portText);
				}
#endif
			}
			SetBlocking(socket, true);
			connected = socket;
			break;
		}
		catch (const std::exception& ex) {
			connectError = ex.what();
			CloseSocketHandle(socket);
		}
	}
	freeaddrinfo(results);
	if (connected == kInvalidSocket) {
		throw std::runtime_error(connectError);
	}
	{
		std::lock_guard<std::mutex> lock(socket_->mutex);
		socket_->socket = connected;
	}

	try {
		bool sentConnect = false;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kHandshakeTimeoutMs);
		while (std::chrono::steady_clock::now() < deadline) {
			const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
				deadline - std::chrono::steady_clock::now());
			const int waitMs = static_cast<int>(std::max<std::chrono::milliseconds::rep>(remaining.count(), 1));
			const std::optional<NatsFrame> frame = Read(waitMs);
			if (!frame.has_value()) {
				break;
			}
			if (frame->kind == NatsFrameKind::Info) {
				ApplyInfoPayload(frame->text, maxPayload_);
				if (!sentConnect) {
					const std::string connect = EncodeConnect();
					SendAll(connect.data(), connect.size());
					const char ping[] = "PING\r\n";
					SendAll(ping, sizeof(ping) - 1);
					sentConnect = true;
				}
			}
			else if (frame->kind == NatsFrameKind::Err) {
				throw std::runtime_error("NATS: " + frame->text);
			}
			else if (frame->kind == NatsFrameKind::Ping) {
				SendPong();
			}
			else if (frame->kind == NatsFrameKind::Pong && sentConnect) {
				return;
			}
		}
		throw std::runtime_error("NATS: timed out during CONNECT handshake with " + host + ":" + portText);
	}
	catch (...) {
		Close();
		throw;
	}
}

void NatsConnection::Subscribe(const std::string& subject, const std::string& queueGroup)
{
	FailIfClosed("NATS: connection closed");
	const std::string line = EncodeSub(subject, queueGroup, nextSid_++);
	SendAll(line.data(), line.size());
}

void NatsConnection::Publish(const std::string& subject, const std::string& replyTo, const byte* data, std::size_t size)
{
	FailIfClosed("NATS: connection closed");
	const std::vector<byte> bytes = EncodePub(subject, replyTo, data, size);
	SendAll(bytes.data(), bytes.size());
}

void NatsConnection::SendPong()
{
	const char pong[] = "PONG\r\n";
	SendAll(pong, sizeof(pong) - 1);
}

void NatsConnection::Flush(int timeoutMs)
{
	const char ping[] = "PING\r\n";
	SendAll(ping, sizeof(ping) - 1);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 0));
	while (std::chrono::steady_clock::now() < deadline) {
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
			deadline - std::chrono::steady_clock::now());
		const int waitMs = static_cast<int>(std::max<std::chrono::milliseconds::rep>(remaining.count(), 1));
		const std::optional<NatsFrame> frame = Read(waitMs);
		if (!frame.has_value()) {
			break;
		}
		if (frame->kind == NatsFrameKind::Pong) {
			return;
		}
		if (frame->kind == NatsFrameKind::Ping) {
			SendPong();
		}
		else if (frame->kind == NatsFrameKind::Err) {
			throw std::runtime_error("NATS: " + frame->text);
		}
	}
	throw std::runtime_error("NATS: timed out flushing subscription");
}

std::optional<NatsFrame> NatsConnection::Read(int timeoutMs)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(timeoutMs, 0));
	for (;;) {
		if (!incoming_.empty()) {
			const NatsFrame frame = DecodeNats(
				reinterpret_cast<const byte*>(incoming_.data()),
				incoming_.size(),
				maxPayload_);
			if (frame.kind != NatsFrameKind::NeedMore) {
				incoming_.erase(0, frame.consumed);
				return frame;
			}
		}

		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) {
			return std::nullopt;
		}
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
		SocketHandle socket = kInvalidSocket;
		{
			std::lock_guard<std::mutex> lock(socket_->mutex);
			socket = socket_->socket;
		}
		if (socket == kInvalidSocket) {
			throw std::runtime_error("NATS: connection closed");
		}
		if (!WaitSocket(socket, false, static_cast<int>(std::max<std::chrono::milliseconds::rep>(remaining.count(), 1)))) {
			return std::nullopt;
		}

		char buffer[64 * 1024];
#ifdef _WIN32
		const int received = ::recv(socket, buffer, static_cast<int>(sizeof(buffer)), 0);
#else
		const ssize_t received = ::recv(socket, buffer, sizeof(buffer), 0);
#endif
		if (received == 0) {
			throw std::runtime_error("NATS: connection closed");
		}
		if (received < 0) {
			if (IsInterrupted()) {
				continue;
			}
			throw std::runtime_error(LastSocketError("NATS: socket read failed"));
		}
		incoming_.append(buffer, buffer + received);
		if (incoming_.size() > maxPayload_ + kMaxControlLine) {
			throw std::runtime_error("NATS: incoming buffer exceeds max_payload");
		}
	}
}

void NatsConnection::Close()
{
	SocketHandle socket = kInvalidSocket;
	{
		std::lock_guard<std::mutex> lock(socket_->mutex);
		socket = socket_->socket;
		socket_->socket = kInvalidSocket;
	}
	CloseSocketHandle(socket);
}

NatsRpcClient::NatsRpcClient(std::string fallbackHost, unsigned short fallbackPort, std::string configSource)
	: config_(LoadClientConfig(fallbackHost, fallbackPort, configSource)),
	inbox_("_INBOX." + MakeToken())
{
}

NatsRpcClient::~NatsRpcClient()
{
	stopping_.store(true, std::memory_order_release);
	connection_.Close();
	if (reader_.joinable()) {
		reader_.join();
	}
	pending_.Close("NATS client is shutting down");
}

void NatsRpcClient::EnsureStarted()
{
	std::lock_guard<std::mutex> lock(startMutex_);
	if (reader_.joinable()) {
		if (readerAlive_.load(std::memory_order_acquire)) {
			return;
		}
		reader_.join();
	}

	stopping_.store(false, std::memory_order_release);
	connection_.Open(config_.host, config_.port);
	// One subscription receives every _INBOX.<instance>.<id> reply on this connection.
	connection_.Subscribe(inbox_ + ".*", "");
	// SUB and the following PUB share this socket, but a flush makes the broker
	// apply the subscription before Call publishes the first request.
	connection_.Flush(kHandshakeTimeoutMs);
	readerAlive_.store(true, std::memory_order_release);
	reader_ = std::thread([this] { ReadLoop(); });
}

void NatsRpcClient::ReadLoop()
{
	try {
		while (!stopping_.load(std::memory_order_acquire)) {
			const std::optional<NatsFrame> frame = connection_.Read(200);
			if (!frame.has_value()) {
				continue;
			}
			if (frame->kind == NatsFrameKind::Ping) {
				connection_.SendPong();
			}
			else if (frame->kind == NatsFrameKind::Msg) {
				if (frame->noResponders) {
					pending_.Fail(frame->subject, "NATS: no responders");
				}
				else {
					pending_.Complete(frame->subject, frame->payload);
				}
			}
			else if (frame->kind == NatsFrameKind::Err) {
				throw std::runtime_error("NATS: " + frame->text);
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

std::vector<byte> NatsRpcClient::Call(const byte* payload, std::size_t payloadSize)
{
	if (payload == nullptr || payloadSize == 0) {
		throw std::runtime_error("invalid NATS payload");
	}
	EnsureStarted();

	const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	std::string lastReplyTo;
	while (std::chrono::steady_clock::now() < deadline) {
		const std::string replyTo = inbox_ + "." + MakeToken();
		lastReplyTo = replyTo;
		auto ticket = pending_.Register(replyTo);
		connection_.Publish(config_.subject, replyTo, payload, payloadSize);

		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
			deadline - std::chrono::steady_clock::now());
		if (remaining.count() <= 0) {
			break;
		}
		std::vector<byte> response;
		try {
			if (ticket.Wait(remaining, response)) {
				return response;
			}
			break;
		}
		catch (const std::runtime_error& ex) {
			// Nobody was listening. The PUB is already gone; try again until the deadline
			// so a gateway that subscribes a moment later still answers this call.
			if (std::string(ex.what()).find("no responders") == std::string::npos) {
				throw;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}
	throw std::runtime_error(
		"NATS RPC timed out after " + std::to_string(timeoutMs) + " ms waiting for " + lastReplyTo);
}
