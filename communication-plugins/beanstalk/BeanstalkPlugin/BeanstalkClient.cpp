#include "BeanstalkClient.h"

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
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace Graftcode::Plugins::Beanstalk;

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

	constexpr std::size_t kMaxTubeName = 200;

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

	std::string Trim(std::string value)
	{
		while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) {
			value.pop_back();
		}
		std::size_t start = 0;
		while (start < value.size() && (value[start] == ' ' || value[start] == '\t')) {
			++start;
		}
		return value.substr(start);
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

	void ValidateTubeName(const std::string& tube)
	{
		if (tube.empty() || tube.size() > kMaxTubeName || tube[0] == '-') {
			throw std::runtime_error("Beanstalk: invalid tube name");
		}
		for (const unsigned char ch : tube) {
			if (ch <= 32 || ch == 127) {
				throw std::runtime_error("Beanstalk: invalid tube name");
			}
		}
	}

	int StatValue(const std::string& yaml, const std::string& key)
	{
		const std::string needle = key + ":";
		const auto pos = yaml.find(needle);
		if (pos == std::string::npos) {
			throw std::runtime_error("Beanstalk: stats-tube missing " + key);
		}
		return std::stoi(Trim(yaml.substr(pos + needle.size())));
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

	bool LooksLikeBeanstalk(const Json& node)
	{
		if (!node.is_object()) {
			return false;
		}
		if (node.contains("tube")) {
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
			&& !node.contains("password")) {
			return true;
		}
		return false;
	}

	const Json* FindBeanstalkNode(const Json& node, bool isRoot)
	{
		if (!node.is_object() && !node.is_array()) {
			return nullptr;
		}
		if (node.is_object()) {
			if (LooksLikeBeanstalk(node)) {
				return &node;
			}
			if (isRoot && !node.contains("configurations")
				&& (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
				return &node;
			}
			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindBeanstalkNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}
		for (const auto& item : node) {
			const Json* found = FindBeanstalkNode(item, false);
			if (found != nullptr) {
				return found;
			}
		}
		return nullptr;
	}

	void ApplyBeanstalkConfig(const Json& node, BeanstalkClientConfig& config)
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

		const auto tubeIt = node.find("tube");
		if (tubeIt != node.end() && tubeIt->is_string()) {
			config.tube = tubeIt->get<std::string>();
		}
		else {
			const auto queueIt = node.find("queue");
			if (queueIt != node.end() && queueIt->is_string()) {
				config.tube = queueIt->get<std::string>();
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
		const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto sequence = tokenCounter.fetch_add(1, std::memory_order_relaxed);
		std::ostringstream oss;
		oss << std::hex << now << sequence;
		return oss.str();
	}

	std::vector<std::string> SplitStatus(const std::string& line)
	{
		std::vector<std::string> parts;
		std::string current;
		for (const char ch : line) {
			if (ch == ' ') {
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
}

struct BeanstalkConnection::SocketState
{
#ifdef _WIN32
	SocketState()
	{
		WSADATA wsaData{};
		if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
			throw std::runtime_error("Beanstalk: WSAStartup failed");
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

std::vector<byte> Graftcode::Plugins::Beanstalk::EncodeJobBody(const JobEnvelope& envelope)
{
	if (envelope.correlationId.empty() || envelope.correlationId.find('\n') != std::string::npos
		|| envelope.correlationId.find('\r') != std::string::npos) {
		throw std::runtime_error("Beanstalk: correlation id must be a single line");
	}
	ValidateTubeName(envelope.replyTube);

	std::vector<byte> body;
	body.reserve(envelope.correlationId.size() + envelope.replyTube.size() + envelope.payload.size() + 2);
	body.insert(body.end(), envelope.correlationId.begin(), envelope.correlationId.end());
	body.push_back(static_cast<byte>('\n'));
	body.insert(body.end(), envelope.replyTube.begin(), envelope.replyTube.end());
	body.push_back(static_cast<byte>('\n'));
	body.insert(body.end(), envelope.payload.begin(), envelope.payload.end());
	return body;
}

JobEnvelope Graftcode::Plugins::Beanstalk::DecodeJobBody(const byte* data, std::size_t size)
{
	if (data == nullptr && size > 0) {
		throw std::runtime_error("Beanstalk: job body is missing");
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
		throw std::runtime_error("Beanstalk: job body is missing the correlation header");
	}

	JobEnvelope envelope;
	envelope.correlationId.assign(bytes, bytes + firstNewline);
	envelope.replyTube.assign(bytes + firstNewline + 1, bytes + secondNewline);
	if (envelope.correlationId.empty() || envelope.replyTube.empty()) {
		throw std::runtime_error("Beanstalk: job body is missing the correlation header");
	}
	const std::size_t payloadOffset = secondNewline + 1;
	if (payloadOffset < size) {
		envelope.payload.assign(data + payloadOffset, data + size);
	}
	return envelope;
}

std::uint32_t Graftcode::Plugins::Beanstalk::TtrSecondsFromTimeout(std::uint32_t rpcTimeoutMs)
{
	if (rpcTimeoutMs == 0) {
		rpcTimeoutMs = 30000;
	}
	const std::uint64_t seconds = (static_cast<std::uint64_t>(rpcTimeoutMs) + 999ull) / 1000ull;
	if (seconds < 1) {
		return 1;
	}
	if (seconds > std::numeric_limits<std::uint32_t>::max()) {
		return std::numeric_limits<std::uint32_t>::max();
	}
	return static_cast<std::uint32_t>(seconds);
}

bool Graftcode::Plugins::Beanstalk::IsPluginName(const std::string& name)
{
	return name == "BeanstalkPlugin" || name == "libBeanstalkPlugin";
}

void Graftcode::Plugins::Beanstalk::ApplyConfigSource(const std::string& configSource, BeanstalkClientConfig& config)
{
	const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
	if (!parsed.has_value()) {
		return;
	}
	const Json* node = FindBeanstalkNode(parsed.value(), true);
	if (node == nullptr) {
		return;
	}
	ApplyBeanstalkConfig(*node, config);
}

BeanstalkConnection::BeanstalkConnection()
	: socket_(std::make_unique<SocketState>())
{
}

BeanstalkConnection::~BeanstalkConnection()
{
	Close();
}

void BeanstalkConnection::Connect(const std::string& host, std::uint16_t port)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	if (host.empty() || port == 0) {
		throw std::runtime_error("Beanstalk: host and port are required");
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
		throw std::runtime_error("Beanstalk: cannot resolve " + host + ":" + portText);
	}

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
			connected = candidate;
			break;
		}
		CloseSocketHandle(candidate);
	}
	freeaddrinfo(results);

	if (connected == kInvalidSocket) {
		throw std::runtime_error("Beanstalk: cannot connect to " + host + ":" + portText);
	}
	socket_->Adopt(connected);
}

void BeanstalkConnection::Close()
{
	socket_->Close();
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	incoming_.clear();
}

void BeanstalkConnection::EnsureOpen()
{
	if (socket_->Handle() == kInvalidSocket) {
		throw std::runtime_error("Beanstalk: connection is closed");
	}
}

void BeanstalkConnection::SendAll(const void* data, std::size_t size)
{
	const auto* bytes = static_cast<const char*>(data);
	std::size_t sentTotal = 0;
	while (sentTotal < size) {
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Beanstalk: connection is closed");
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
			throw std::runtime_error("Beanstalk: socket send failed");
		}
		sentTotal += static_cast<std::size_t>(sent);
	}
}

std::string BeanstalkConnection::ReadLine()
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

		char buffer[4096];
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Beanstalk: connection is closed");
		}
#ifdef _WIN32
		const int received = ::recv(socket, buffer, static_cast<int>(sizeof(buffer)), 0);
#else
		const ssize_t received = ::recv(socket, buffer, sizeof(buffer), 0);
#endif
		if (received <= 0) {
			throw std::runtime_error("Beanstalk: connection closed while reading");
		}
		incoming_.append(buffer, buffer + received);
	}
}

