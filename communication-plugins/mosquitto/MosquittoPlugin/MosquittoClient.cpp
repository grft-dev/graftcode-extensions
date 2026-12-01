#include "MosquittoClient.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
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
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

using namespace Graftcode::Plugins::Mosquitto;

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

	[[noreturn]] void Fail(const std::string& message)
	{
		throw std::runtime_error(message);
	}

	std::string SocketError(const std::string& prefix)
	{
#ifdef _WIN32
		return prefix + " (WSA " + std::to_string(WSAGetLastError()) + ")";
#else
		return prefix + " (" + std::strerror(errno) + ")";
#endif
	}

	std::string HexByte(std::uint8_t value)
	{
		std::ostringstream oss;
		oss << "0x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
			<< static_cast<int>(value);
		return oss.str();
	}

	void CloseSocketHandle(SocketHandle socket)
	{
		if (socket == kInvalidSocket) {
			return;
		}
#ifdef _WIN32
		::shutdown(socket, SD_BOTH);
		closesocket(socket);
#else
		::shutdown(socket, SHUT_RDWR);
		::close(socket);
#endif
	}

	void SetBlocking(SocketHandle socket, bool blocking)
	{
#ifdef _WIN32
		u_long mode = blocking ? 0u : 1u;
		::ioctlsocket(socket, FIONBIO, &mode);
#else
		const int flags = ::fcntl(socket, F_GETFL, 0);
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

	void AppendU16(std::vector<byte>& out, std::uint16_t value)
	{
		out.push_back(static_cast<byte>((value >> 8) & 0xff));
		out.push_back(static_cast<byte>(value & 0xff));
	}

	void AppendU32(std::vector<byte>& out, std::uint32_t value)
	{
		out.push_back(static_cast<byte>((value >> 24) & 0xff));
		out.push_back(static_cast<byte>((value >> 16) & 0xff));
		out.push_back(static_cast<byte>((value >> 8) & 0xff));
		out.push_back(static_cast<byte>(value & 0xff));
	}

	void AppendVarInt(std::vector<byte>& out, std::uint32_t value)
	{
		do {
			byte encoded = static_cast<byte>(value & 0x7fu);
			value >>= 7;
			if (value != 0) {
				encoded = static_cast<byte>(encoded | 0x80u);
			}
			out.push_back(encoded);
		} while (value != 0);
	}

	void AppendMqttString(std::vector<byte>& out, const std::string& value)
	{
		if (value.size() > std::numeric_limits<std::uint16_t>::max()) {
			Fail("Mosquitto: MQTT string is too long");
		}
		if (value.find('\0') != std::string::npos) {
			Fail("Mosquitto: MQTT string contains NUL");
		}
		AppendU16(out, static_cast<std::uint16_t>(value.size()));
		out.insert(out.end(), value.begin(), value.end());
	}

	void AppendBinary(std::vector<byte>& out, const std::vector<byte>& value)
	{
		if (value.size() > std::numeric_limits<std::uint16_t>::max()) {
			Fail("Mosquitto: MQTT binary field is too long");
		}
		AppendU16(out, static_cast<std::uint16_t>(value.size()));
		out.insert(out.end(), value.begin(), value.end());
	}

	void AppendBinary(std::vector<byte>& out, const std::string& value)
	{
		if (value.size() > std::numeric_limits<std::uint16_t>::max()) {
			Fail("Mosquitto: MQTT binary field is too long");
		}
		AppendU16(out, static_cast<std::uint16_t>(value.size()));
		out.insert(out.end(), value.begin(), value.end());
	}

	std::vector<byte> FinishPacket(std::uint8_t header, const std::vector<byte>& body)
	{
		if (body.size() > kMqttMaxPacketBytes) {
			Fail("Mosquitto: packet is too large");
		}
		std::vector<byte> packet;
		packet.reserve(body.size() + 5);
		packet.push_back(static_cast<byte>(header));
		AppendVarInt(packet, static_cast<std::uint32_t>(body.size()));
		packet.insert(packet.end(), body.begin(), body.end());
		return packet;
	}

	class Cursor
	{
	public:
		Cursor(const byte* begin, const byte* end)
			: p_(begin), end_(end)
		{
		}

		bool Empty() const { return p_ >= end_; }
		std::size_t Remaining() const { return static_cast<std::size_t>(end_ - p_); }
		const byte* Position() const { return p_; }

		std::uint8_t Take()
		{
			if (p_ >= end_) {
				Fail("Mosquitto: malformed packet");
			}
			return *p_++;
		}

		std::uint16_t TakeU16()
		{
			const std::uint16_t hi = Take();
			const std::uint16_t lo = Take();
			return static_cast<std::uint16_t>((hi << 8) | lo);
		}

		std::uint32_t TakeU32()
		{
			const std::uint32_t b0 = Take();
			const std::uint32_t b1 = Take();
			const std::uint32_t b2 = Take();
			const std::uint32_t b3 = Take();
			return (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;
		}

		std::uint32_t TakeVarInt()
		{
			std::uint32_t value = 0;
			std::uint32_t multiplier = 1;
			for (int i = 0; i < 4; ++i) {
				const std::uint8_t encoded = Take();
				value += static_cast<std::uint32_t>(encoded & 0x7fu) * multiplier;
				if ((encoded & 0x80u) == 0) {
					return value;
				}
				multiplier *= 128u;
			}
			Fail("Mosquitto: malformed variable byte integer");
		}

		std::string TakeString()
		{
			const std::uint16_t length = TakeU16();
			if (Remaining() < length) {
				Fail("Mosquitto: malformed packet");
			}
			std::string value(reinterpret_cast<const char*>(p_), reinterpret_cast<const char*>(p_) + length);
			p_ += length;
			if (value.find('\0') != std::string::npos) {
				Fail("Mosquitto: MQTT string contains NUL");
			}
			return value;
		}

		std::vector<byte> TakeBinary()
		{
			const std::uint16_t length = TakeU16();
			if (Remaining() < length) {
				Fail("Mosquitto: malformed packet");
			}
			std::vector<byte> value(p_, p_ + length);
			p_ += length;
			return value;
		}

		void Advance(std::size_t count)
		{
			if (Remaining() < count) {
				Fail("Mosquitto: malformed packet");
			}
			p_ += count;
		}

	private:
		const byte* p_;
		const byte* end_;
	};

	MqttProperties ParseProperties(Cursor& cursor)
	{
		const std::uint32_t length = cursor.TakeVarInt();
		if (cursor.Remaining() < length) {
			Fail("Mosquitto: malformed properties");
		}
		Cursor inner(cursor.Position(), cursor.Position() + length);
		cursor.Advance(length);

		MqttProperties properties;
		while (!inner.Empty()) {
			const std::uint32_t id = inner.TakeVarInt();
			switch (id) {
			case 0x01:
			case 0x17:
			case 0x19:
			case 0x24:
			case 0x25:
			case 0x28:
			case 0x29:
			case 0x2A:
				inner.Take();
				break;
			case 0x02:
			case 0x11:
			case 0x18:
			case 0x27: {
				const std::uint32_t value = inner.TakeU32();
				if (id == 0x27) {
					if (value == 0) {
						Fail("Mosquitto: maximum packet size is zero");
					}
					properties.maximumPacketSize = value;
					properties.hasMaximumPacketSize = true;
				}
				break;
			}
			case 0x13:
			case 0x21:
			case 0x22:
			case 0x23: {
				const std::uint16_t value = inner.TakeU16();
				if (id == 0x13) {
					properties.serverKeepAlive = value;
					properties.hasServerKeepAlive = true;
				}
				else if (id == 0x21) {
					if (value == 0) {
						Fail("Mosquitto: receive maximum is zero");
					}
					properties.receiveMaximum = value;
					properties.hasReceiveMaximum = true;
				}
				break;
			}
			case 0x03:
			case 0x08:
			case 0x12:
			case 0x15:
			case 0x1A:
			case 0x1C:
			case 0x1F: {
				std::string value = inner.TakeString();
				if (id == kMqttPropertyResponseTopic) {
					properties.responseTopic = std::move(value);
					properties.hasResponseTopic = true;
				}
				else if (id == 0x12) {
					properties.assignedClientIdentifier = std::move(value);
				}
				else if (id == 0x1F) {
					properties.reasonString = std::move(value);
				}
				break;
			}
			case 0x09:
			case 0x16: {
				std::vector<byte> value = inner.TakeBinary();
				if (id == kMqttPropertyCorrelationData) {
					properties.correlationData = std::move(value);
					properties.hasCorrelationData = true;
				}
				break;
			}
			case 0x0B:
				inner.TakeVarInt();
				break;
			case 0x26:
				inner.TakeString();
				inner.TakeString();
				break;
			default:
				Fail("Mosquitto: unknown property identifier " + std::to_string(id));
			}
		}
		return properties;
	}

	std::atomic<std::uint64_t> tokenCounter{ 0 };

	std::string MakeToken()
	{
		const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
		const auto sequence = tokenCounter.fetch_add(1, std::memory_order_relaxed);
		std::ostringstream oss;
		oss << std::hex << sequence << now;
		return oss.str();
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

	bool LooksLikeMosquitto(const Json& node)
	{
		if (!node.is_object()) {
			return false;
		}
		if (node.contains("requestTopic") || node.contains("replyTopic") || node.contains("replyQueue")) {
			return true;
		}
		const auto nameIt = node.find("name");
		if (nameIt != node.end() && nameIt->is_string() && IsPluginName(nameIt->get<std::string>())) {
			return true;
		}
		return false;
	}

	const Json* FindMosquittoNode(const Json& node, bool isRoot)
	{
		if (!node.is_object() && !node.is_array()) {
			return nullptr;
		}
		if (node.is_object()) {
			if (LooksLikeMosquitto(node)) {
				return &node;
			}
			if (isRoot && !node.contains("configurations")
				&& (node.contains("name") || node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs")
					|| node.contains("queue") || node.contains("username"))) {
				return &node;
			}
			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindMosquittoNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}
		for (const auto& item : node) {
			const Json* found = FindMosquittoNode(item, false);
			if (found != nullptr) {
				return found;
			}
		}
		return nullptr;
	}

	std::string JsonString(const Json& node, const char* key)
	{
		const auto it = node.find(key);
		if (it != node.end() && it->is_string()) {
			return it->get<std::string>();
		}
		return {};
	}

	void ApplyMosquittoConfig(const Json& node, MosquittoClientConfig& config)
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
		const std::string requestTopic = JsonString(node, "requestTopic");
		if (!requestTopic.empty()) {
			config.requestTopic = requestTopic;
		}
		else {
			const std::string queue = JsonString(node, "queue");
			if (!queue.empty()) {
				config.requestTopic = queue;
			}
		}
		const std::string replyTopic = JsonString(node, "replyTopic");
		if (!replyTopic.empty()) {
			config.replyTopic = replyTopic;
		}
		else {
			const std::string replyQueue = JsonString(node, "replyQueue");
			if (!replyQueue.empty()) {
				config.replyTopic = replyQueue;
			}
		}
		if (node.contains("username") && node["username"].is_string()) {
			config.username = node["username"].get<std::string>();
		}
		if (node.contains("password") && node["password"].is_string()) {
			config.password = node["password"].get<std::string>();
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

struct MosquittoConnection::AckSlot
{
	std::mutex mutex;
	std::condition_variable cv;
	bool done{ false };
	bool failed{ false };
	std::uint8_t reason{ 0 };
	std::string error;
};

struct MosquittoConnection::SocketState
{
#ifdef _WIN32
	SocketState()
	{
		WSADATA wsaData{};
		if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
			Fail("Mosquitto: WSAStartup failed");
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
	~SocketState() { Close(); }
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

bool Graftcode::Plugins::Mosquitto::IsPluginName(const std::string& name)
{
	return name == "MosquittoPlugin" || name == "libMosquittoPlugin";
}

void Graftcode::Plugins::Mosquitto::ValidateTopic(const std::string& topic)
{
	if (topic.empty() || topic.size() > std::numeric_limits<std::uint16_t>::max()) {
		Fail("Mosquitto: invalid topic");
	}
	if (topic.find('\0') != std::string::npos || topic.find('+') != std::string::npos || topic.find('#') != std::string::npos) {
		Fail("Mosquitto: invalid topic");
	}
}

std::string Graftcode::Plugins::Mosquitto::MakeClientId(const std::string& prefix)
{
	std::string id = prefix + MakeToken();
	if (id.size() > 128) {
		id.resize(128);
	}
	return id;
}

void Graftcode::Plugins::Mosquitto::ApplyConfigSource(const std::string& configSource, MosquittoClientConfig& config)
{
	const std::optional<Json> parsed = ParseJsonConfigSource(configSource);
	if (!parsed.has_value()) {
		return;
	}
	const Json* node = FindMosquittoNode(*parsed, true);
	if (node == nullptr) {
		return;
	}
	ApplyMosquittoConfig(*node, config);
}

std::optional<std::size_t> Graftcode::Plugins::Mosquitto::MqttFramedSize(const byte* data, std::size_t size)
{
	if (data == nullptr || size < 2) {
		return std::nullopt;
	}
	std::size_t index = 1;
	std::uint32_t value = 0;
	std::uint32_t multiplier = 1;
	for (int i = 0; i < 4; ++i) {
		if (index >= size) {
			return std::nullopt;
		}
		const std::uint8_t encoded = data[index++];
		value += static_cast<std::uint32_t>(encoded & 0x7fu) * multiplier;
		if ((encoded & 0x80u) == 0) {
			if (value > kMqttMaxPacketBytes) {
				Fail("Mosquitto: packet is too large");
			}
			return index + static_cast<std::size_t>(value);
		}
		multiplier *= 128u;
	}
	Fail("Mosquitto: malformed remaining length");
}

MqttIncoming Graftcode::Plugins::Mosquitto::DecodePacket(const byte* data, std::size_t size)
{
	if (data == nullptr || size < 2) {
		Fail("Mosquitto: malformed packet");
	}
	Cursor cursor(data, data + size);
	const std::uint8_t first = cursor.Take();
	const std::uint8_t type = static_cast<std::uint8_t>(first >> 4);
	const std::uint8_t flags = static_cast<std::uint8_t>(first & 0x0fu);
	const std::uint32_t remaining = cursor.TakeVarInt();
	if (cursor.Remaining() != remaining) {
		Fail("Mosquitto: malformed packet");
	}
	Cursor body(cursor.Position(), cursor.Position() + remaining);

	MqttIncoming incoming;
	incoming.flags = flags;
	switch (type) {
	case 1: {
		if (flags != 0) {
			Fail("Mosquitto: malformed CONNECT");
		}
		incoming.type = MqttPacketType::Connect;
		incoming.protocolName = body.TakeString();
		incoming.protocolVersion = body.Take();
		incoming.connectFlags = body.Take();
		incoming.keepAlive = body.TakeU16();
		incoming.properties = ParseProperties(body);
		if ((incoming.connectFlags & 0x01u) != 0) {
			Fail("Mosquitto: malformed CONNECT");
		}
		if ((incoming.connectFlags & 0x40u) != 0 && (incoming.connectFlags & 0x80u) == 0) {
			Fail("Mosquitto: malformed CONNECT");
		}
		incoming.clientId = body.TakeString();
		if ((incoming.connectFlags & 0x04u) != 0) {
			ParseProperties(body);
			body.TakeString();
			body.TakeBinary();
		}
		if ((incoming.connectFlags & 0x80u) != 0) {
			incoming.username = body.TakeString();
		}
		if ((incoming.connectFlags & 0x40u) != 0) {
			incoming.password = body.TakeBinary();
		}
		if (!body.Empty()) {
			Fail("Mosquitto: malformed CONNECT");
		}
		break;
	}
	case 2: {
		if (flags != 0) {
			Fail("Mosquitto: malformed CONNACK");
		}
		incoming.type = MqttPacketType::ConnAck;
		const std::uint8_t ackFlags = body.Take();
		incoming.sessionPresent = (ackFlags & 0x01u) != 0;
		incoming.reasonCode = body.Take();
		incoming.properties = ParseProperties(body);
		if (!body.Empty()) {
			Fail("Mosquitto: malformed CONNACK");
		}
		break;
	}
	case 3: {
		incoming.type = MqttPacketType::Publish;
		incoming.qos = static_cast<std::uint8_t>((flags >> 1) & 0x03u);
		if (incoming.qos == 3) {
			Fail("Mosquitto: malformed PUBLISH");
		}
		incoming.topic = body.TakeString();
		if (incoming.qos > 0) {
			incoming.packetId = body.TakeU16();
		}
		incoming.properties = ParseProperties(body);
		if (!body.Empty()) {
			incoming.payload.assign(body.Position(), body.Position() + body.Remaining());
		}
		break;
	}
	case 4: {
		if (flags != 0 || remaining < 2) {
			Fail("Mosquitto: malformed PUBACK");
		}
		incoming.type = MqttPacketType::PubAck;
		incoming.packetId = body.TakeU16();
		if (body.Empty()) {
			incoming.reasonCode = 0;
		}
		else {
			incoming.reasonCode = body.Take();
			if (!body.Empty()) {
				incoming.properties = ParseProperties(body);
			}
		}
		if (!body.Empty()) {
			Fail("Mosquitto: malformed PUBACK");
		}
		break;
	}
	case 8: {
		if (flags != 0x02u) {
			Fail("Mosquitto: malformed SUBSCRIBE");
		}
		incoming.type = MqttPacketType::Subscribe;
		incoming.packetId = body.TakeU16();
		incoming.properties = ParseProperties(body);
		while (!body.Empty()) {
			incoming.subscriptions.push_back(body.TakeString());
			incoming.subscriptionOptions.push_back(body.Take());
		}
		break;
	}
	case 9: {
		if (flags != 0) {
			Fail("Mosquitto: malformed SUBACK");
		}
		incoming.type = MqttPacketType::SubAck;
		incoming.packetId = body.TakeU16();
		incoming.properties = ParseProperties(body);
		while (!body.Empty()) {
			incoming.subackReasons.push_back(body.Take());
		}
		break;
	}
	case 12: {
		if (flags != 0 || remaining != 0) {
			Fail("Mosquitto: malformed PINGREQ");
		}
		incoming.type = MqttPacketType::PingReq;
		break;
	}
	case 13: {
		if (flags != 0 || remaining != 0) {
			Fail("Mosquitto: malformed PINGRESP");
		}
		incoming.type = MqttPacketType::PingResp;
		break;
	}
	case 14: {
		if (flags != 0) {
			Fail("Mosquitto: malformed DISCONNECT");
		}
		incoming.type = MqttPacketType::Disconnect;
		if (!body.Empty()) {
			incoming.reasonCode = body.Take();
			if (!body.Empty()) {
				incoming.properties = ParseProperties(body);
			}
		}
		if (!body.Empty()) {
			Fail("Mosquitto: malformed DISCONNECT");
		}
		break;
	}
	default:
		Fail("Mosquitto: unsupported packet type " + std::to_string(type));
	}
	return incoming;
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodeConnect(
	const std::string& clientId,
	const std::string& username,
	const std::string& password,
	std::uint16_t keepAliveSeconds)
{
	if (clientId.empty() || clientId.find('\0') != std::string::npos) {
		Fail("Mosquitto: invalid client id");
	}
	std::uint8_t flags = 0x02;
	if (!username.empty()) {
		if (username.find('\0') != std::string::npos) {
			Fail("Mosquitto: invalid username");
		}
		flags = static_cast<std::uint8_t>(flags | 0x80u);
		if (!password.empty()) {
			flags = static_cast<std::uint8_t>(flags | 0x40u);
		}
	}
	else if (!password.empty()) {
		Fail("Mosquitto: password requires username");
	}

	std::vector<byte> properties;
	properties.push_back(0x11);
	AppendU32(properties, 0);
	properties.push_back(0x21);
	AppendU16(properties, 128);

	std::vector<byte> body;
	AppendMqttString(body, "MQTT");
	body.push_back(5);
	body.push_back(flags);
	AppendU16(body, keepAliveSeconds);
	AppendVarInt(body, static_cast<std::uint32_t>(properties.size()));
	body.insert(body.end(), properties.begin(), properties.end());
	AppendMqttString(body, clientId);
	if ((flags & 0x80u) != 0) {
		AppendMqttString(body, username);
	}
	if ((flags & 0x40u) != 0) {
		AppendBinary(body, password);
	}
	return FinishPacket(0x10, body);
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodeSubscribe(const std::string& topic, std::uint16_t packetId)
{
	ValidateTopic(topic);
	std::vector<byte> body;
	AppendU16(body, packetId);
	body.push_back(0);
	AppendMqttString(body, topic);
	body.push_back(0x01);
	return FinishPacket(0x82, body);
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodePublish(const MqttMessage& message, std::uint16_t packetId)
{
	ValidateTopic(message.topic);
	if (!message.responseTopic.empty()) {
		ValidateTopic(message.responseTopic);
	}
	std::vector<byte> properties;
	if (!message.responseTopic.empty()) {
		properties.push_back(kMqttPropertyResponseTopic);
		AppendMqttString(properties, message.responseTopic);
	}
	if (message.includeCorrelation) {
		properties.push_back(kMqttPropertyCorrelationData);
		AppendBinary(properties, message.correlationData);
	}
	std::vector<byte> body;
	AppendMqttString(body, message.topic);
	AppendU16(body, packetId);
	AppendVarInt(body, static_cast<std::uint32_t>(properties.size()));
	body.insert(body.end(), properties.begin(), properties.end());
	body.insert(body.end(), message.payload.begin(), message.payload.end());
	return FinishPacket(0x32, body);
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodePubAck(std::uint16_t packetId, std::uint8_t reasonCode)
{
	std::vector<byte> body;
	AppendU16(body, packetId);
	body.push_back(reasonCode);
	body.push_back(0);
	return FinishPacket(0x40, body);
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodeSubAck(
	std::uint16_t packetId,
	const std::vector<std::uint8_t>& reasons)
{
	std::vector<byte> body;
	AppendU16(body, packetId);
	body.push_back(0);
	body.insert(body.end(), reasons.begin(), reasons.end());
	return FinishPacket(0x90, body);
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodeConnAck(
	std::uint8_t reasonCode,
	const std::vector<byte>& properties)
{
	std::vector<byte> body;
	body.push_back(0);
	body.push_back(reasonCode);
	AppendVarInt(body, static_cast<std::uint32_t>(properties.size()));
	body.insert(body.end(), properties.begin(), properties.end());
	return FinishPacket(0x20, body);
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodePingReq()
{
	return { 0xC0, 0x00 };
}

std::vector<byte> Graftcode::Plugins::Mosquitto::EncodePingResp()
{
	return { 0xD0, 0x00 };
}

MosquittoConnection::MosquittoConnection()
	: socket_(std::make_unique<SocketState>())
{
}

MosquittoConnection::~MosquittoConnection()
{
	Close();
}

void MosquittoConnection::NoteActivity()
{
	lastActivityNs_.store(
		std::chrono::steady_clock::now().time_since_epoch().count(),
		std::memory_order_relaxed);
}

void MosquittoConnection::MaybePing()
{
	if (!handshakeDone_ || keepAliveSeconds_ == 0) {
		return;
	}
	const auto half = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
		std::chrono::seconds(keepAliveSeconds_)).count() / 2;
	const auto last = lastActivityNs_.load(std::memory_order_relaxed);
	const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
	if (last != 0 && now - last < half) {
		return;
	}
	SendAll(EncodePingReq());
}

void MosquittoConnection::TcpConnect(const std::string& host, std::uint16_t port)
{
	if (host.empty() || port == 0) {
		Fail("Mosquitto: host and port are required");
	}
	socket_->Close();
	incoming_.clear();
	handshakeDone_ = false;

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;
	addrinfo* results = nullptr;
	const std::string portText = std::to_string(port);
	const int gaiResult = ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
	if (gaiResult != 0 || results == nullptr) {
		Fail("Mosquitto: cannot resolve " + host + ":" + portText);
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
			int yes = 1;
			::setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&yes), sizeof(yes));
#ifdef _WIN32
			const DWORD sendTimeout = 30000;
			::setsockopt(candidate, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout));
#else
			timeval sendTimeout{};
			sendTimeout.tv_sec = 30;
			::setsockopt(candidate, SOL_SOCKET, SO_SNDTIMEO, &sendTimeout, sizeof(sendTimeout));
#endif
			connected = candidate;
			break;
		}
		CloseSocketHandle(candidate);
	}
	::freeaddrinfo(results);
	if (connected == kInvalidSocket) {
		Fail("Mosquitto: cannot connect to " + host + ":" + portText);
	}
	socket_->Adopt(connected);
	NoteActivity();
}

void MosquittoConnection::SendAll(const std::vector<byte>& bytes)
{
	if (maximumPacketSize_ != 0 && bytes.size() > maximumPacketSize_) {
		Fail("Mosquitto: packet exceeds the broker maximum");
	}
	std::lock_guard<std::mutex> lock(writeMutex_);
	std::size_t sentTotal = 0;
	while (sentTotal < bytes.size()) {
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			Fail("Mosquitto: connection is closed");
		}
		const std::size_t chunk = std::min<std::size_t>(bytes.size() - sentTotal, 1u << 20);
#ifdef _WIN32
		const int sent = ::send(
			socket,
			reinterpret_cast<const char*>(bytes.data() + sentTotal),
			static_cast<int>(chunk),
			0);
#else
		const int flags =
#ifdef MSG_NOSIGNAL
			MSG_NOSIGNAL
#else
			0
#endif
			;
		const ssize_t sent = ::send(socket, reinterpret_cast<const char*>(bytes.data() + sentTotal), chunk, flags);
#endif
		if (sent <= 0) {
			Fail(SocketError("Mosquitto: socket send failed"));
		}
		sentTotal += static_cast<std::size_t>(sent);
	}
	NoteActivity();
}

bool MosquittoConnection::WaitReadable(std::chrono::milliseconds timeout)
{
	const SocketHandle socket = socket_->Handle();
	if (socket == kInvalidSocket) {
		Fail("Mosquitto: connection is closed");
	}
	fd_set readSet;
	FD_ZERO(&readSet);
	FD_SET(socket, &readSet);
	timeval tv{};
	tv.tv_sec = static_cast<long>(timeout.count() / 1000);
	tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
#ifdef _WIN32
	const int selected = ::select(0, &readSet, nullptr, nullptr, &tv);
#else
	const int selected = ::select(static_cast<int>(socket) + 1, &readSet, nullptr, nullptr, &tv);
#endif
	if (selected == 0) {
		return false;
	}
	if (selected < 0) {
#ifdef _WIN32
		if (WSAGetLastError() == WSAEINTR) {
			return false;
		}
#else
		if (errno == EINTR) {
			return false;
		}
#endif
		Fail(SocketError("Mosquitto: socket select failed"));
	}
	return true;
}

void MosquittoConnection::ReadSome()
{
	const SocketHandle socket = socket_->Handle();
	if (socket == kInvalidSocket) {
		Fail("Mosquitto: connection is closed");
	}
	char buffer[8192];
#ifdef _WIN32
	const int received = ::recv(socket, buffer, static_cast<int>(sizeof(buffer)), 0);
#else
	const ssize_t received = ::recv(socket, buffer, sizeof(buffer), 0);
#endif
	if (received == 0) {
		Fail("Mosquitto: connection is closed");
	}
	if (received < 0) {
#ifdef _WIN32
		if (WSAGetLastError() == WSAEINTR) {
			return;
		}
#else
		if (errno == EINTR) {
			return;
		}
#endif
		Fail(SocketError("Mosquitto: socket receive failed"));
	}
	incoming_.insert(incoming_.end(), reinterpret_cast<const byte*>(buffer), reinterpret_cast<const byte*>(buffer) + received);
}

std::optional<MqttIncoming> MosquittoConnection::ReadPacket(std::chrono::milliseconds timeout)
{
	const auto deadline = std::chrono::steady_clock::now() + timeout;
	for (;;) {
		const auto total = MqttFramedSize(incoming_.data(), incoming_.size());
		if (total.has_value() && incoming_.size() >= *total) {
			MqttIncoming packet = DecodePacket(incoming_.data(), *total);
			incoming_.erase(incoming_.begin(), incoming_.begin() + static_cast<std::ptrdiff_t>(*total));
			NoteActivity();
			return packet;
		}
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) {
			MaybePing();
			return std::nullopt;
		}
		auto slice = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
		if (slice.count() > 200) {
			slice = std::chrono::milliseconds(200);
		}
		if (!WaitReadable(slice)) {
			MaybePing();
			continue;
		}
		ReadSome();
	}
}

std::uint16_t MosquittoConnection::AllocatePacketId(bool trackAck, const std::shared_ptr<AckSlot>& slot)
{
	std::lock_guard<std::mutex> lock(ackMutex_);
	for (int attempt = 0; attempt < 65535; ++attempt) {
		std::uint16_t id = nextPacketId_++;
		if (nextPacketId_ == 0) {
			nextPacketId_ = 1;
		}
		if (id == 0) {
			continue;
		}
		if (acks_.find(id) != acks_.end()) {
			continue;
		}
		if (trackAck) {
			acks_.emplace(id, slot);
		}
		return id;
	}
	Fail("Mosquitto: no MQTT packet identifiers are available");
}

void MosquittoConnection::EraseAck(std::uint16_t packetId)
{
	std::lock_guard<std::mutex> lock(ackMutex_);
	acks_.erase(packetId);
}

void MosquittoConnection::AcquireInflight()
{
	std::unique_lock<std::mutex> lock(inflightMutex_);
	inflightCv_.wait(lock, [this] { return closed_ || inflight_ < inflightLimit_; });
	if (closed_) {
		Fail("Mosquitto: connection is closed");
	}
	++inflight_;
}

void MosquittoConnection::ReleaseInflight()
{
	std::lock_guard<std::mutex> lock(inflightMutex_);
	if (inflight_ > 0) {
		--inflight_;
	}
	inflightCv_.notify_one();
}

void MosquittoConnection::ConnectBroker(const MosquittoClientConfig& config, const std::string& clientId)
{
	{
		std::lock_guard<std::mutex> lock(inflightMutex_);
		closed_ = true;
		inflight_ = 0;
		inflightCv_.notify_all();
	}
	socket_->Close();
	FailAllAcks("Mosquitto: connection is closed");
	{
		std::lock_guard<std::mutex> lock(ackMutex_);
		acks_.clear();
		nextPacketId_ = 1;
	}
	incoming_.clear();
	handshakeDone_ = false;
	keepAliveSeconds_ = 60;
	maximumPacketSize_ = 0;
	inflightLimit_ = 16;

	TcpConnect(config.host, config.port);
	SendAll(EncodeConnect(clientId, config.username, config.password, keepAliveSeconds_));
	const auto response = ReadPacket(std::chrono::seconds(10));
	if (!response.has_value() || response->type != MqttPacketType::ConnAck) {
		Fail("Mosquitto: broker did not send CONNACK");
	}
	if (response->reasonCode != 0) {
		std::string message = "Mosquitto: connection refused (" + HexByte(response->reasonCode) + ")";
		if (!response->properties.reasonString.empty()) {
			message += ": " + response->properties.reasonString;
		}
		Fail(message);
	}
	if (response->properties.hasServerKeepAlive) {
		keepAliveSeconds_ = response->properties.serverKeepAlive;
	}
	if (response->properties.hasReceiveMaximum) {
		inflightLimit_ = response->properties.receiveMaximum;
	}
	if (response->properties.hasMaximumPacketSize) {
		maximumPacketSize_ = response->properties.maximumPacketSize;
	}
	handshakeDone_ = true;
	{
		std::lock_guard<std::mutex> lock(inflightMutex_);
		closed_ = false;
		inflightCv_.notify_all();
	}
	NoteActivity();
}

void MosquittoConnection::Subscribe(const std::string& topic)
{
	ValidateTopic(topic);
	const std::uint16_t packetId = AllocatePacketId(false, nullptr);
	SendAll(EncodeSubscribe(topic, packetId));
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (std::chrono::steady_clock::now() < deadline) {
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
			deadline - std::chrono::steady_clock::now());
		const auto packet = ReadPacket(remaining.count() > 0 ? remaining : std::chrono::milliseconds(0));
		if (!packet.has_value()) {
			continue;
		}
		if (packet->type == MqttPacketType::SubAck && packet->packetId == packetId) {
			if (packet->subackReasons.size() != 1) {
				Fail("Mosquitto: subscribe acknowledgement did not match the topic");
			}
			const std::uint8_t reason = packet->subackReasons[0];
			if (reason >= 0x80) {
				Fail("Mosquitto: subscribe was rejected (" + HexByte(reason) + ")");
			}
			if (reason != 0x01 && reason != 0x02) {
				Fail("Mosquitto: broker did not grant QoS 1");
			}
			return;
		}
		if (packet->type == MqttPacketType::Disconnect) {
			Fail("Mosquitto: broker disconnected");
		}
	}
	Fail("Mosquitto: subscribe was not acknowledged");
}

std::uint16_t MosquittoConnection::SendPublish(const MqttMessage& message, bool trackAck)
{
	std::shared_ptr<AckSlot> slot;
	if (trackAck) {
		slot = std::make_shared<AckSlot>();
	}
	const std::uint16_t packetId = AllocatePacketId(trackAck, slot);
	try {
		SendAll(EncodePublish(message, packetId));
	}
	catch (...) {
		if (trackAck) {
			EraseAck(packetId);
		}
		throw;
	}
	return packetId;
}

void MosquittoConnection::WaitForAck(std::uint16_t packetId, std::chrono::milliseconds timeout)
{
	std::shared_ptr<AckSlot> slot;
	{
		std::lock_guard<std::mutex> lock(ackMutex_);
		const auto it = acks_.find(packetId);
		if (it == acks_.end()) {
			Fail("Mosquitto: publish acknowledgement was lost");
		}
		slot = it->second;
	}
	{
		std::unique_lock<std::mutex> lock(slot->mutex);
		if (!slot->cv.wait_for(lock, timeout, [&] { return slot->done; })) {
			lock.unlock();
			EraseAck(packetId);
			Fail("Mosquitto: publish was not acknowledged");
		}
		const bool failed = slot->failed;
		const std::uint8_t reason = slot->reason;
		const std::string error = slot->error;
		lock.unlock();
		EraseAck(packetId);
		if (failed) {
			Fail(error.empty() ? "Mosquitto: publish failed" : error);
		}
		if (reason == 0x10) {
			Fail("Mosquitto: no matching subscribers");
		}
		if (reason >= 0x80) {
			Fail("Mosquitto: broker rejected publish (" + HexByte(reason) + ")");
		}
	}
}

void MosquittoConnection::PublishAndWait(const MqttMessage& message, std::chrono::milliseconds timeout)
{
	AcquireInflight();
	struct Release
	{
		MosquittoConnection& connection;
		~Release() { connection.ReleaseInflight(); }
	} release{ *this };
	const std::uint16_t packetId = SendPublish(message, true);
	WaitForAck(packetId, timeout);
}

void MosquittoConnection::SendPubAck(std::uint16_t packetId)
{
	SendAll(EncodePubAck(packetId, 0));
}

void MosquittoConnection::SendPingResp()
{
	SendAll(EncodePingResp());
}

void MosquittoConnection::CompleteAck(std::uint16_t packetId, std::uint8_t reasonCode)
{
	std::shared_ptr<AckSlot> slot;
	{
		std::lock_guard<std::mutex> lock(ackMutex_);
		const auto it = acks_.find(packetId);
		if (it == acks_.end()) {
			return;
		}
		slot = it->second;
	}
	std::lock_guard<std::mutex> lock(slot->mutex);
	if (slot->done) {
		return;
	}
	slot->done = true;
	slot->reason = reasonCode;
	slot->cv.notify_all();
}

void MosquittoConnection::FailAllAcks(const std::string& error)
{
	std::vector<std::shared_ptr<AckSlot>> slots;
	{
		std::lock_guard<std::mutex> lock(ackMutex_);
		for (auto& entry : acks_) {
			slots.push_back(entry.second);
		}
		acks_.clear();
	}
	for (const auto& slot : slots) {
		std::lock_guard<std::mutex> lock(slot->mutex);
		if (slot->done) {
			continue;
		}
		slot->done = true;
		slot->failed = true;
		slot->error = error;
		slot->cv.notify_all();
	}
}

void MosquittoConnection::Close()
{
	handshakeDone_ = false;
	socket_->Close();
	{
		std::lock_guard<std::mutex> lock(inflightMutex_);
		closed_ = true;
		inflightCv_.notify_all();
	}
	FailAllAcks("Mosquitto: connection is closed");
}

MosquittoRpcClient::MosquittoRpcClient(MosquittoClientConfig config)
	: config_(std::move(config))
{
	if (!config_.name.empty() && !IsPluginName(config_.name)) {
		Fail("Mosquitto: unsupported plugin name \"" + config_.name + "\"");
	}
	ValidateTopic(config_.requestTopic);
	ValidateTopic(config_.replyTopic);
	if (config_.rpcTimeoutMs == 0) {
		config_.rpcTimeoutMs = 30000;
	}
}

MosquittoRpcClient::~MosquittoRpcClient()
{
	stopping_.store(true, std::memory_order_release);
	connection_.Close();
	if (reader_.joinable()) {
		reader_.join();
	}
	pending_.Close("Mosquitto client is shutting down");
}

void MosquittoRpcClient::Connect()
{
	EnsureStarted();
}

void MosquittoRpcClient::EnsureStarted()
{
	std::lock_guard<std::mutex> lock(startMutex_);
	if (reader_.joinable()) {
		if (readerAlive_.load(std::memory_order_acquire)) {
			return;
		}
		reader_.join();
	}
	stopping_.store(false, std::memory_order_release);
	connection_.ConnectBroker(config_, MakeClientId("graftc"));
	connection_.Subscribe(config_.replyTopic);
	readerAlive_.store(true, std::memory_order_release);
	reader_ = std::thread([this] { ReadLoop(); });
}

void MosquittoRpcClient::ReadLoop()
{
	try {
		while (!stopping_.load(std::memory_order_acquire)) {
			const auto packet = connection_.ReadPacket(std::chrono::milliseconds(1000));
			if (!packet.has_value()) {
				continue;
			}
			if (packet->type == MqttPacketType::Publish) {
				if (packet->properties.hasCorrelationData && !packet->properties.correlationData.empty()) {
					const std::string correlation(
						packet->properties.correlationData.begin(),
						packet->properties.correlationData.end());
					pending_.Complete(correlation, packet->payload);
				}
				if (packet->qos > 0) {
					connection_.SendPubAck(packet->packetId);
				}
			}
			else if (packet->type == MqttPacketType::PubAck) {
				connection_.CompleteAck(packet->packetId, packet->reasonCode);
			}
			else if (packet->type == MqttPacketType::PingReq) {
				connection_.SendPingResp();
			}
			else if (packet->type == MqttPacketType::Disconnect) {
				Fail("Mosquitto: broker disconnected");
			}
		}
	}
	catch (const std::exception& ex) {
		if (!stopping_.load(std::memory_order_acquire)) {
			connection_.FailAllAcks(ex.what());
			pending_.FailAll(ex.what());
		}
	}
	catch (...) {
		if (!stopping_.load(std::memory_order_acquire)) {
			connection_.FailAllAcks("Mosquitto: connection failed");
			pending_.FailAll("Mosquitto: connection failed");
		}
	}
	readerAlive_.store(false, std::memory_order_release);
}

std::vector<byte> MosquittoRpcClient::Call(const byte* payload, std::size_t payloadSize)
{
	EnsureStarted();
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config_.rpcTimeoutMs);
	const auto remaining = [&] {
		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline) {
			return std::chrono::milliseconds(0);
		}
		return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
	};

	while (std::chrono::steady_clock::now() < deadline) {
		const std::string correlation = MakeToken();
		auto ticket = pending_.Register(correlation);
		MqttMessage message;
		message.topic = config_.requestTopic;
		if (payloadSize > 0) {
			message.payload.assign(payload, payload + payloadSize);
		}
		message.responseTopic = config_.replyTopic;
		message.includeCorrelation = true;
		message.correlationData.assign(correlation.begin(), correlation.end());
		try {
			connection_.PublishAndWait(message, remaining());
		}
		catch (const std::runtime_error& ex) {
			// The broker accepted the publish and dropped it. Try again until the
			// deadline so a gateway that subscribes a moment later still answers.
			if (std::string(ex.what()).find("no matching subscribers") == std::string::npos) {
				throw;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			continue;
		}

		std::vector<byte> response;
		if (ticket.Wait(remaining(), response)) {
			return response;
		}
		break;
	}
	Fail("Mosquitto: timed out waiting for a reply");
}