void BeanstalkConnection::ReadExact(void* destination, std::size_t size)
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
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Beanstalk: connection is closed");
		}
		char buffer[4096];
#ifdef _WIN32
		const int received = ::recv(socket, buffer, static_cast<int>(sizeof(buffer)), 0);
#else
		const ssize_t received = ::recv(socket, buffer, sizeof(buffer), 0);
#endif
		if (received <= 0) {
			throw std::runtime_error("Beanstalk: connection closed while reading");
		}
		incoming_.append(buffer, buffer + received);
	}
}

void BeanstalkConnection::DiscardCrlf()
{
	const std::string trailer = ReadLine();
	if (!trailer.empty()) {
		throw std::runtime_error("Beanstalk: expected CRLF after job body");
	}
}

std::vector<byte> BeanstalkConnection::ReadCountedBody(const std::string& statusLine)
{
	const std::vector<std::string> parts = SplitStatus(statusLine);
	if (parts.size() < 2) {
		throw std::runtime_error("Beanstalk: response is missing a byte count: " + statusLine);
	}
	const int bytes = std::stoi(parts.back());
	if (bytes < 0) {
		throw std::runtime_error("Beanstalk: negative body size");
	}
	std::vector<byte> body(static_cast<std::size_t>(bytes));
	if (!body.empty()) {
		ReadExact(body.data(), body.size());
	}
	DiscardCrlf();
	return body;
}

std::string BeanstalkConnection::ExchangeLine(const std::string& command)
{
	EnsureOpen();
	const std::string framed = command + "\r\n";
	SendAll(framed.data(), framed.size());
	return ReadLine();
}

void BeanstalkConnection::Use(const std::string& tube)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	ValidateTubeName(tube);
	const std::string response = ExchangeLine("use " + tube);
	if (response.rfind("USING ", 0) != 0) {
		throw std::runtime_error("Beanstalk: use failed: " + response);
	}
}

std::uint64_t BeanstalkConnection::Put(
	std::uint32_t priority,
	std::uint32_t delaySeconds,
	std::uint32_t ttrSeconds,
	const std::vector<byte>& body)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	if (ttrSeconds == 0) {
		throw std::runtime_error("Beanstalk: TTR must be at least 1 second");
	}
	std::ostringstream header;
	header << "put " << priority << " " << delaySeconds << " " << ttrSeconds << " " << body.size() << "\r\n";
	const std::string headerText = header.str();
	EnsureOpen();
	SendAll(headerText.data(), headerText.size());
	if (!body.empty()) {
		SendAll(body.data(), body.size());
	}
	SendAll("\r\n", 2);
	const std::string response = ReadLine();
	if (response.rfind("INSERTED ", 0) != 0) {
		throw std::runtime_error("Beanstalk: put failed: " + response);
	}
	return std::stoull(SplitStatus(response).at(1));
}

std::uint64_t BeanstalkConnection::PutOnTube(
	const std::string& tube,
	std::uint32_t priority,
	std::uint32_t delaySeconds,
	std::uint32_t ttrSeconds,
	const std::vector<byte>& body)
{
	Use(tube);
	return Put(priority, delaySeconds, ttrSeconds, body);
}

std::uint32_t BeanstalkConnection::Watch(const std::string& tube)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	ValidateTubeName(tube);
	const std::string response = ExchangeLine("watch " + tube);
	if (response.rfind("WATCHING ", 0) != 0) {
		throw std::runtime_error("Beanstalk: watch failed: " + response);
	}
	return static_cast<std::uint32_t>(std::stoul(SplitStatus(response).at(1)));
}

bool BeanstalkConnection::Ignore(const std::string& tube)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	ValidateTubeName(tube);
	const std::string response = ExchangeLine("ignore " + tube);
	if (response == "NOT_IGNORED") {
		return false;
	}
	if (response.rfind("WATCHING ", 0) != 0) {
		throw std::runtime_error("Beanstalk: ignore failed: " + response);
	}
	return true;
}

std::optional<BeanstalkJob> BeanstalkConnection::ReserveWithTimeout(int timeoutSeconds)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	if (timeoutSeconds < 0) {
		throw std::runtime_error("Beanstalk: reserve timeout must be >= 0");
	}
	const std::string response = ExchangeLine("reserve-with-timeout " + std::to_string(timeoutSeconds));
	if (response == "TIMED_OUT" || response == "DEADLINE_SOON") {
		return std::nullopt;
	}
	if (response.rfind("RESERVED ", 0) != 0) {
		throw std::runtime_error("Beanstalk: reserve failed: " + response);
	}
	const std::vector<std::string> parts = SplitStatus(response);
	if (parts.size() < 3) {
		throw std::runtime_error("Beanstalk: malformed RESERVED response");
	}
	BeanstalkJob job;
	job.id = std::stoull(parts[1]);
	const int bytes = std::stoi(parts[2]);
	if (bytes < 0) {
		throw std::runtime_error("Beanstalk: negative job size");
	}
	job.body.resize(static_cast<std::size_t>(bytes));
	if (!job.body.empty()) {
		ReadExact(job.body.data(), job.body.size());
	}
	DiscardCrlf();
	return job;
}

void BeanstalkConnection::Delete(std::uint64_t id)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	const std::string response = ExchangeLine("delete " + std::to_string(id));
	if (response == "DELETED" || response == "NOT_FOUND") {
		return;
	}
	throw std::runtime_error("Beanstalk: delete failed: " + response);
}

void BeanstalkConnection::Release(std::uint64_t id, std::uint32_t priority, std::uint32_t delaySeconds)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	const std::string response = ExchangeLine(
		"release " + std::to_string(id) + " " + std::to_string(priority) + " " + std::to_string(delaySeconds));
	if (response == "RELEASED" || response == "NOT_FOUND" || response == "BURIED") {
		return;
	}
	throw std::runtime_error("Beanstalk: release failed: " + response);
}

TubeJobCounts BeanstalkConnection::StatsTube(const std::string& tube)
{
	std::lock_guard<std::recursive_mutex> lock(commandMutex_);
	ValidateTubeName(tube);
	const std::string response = ExchangeLine("stats-tube " + tube);
	if (response == "NOT_FOUND") {
		return {};
	}
	if (response.rfind("OK ", 0) != 0) {
		throw std::runtime_error("Beanstalk: stats-tube failed: " + response);
	}
	const std::vector<byte> yamlBytes = ReadCountedBody(response);
	const std::string yaml(yamlBytes.begin(), yamlBytes.end());
	TubeJobCounts counts;
	counts.ready = StatValue(yaml, "current-jobs-ready");
	counts.reserved = StatValue(yaml, "current-jobs-reserved");
	counts.delayed = StatValue(yaml, "current-jobs-delayed");
	counts.buried = StatValue(yaml, "current-jobs-buried");
	return counts;
}

BeanstalkRpcClient::BeanstalkRpcClient(BeanstalkClientConfig config)
	: config_(std::move(config)),
	replyTube_("graft.replies." + MakeToken())
{
	if (!config_.name.empty() && !IsPluginName(config_.name)) {
		throw std::runtime_error("Beanstalk: unsupported plugin name \"" + config_.name + "\"");
	}
	ValidateTubeName(replyTube_);
}

BeanstalkRpcClient::~BeanstalkRpcClient()
{
	stopping_.store(true, std::memory_order_release);
	connection_.Close();
	if (reader_.joinable()) {
		reader_.join();
	}
	pending_.Close("Beanstalk client is shutting down");
}

void BeanstalkRpcClient::EnsureStarted()
{
	std::lock_guard<std::mutex> lock(startMutex_);
	if (reader_.joinable()) {
		if (readerAlive_.load(std::memory_order_acquire)) {
			return;
		}
		reader_.join();
	}

	stopping_.store(false, std::memory_order_release);
	connection_.Close();
	connection_.Connect(config_.host, config_.port);
	connection_.Watch(replyTube_);
	if (replyTube_ != "default") {
		connection_.Ignore("default");
	}
	readerAlive_.store(true, std::memory_order_release);
	reader_ = std::thread([this] { ReadLoop(); });
}

void BeanstalkRpcClient::ReadLoop()
{
	try {
		while (!stopping_.load(std::memory_order_acquire)) {
			std::optional<BeanstalkJob> job = connection_.ReserveWithTimeout(0);
			if (!job.has_value()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(pending_.Empty() ? 20 : 2));
				continue;
			}
			try {
				const JobEnvelope envelope = DecodeJobBody(job->body.data(), job->body.size());
				pending_.Complete(envelope.correlationId, envelope.payload);
				connection_.Delete(job->id);
			}
			catch (const std::exception&) {
				try {
					connection_.Delete(job->id);
				}
				catch (const std::exception&) {
				}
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

std::vector<byte> BeanstalkRpcClient::Call(const byte* payload, std::size_t payloadSize)
{
	if (config_.tube.empty()) {
		throw std::runtime_error("Beanstalk tube is not configured");
	}
	if (payloadSize > 0 && payload == nullptr) {
		throw std::invalid_argument("Beanstalk client: null payload with non-zero length");
	}
	ValidateTubeName(config_.tube);

	EnsureStarted();

	const std::string correlationId = MakeToken();
	auto ticket = pending_.Register(correlationId);

	JobEnvelope envelope;
	envelope.correlationId = correlationId;
	envelope.replyTube = replyTube_;
	if (payloadSize > 0) {
		envelope.payload.assign(payload, payload + payloadSize);
	}
	const std::vector<byte> body = EncodeJobBody(envelope);
	const std::uint32_t ttr = TtrSecondsFromTimeout(config_.rpcTimeoutMs);
	connection_.PutOnTube(config_.tube, 0, 0, ttr, body);

	const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
	std::vector<byte> response;
	if (!ticket.Wait(std::chrono::milliseconds(timeoutMs), response)) {
		throw std::runtime_error("Beanstalk RPC timed out after " + std::to_string(timeoutMs)
			+ " ms waiting for correlation id " + correlationId);
	}
	return response;
}
