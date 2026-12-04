#include "CrossbarClient.h"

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

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

using namespace Graftcode::Plugins::Crossbar;

namespace {
	using Json = nlohmann::json;

	constexpr int kConnectTimeoutMs = 5000;
	constexpr int kHandshakeTimeoutMs = 5000;
	constexpr int kWriteTimeoutMs = 10000;
	constexpr std::size_t kMaxMessageBytes = 16u * 1024u * 1024u;
	constexpr std::size_t kMaxHandshakeBytes = 16u * 1024u;
	constexpr std::size_t kReadChunk = 64u * 1024u;
	constexpr char kWebSocketGuid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

#ifdef _WIN32
	using SocketHandle = SOCKET;
	constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
	using SocketHandle = int;
	constexpr SocketHandle kInvalidSocket = -1;
#endif

	enum class WaitKind { Ready, Timeout, Error };

	bool IsWouldBlock()
	{
#ifdef _WIN32
		const int err = WSAGetLastError();
		return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEINTR;
#else
		return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS || errno == EINTR;
#endif
	}

	void CloseSocketHandle(SocketHandle socket)
	{
		if (socket == kInvalidSocket) {
			return;
		}
#ifdef _WIN32
		::shutdown(socket, SD_BOTH);
		::closesocket(socket);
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

	WaitKind WaitForSocket(SocketHandle socket, bool write, int timeoutMs)
	{
		if (socket == kInvalidSocket) {
			return WaitKind::Error;
		}
		fd_set set;
		FD_ZERO(&set);
		FD_SET(socket, &set);
		timeval timeout{};
		const int bounded = timeoutMs < 0 ? 0 : timeoutMs;
		timeout.tv_sec = bounded / 1000;
		timeout.tv_usec = (bounded % 1000) * 1000;
#ifdef _WIN32
		const int result = ::select(0, write ? nullptr : &set, write ? &set : nullptr, nullptr, &timeout);
#else
		const int result = ::select(
			static_cast<int>(socket) + 1,
			write ? nullptr : &set,
			write ? &set : nullptr,
			nullptr,
			&timeout);
#endif
		if (result > 0) {
			return WaitKind::Ready;
		}
		if (result == 0) {
			return WaitKind::Timeout;
		}
		return WaitKind::Error;
	}

	bool FinishConnect(SocketHandle socket)
	{
		if (WaitForSocket(socket, true, kConnectTimeoutMs) != WaitKind::Ready) {
			return false;
		}
		int error = 0;
#ifdef _WIN32
		int length = sizeof(error);
		if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error != 0) {
			return false;
		}
#else
		socklen_t length = sizeof(error);
		if (::getsockopt(socket, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0) {
			return false;
		}
#endif
		return true;
	}

	void RandomBytes(unsigned char* destination, std::size_t size)
	{
		std::random_device device;
		for (std::size_t i = 0; i < size; ++i) {
			destination[i] = static_cast<unsigned char>(device());
		}
	}

	std::uint32_t RotateLeft(std::uint32_t value, int bits)
	{
		return (value << bits) | (value >> (32 - bits));
	}

	class Sha1
	{
	public:
		Sha1()
		{
			Reset();
		}

		void Update(const void* data, std::size_t length)
		{
			const auto* bytes = static_cast<const unsigned char*>(data);
			bitCount_ += static_cast<std::uint64_t>(length) * 8ull;
			while (length > 0) {
				const std::size_t take = length < (64 - bufferLen_) ? length : (64 - bufferLen_);
				std::memcpy(buffer_ + bufferLen_, bytes, take);
				bufferLen_ += take;
				bytes += take;
				length -= take;
				if (bufferLen_ == 64) {
					Transform(buffer_);
					bufferLen_ = 0;
				}
			}
		}

		void Final(unsigned char out[20])
		{
			buffer_[bufferLen_++] = 0x80;
			if (bufferLen_ > 56) {
				while (bufferLen_ < 64) {
					buffer_[bufferLen_++] = 0;
				}
				Transform(buffer_);
				bufferLen_ = 0;
			}
			while (bufferLen_ < 56) {
				buffer_[bufferLen_++] = 0;
			}
			for (int shift = 7; shift >= 0; --shift) {
				buffer_[bufferLen_++] = static_cast<unsigned char>((bitCount_ >> (shift * 8)) & 0xffu);
			}
			Transform(buffer_);
			for (int i = 0; i < 5; ++i) {
				out[i * 4] = static_cast<unsigned char>((state_[i] >> 24) & 0xffu);
				out[i * 4 + 1] = static_cast<unsigned char>((state_[i] >> 16) & 0xffu);
				out[i * 4 + 2] = static_cast<unsigned char>((state_[i] >> 8) & 0xffu);
				out[i * 4 + 3] = static_cast<unsigned char>(state_[i] & 0xffu);
			}
		}

	private:
		void Reset()
		{
			state_[0] = 0x67452301u;
			state_[1] = 0xEFCDAB89u;
			state_[2] = 0x98BADCFEu;
			state_[3] = 0x10325476u;
			state_[4] = 0xC3D2E1F0u;
			bitCount_ = 0;
			bufferLen_ = 0;
		}

		void Transform(const unsigned char block[64])
		{
			std::uint32_t words[80];
			for (int i = 0; i < 16; ++i) {
				words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24)
					| (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16)
					| (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8)
					| static_cast<std::uint32_t>(block[i * 4 + 3]);
			}
			for (int i = 16; i < 80; ++i) {
				words[i] = RotateLeft(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
			}

			std::uint32_t a = state_[0];
			std::uint32_t b = state_[1];
			std::uint32_t c = state_[2];
			std::uint32_t d = state_[3];
			std::uint32_t e = state_[4];
			for (int i = 0; i < 80; ++i) {
				std::uint32_t f = 0;
				std::uint32_t k = 0;
				if (i < 20) {
					f = (b & c) | ((~b) & d);
					k = 0x5A827999u;
				}
				else if (i < 40) {
					f = b ^ c ^ d;
					k = 0x6ED9EBA1u;
				}
				else if (i < 60) {
					f = (b & c) | (b & d) | (c & d);
					k = 0x8F1BBCDCu;
				}
				else {
					f = b ^ c ^ d;
					k = 0xCA62C1D6u;
				}
				const std::uint32_t temp = RotateLeft(a, 5) + f + e + k + words[i];
				e = d;
				d = c;
				c = RotateLeft(b, 30);
				b = a;
				a = temp;
			}
			state_[0] += a;
			state_[1] += b;
			state_[2] += c;
			state_[3] += d;
			state_[4] += e;
		}

		std::uint32_t state_[5]{};
		std::uint64_t bitCount_{ 0 };
		unsigned char buffer_[64]{};
		std::size_t bufferLen_{ 0 };
	};

	std::string TrimCopy(std::string value)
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

	std::string LowerCopy(std::string value)
	{
		for (char& character : value) {
			character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
		}
		return value;
	}

	std::string NormalizeRelaxedJson(std::string jsonSource)
	{
		bool inString = false;
		char prev = '\0';
		for (char& character : jsonSource) {
			if (character == '"' && prev != '\\') {
				inString = !inString;
			}
			if (!inString && character == '=') {
				character = ':';
			}
			prev = character;
		}
		return jsonSource;
	}

	bool LooksLikeJson(const std::string& text)
	{
		const auto start = text.find_first_not_of(" \t\r\n");
		return start != std::string::npos && (text[start] == '{' || text[start] == '[');
	}

	std::optional<Json> ParseJsonConfigSource(const std::string& configSource)
	{
		if (configSource.empty()) {
			return std::nullopt;
		}
		if (LooksLikeJson(configSource)) {
			return Json::parse(configSource);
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
		catch (const Json::exception&) {
			throw;
		}
		catch (...) {
			return std::nullopt;
		}
	}

	bool LooksLikeCrossbar(const Json& node)
	{
		if (!node.is_object()) {
			return false;
		}
		if (node.contains("procedure") || node.contains("realm") || node.contains("path")) {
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
			&& !node.contains("brokers")
			&& !node.contains("requestTopic")
			&& !node.contains("requestQueueUrl")) {
			return true;
		}
		return false;
	}

	const Json* FindCrossbarNode(const Json& node, bool isRoot)
	{
		if (node.is_object()) {
			if (LooksLikeCrossbar(node)) {
				return &node;
			}
			if (isRoot && !node.contains("configurations")
				&& (node.contains("host") || node.contains("port") || node.contains("rpcTimeoutMs"))) {
				return &node;
			}
			for (auto it = node.begin(); it != node.end(); ++it) {
				const Json* found = FindCrossbarNode(*it, false);
				if (found != nullptr) {
					return found;
				}
			}
			return nullptr;
		}
		if (node.is_array()) {
			for (const auto& item : node) {
				const Json* found = FindCrossbarNode(item, false);
				if (found != nullptr) {
					return found;
				}
			}
		}
		return nullptr;
	}

	void ReadRequiredString(const Json& node, const char* key, std::string& destination, bool assign)
	{
		const auto it = node.find(key);
		if (it == node.end() || it->is_null()) {
			return;
		}
		if (!it->is_string()) {
			throw std::runtime_error(std::string("Crossbar: \"") + key + "\" must be a string");
		}
		if (assign) {
			destination = it->get<std::string>();
		}
	}

	void ApplyCrossbarConfig(const Json& node, CrossbarClientConfig& config)
	{
		if (!node.is_object()) {
			return;
		}

		ReadRequiredString(node, "name", config.name, true);
		ReadRequiredString(node, "host", config.host, true);
		ReadRequiredString(node, "realm", config.realm, true);

		const auto procedureIt = node.find("procedure");
		if (procedureIt != node.end() && !procedureIt->is_null()) {
			if (!procedureIt->is_string()) {
				throw std::runtime_error("Crossbar: \"procedure\" must be a string");
			}
			config.procedure = procedureIt->get<std::string>();
		}
		else {
			const auto queueIt = node.find("queue");
			if (queueIt != node.end() && !queueIt->is_null()) {
				if (!queueIt->is_string()) {
					throw std::runtime_error("Crossbar: \"queue\" must be a string");
				}
				config.procedure = queueIt->get<std::string>();
			}
		}

		const auto pathIt = node.find("path");
		if (pathIt != node.end() && !pathIt->is_null()) {
			if (!pathIt->is_string()) {
				throw std::runtime_error("Crossbar: \"path\" must be a string");
			}
			config.path = NormalizePath(pathIt->get<std::string>());
		}

		const auto portIt = node.find("port");
		if (portIt != node.end() && !portIt->is_null()) {
			if (!portIt->is_number_integer()) {
				throw std::runtime_error("Crossbar: invalid port in configuration");
			}
			const auto parsedPort = portIt->get<std::int64_t>();
			if (parsedPort <= 0 || parsedPort > std::numeric_limits<std::uint16_t>::max()) {
				throw std::runtime_error("Crossbar: invalid port in configuration");
			}
			config.port = static_cast<std::uint16_t>(parsedPort);
		}

		const auto timeoutIt = node.find("rpcTimeoutMs");
		if (timeoutIt != node.end() && !timeoutIt->is_null()) {
			if (!timeoutIt->is_number_integer()) {
				throw std::runtime_error("Crossbar: invalid rpcTimeoutMs in configuration");
			}
			const auto parsedTimeout = timeoutIt->get<std::int64_t>();
			if (parsedTimeout <= 0 || parsedTimeout > std::numeric_limits<std::uint32_t>::max()) {
				throw std::runtime_error("Crossbar: invalid rpcTimeoutMs in configuration");
			}
			config.rpcTimeoutMs = static_cast<std::uint32_t>(parsedTimeout);
		}
	}

	enum class FrameKind { NeedMore, Control, Data };

	struct Frame
	{
		FrameKind kind{ FrameKind::NeedMore };
		unsigned char opcode{ 0 };
		bool fin{ true };
		std::vector<unsigned char> payload;
	};

	Frame TryConsumeFrame(std::vector<unsigned char>& incoming)
	{
		Frame frame;
		if (incoming.size() < 2) {
			return frame;
		}
		const unsigned char first = incoming[0];
		const unsigned char second = incoming[1];
		if ((first & 0x70) != 0) {
			throw std::runtime_error("Crossbar: websocket extension bits are not supported");
		}
		const bool masked = (second & 0x80) != 0;
		if (masked) {
			throw std::runtime_error("Crossbar: server sent a masked websocket frame");
		}
		std::uint64_t length = second & 0x7fu;
		std::size_t offset = 2;
		if (length == 126) {
			if (incoming.size() < 4) {
				return frame;
			}
			length = (static_cast<std::uint64_t>(incoming[2]) << 8) | incoming[3];
			offset = 4;
		}
		else if (length == 127) {
			if (incoming.size() < 10) {
				return frame;
			}
			length = 0;
			for (int i = 0; i < 8; ++i) {
				length = (length << 8) | incoming[static_cast<std::size_t>(2 + i)];
			}
			offset = 10;
		}

		const unsigned char opcode = first & 0x0fu;
		if ((opcode & 0x08u) != 0 && length > 125) {
			throw std::runtime_error("Crossbar: websocket control frame is too large");
		}
		if (length > kMaxMessageBytes) {
			throw std::runtime_error("Crossbar: websocket message is too large");
		}
		if (incoming.size() < offset + static_cast<std::size_t>(length)) {
			return frame;
		}

		frame.kind = (opcode & 0x08u) != 0 ? FrameKind::Control : FrameKind::Data;
		frame.opcode = opcode;
		frame.fin = (first & 0x80u) != 0;
		frame.payload.assign(
			incoming.begin() + static_cast<std::ptrdiff_t>(offset),
			incoming.begin() + static_cast<std::ptrdiff_t>(offset + static_cast<std::size_t>(length)));
		incoming.erase(incoming.begin(), incoming.begin() + static_cast<std::ptrdiff_t>(offset + static_cast<std::size_t>(length)));
		return frame;
	}

	int RemainingMs(std::chrono::steady_clock::time_point deadline)
	{
		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
			deadline - std::chrono::steady_clock::now());
		if (remaining.count() <= 0) {
			return 0;
		}
		if (remaining.count() > std::numeric_limits<int>::max()) {
			return std::numeric_limits<int>::max();
		}
		return static_cast<int>(remaining.count());
	}
}

struct WampConnection::SocketState
{
#ifdef _WIN32
	SocketState()
	{
		WSADATA wsaData{};
		if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
			throw std::runtime_error("Crossbar: WSAStartup failed");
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
		SocketHandle previous = kInvalidSocket;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			previous = socket_;
			socket_ = socket;
		}
		if (previous != kInvalidSocket) {
			CloseSocketHandle(previous);
		}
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

std::string Graftcode::Plugins::Crossbar::NormalizePath(const std::string& path)
{
	if (path.empty()) {
		return "/ws";
	}
	if (path.front() != '/') {
		return "/" + path;
	}
	return path;
}

std::string Graftcode::Plugins::Crossbar::Base64Encode(const byte* data, std::size_t size)
{
	static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	if (size == 0) {
		return {};
	}
	if (data == nullptr) {
		throw std::invalid_argument("Crossbar: null base64 input");
	}

	std::string encoded;
	encoded.reserve(((size + 2) / 3) * 4);
	std::size_t index = 0;
	while (index + 3 <= size) {
		const unsigned int value = (static_cast<unsigned int>(data[index]) << 16)
			| (static_cast<unsigned int>(data[index + 1]) << 8)
			| static_cast<unsigned int>(data[index + 2]);
		encoded.push_back(kTable[(value >> 18) & 63u]);
		encoded.push_back(kTable[(value >> 12) & 63u]);
		encoded.push_back(kTable[(value >> 6) & 63u]);
		encoded.push_back(kTable[value & 63u]);
		index += 3;
	}
	if (index < size) {
		unsigned int value = static_cast<unsigned int>(data[index]) << 16;
		encoded.push_back(kTable[(value >> 18) & 63u]);
		if (index + 1 < size) {
			value |= static_cast<unsigned int>(data[index + 1]) << 8;
			encoded.push_back(kTable[(value >> 12) & 63u]);
			encoded.push_back(kTable[(value >> 6) & 63u]);
			encoded.push_back('=');
		}
		else {
			encoded.push_back(kTable[(value >> 12) & 63u]);
			encoded.push_back('=');
			encoded.push_back('=');
		}
	}
	return encoded;
}

std::vector<byte> Graftcode::Plugins::Crossbar::Base64Decode(const std::string& text)
{
	auto valueOf = [](char character) -> int {
		if (character >= 'A' && character <= 'Z') return character - 'A';
		if (character >= 'a' && character <= 'z') return character - 'a' + 26;
		if (character >= '0' && character <= '9') return character - '0' + 52;
		if (character == '+') return 62;
		if (character == '/') return 63;
		return -1;
	};

	std::string filtered;
	filtered.reserve(text.size());
	for (const char character : text) {
		if (character == '=' || valueOf(character) >= 0) {
			filtered.push_back(character);
		}
		else if (character == '\r' || character == '\n' || character == ' ' || character == '\t') {
			continue;
		}
		else {
			throw std::runtime_error("Crossbar: invalid base64 payload");
		}
	}
	while (!filtered.empty() && filtered.back() == '=') {
		filtered.pop_back();
	}
	if (filtered.size() % 4 == 1) {
		throw std::runtime_error("Crossbar: invalid base64 payload");
	}

	std::vector<byte> decoded;
	decoded.reserve((filtered.size() / 4) * 3 + 2);
	std::uint32_t accumulator = 0;
	int bits = 0;
	for (const char character : filtered) {
		const int value = valueOf(character);
		if (value < 0) {
			throw std::runtime_error("Crossbar: invalid base64 payload");
		}
		accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			decoded.push_back(static_cast<byte>((accumulator >> bits) & 0xffu));
		}
	}
	return decoded;
}

std::string Graftcode::Plugins::Crossbar::WebSocketAcceptKey(const std::string& secWebSocketKey)
{
	const std::string material = secWebSocketKey + kWebSocketGuid;
	Sha1 sha;
	sha.Update(material.data(), material.size());
	unsigned char digest[20];
	sha.Final(digest);
	return Base64Encode(digest, sizeof(digest));
}

bool Graftcode::Plugins::Crossbar::IsPluginName(const std::string& name)
{
	return name == "CrossbarPlugin" || name == "libCrossbarPlugin";
}

void Graftcode::Plugins::Crossbar::ApplyConfigSource(const std::string& configSource, CrossbarClientConfig& config)
{
	const std::string source = LooksLikeJson(configSource) ? NormalizeRelaxedJson(configSource) : configSource;
	const std::optional<Json> parsed = ParseJsonConfigSource(source);
	if (!parsed.has_value()) {
		return;
	}
	const Json* node = FindCrossbarNode(parsed.value(), true);
	if (node == nullptr) {
		return;
	}
	ApplyCrossbarConfig(*node, config);
}

WampConnection::WampConnection()
	: socket_(std::make_unique<SocketState>())
{
}

WampConnection::~WampConnection()
{
	Close();
}

void WampConnection::Close()
{
	socket_->Close();
}

void WampConnection::SendFrame(unsigned char opcode, const unsigned char* data, std::size_t size)
{
	if (size > kMaxMessageBytes) {
		throw std::runtime_error("Crossbar: websocket message is too large");
	}
	std::vector<unsigned char> frame;
	frame.reserve(size + 14);
	frame.push_back(static_cast<unsigned char>(0x80u | opcode));
	if (size <= 125) {
		frame.push_back(static_cast<unsigned char>(0x80u | size));
	}
	else if (size <= 65535) {
		frame.push_back(static_cast<unsigned char>(0x80u | 126u));
		frame.push_back(static_cast<unsigned char>((size >> 8) & 0xffu));
		frame.push_back(static_cast<unsigned char>(size & 0xffu));
	}
	else {
		frame.push_back(static_cast<unsigned char>(0x80u | 127u));
		for (int shift = 7; shift >= 0; --shift) {
			frame.push_back(static_cast<unsigned char>((static_cast<std::uint64_t>(size) >> (shift * 8)) & 0xffu));
		}
	}

	unsigned char mask[4];
	RandomBytes(mask, sizeof(mask));
	frame.insert(frame.end(), mask, mask + 4);
	for (std::size_t i = 0; i < size; ++i) {
		const unsigned char value = data == nullptr ? 0 : data[i];
		frame.push_back(static_cast<unsigned char>(value ^ mask[i % 4]));
	}

	std::lock_guard<std::mutex> lock(sendMutex_);
	std::size_t sentTotal = 0;
	while (sentTotal < frame.size()) {
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Crossbar: connection is closed");
		}
#ifdef _WIN32
		const int sent = ::send(socket, reinterpret_cast<const char*>(frame.data() + sentTotal), static_cast<int>(frame.size() - sentTotal), 0);
#else
		const int flags =
#ifdef MSG_NOSIGNAL
			MSG_NOSIGNAL
#else
			0
#endif
			;
		const ssize_t sent = ::send(socket, frame.data() + sentTotal, frame.size() - sentTotal, flags);
#endif
		if (sent > 0) {
			sentTotal += static_cast<std::size_t>(sent);
			continue;
		}
		if (sent < 0 && IsWouldBlock()) {
			if (WaitForSocket(socket, true, kWriteTimeoutMs) != WaitKind::Ready) {
				throw std::runtime_error("Crossbar: websocket send timed out");
			}
			continue;
		}
		throw std::runtime_error("Crossbar: websocket send failed");
	}
}

void WampConnection::SendText(const std::string& text)
{
	SendFrame(0x1, reinterpret_cast<const unsigned char*>(text.data()), text.size());
}

void WampConnection::Connect(const std::string& host, std::uint16_t port, const std::string& path)
{
	if (host.empty() || port == 0) {
		throw std::runtime_error("Crossbar: host and port are required");
	}
	const std::string requestPath = NormalizePath(path);

	socket_->Close();
	incoming_.clear();
	fragment_.clear();
	fragmentOpcode_ = -1;

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;

	addrinfo* results = nullptr;
	const std::string portText = std::to_string(port);
	const int gaiResult = getaddrinfo(host.c_str(), portText.c_str(), &hints, &results);
	if (gaiResult != 0 || results == nullptr) {
		throw std::runtime_error("Crossbar: cannot resolve " + host + ":" + portText);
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
		if (!established && IsWouldBlock()) {
			established = FinishConnect(candidate);
		}
		if (established) {
			int noDelay = 1;
			::setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&noDelay), sizeof(noDelay));
			connected = candidate;
			break;
		}
		CloseSocketHandle(candidate);
	}
	freeaddrinfo(results);

	if (connected == kInvalidSocket) {
		throw std::runtime_error("Crossbar: cannot connect to " + host + ":" + portText);
	}
	socket_->Adopt(connected);

	unsigned char keyBytes[16];
	RandomBytes(keyBytes, sizeof(keyBytes));
	const std::string key = Base64Encode(keyBytes, sizeof(keyBytes));
	std::string hostHeader = host;
	if (host.find(':') != std::string::npos && host.front() != '[') {
		hostHeader = "[" + host + "]";
	}
	hostHeader += ":" + portText;

	const std::string request =
		"GET " + requestPath + " HTTP/1.1\r\n"
		"Host: " + hostHeader + "\r\n"
		"Upgrade: websocket\r\n"
		"Connection: Upgrade\r\n"
		"Sec-WebSocket-Key: " + key + "\r\n"
		"Sec-WebSocket-Version: 13\r\n"
		"Sec-WebSocket-Protocol: wamp.2.json\r\n"
		"\r\n";

	{
		std::lock_guard<std::mutex> lock(sendMutex_);
		std::size_t sentTotal = 0;
		while (sentTotal < request.size()) {
			const SocketHandle socket = socket_->Handle();
			if (socket == kInvalidSocket) {
				throw std::runtime_error("Crossbar: connection is closed");
			}
#ifdef _WIN32
			const int sent = ::send(socket, request.data() + sentTotal, static_cast<int>(request.size() - sentTotal), 0);
#else
			const ssize_t sent = ::send(socket, request.data() + sentTotal, request.size() - sentTotal, 0);
#endif
			if (sent > 0) {
				sentTotal += static_cast<std::size_t>(sent);
				continue;
			}
			if (sent < 0 && IsWouldBlock()) {
				if (WaitForSocket(socket, true, kWriteTimeoutMs) != WaitKind::Ready) {
					throw std::runtime_error("Crossbar: websocket handshake send timed out");
				}
				continue;
			}
			throw std::runtime_error("Crossbar: websocket handshake send failed");
		}
	}

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kHandshakeTimeoutMs);
	const std::string marker = "\r\n\r\n";
	std::size_t headerEnd = std::string::npos;
	while (headerEnd == std::string::npos) {
		if (!incoming_.empty()) {
			const std::string view(reinterpret_cast<const char*>(incoming_.data()), incoming_.size());
			headerEnd = view.find(marker);
			if (headerEnd != std::string::npos) {
				break;
			}
		}
		if (incoming_.size() > kMaxHandshakeBytes) {
			throw std::runtime_error("Crossbar: websocket handshake is too large");
		}
		const int remaining = RemainingMs(deadline);
		if (remaining <= 0) {
			throw std::runtime_error("Crossbar: websocket handshake timed out");
		}
		const SocketHandle socket = socket_->Handle();
		if (WaitForSocket(socket, false, remaining) != WaitKind::Ready) {
			throw std::runtime_error("Crossbar: websocket handshake timed out");
		}
		unsigned char chunk[4096];
#ifdef _WIN32
		const int received = ::recv(socket, reinterpret_cast<char*>(chunk), static_cast<int>(sizeof(chunk)), 0);
#else
		const ssize_t received = ::recv(socket, chunk, sizeof(chunk), 0);
#endif
		if (received == 0 || (received < 0 && !IsWouldBlock())) {
			throw std::runtime_error("Crossbar: websocket handshake failed");
		}
		if (received > 0) {
			incoming_.insert(incoming_.end(), chunk, chunk + received);
		}
	}

	const std::string header(reinterpret_cast<const char*>(incoming_.data()), headerEnd);
	incoming_.erase(incoming_.begin(), incoming_.begin() + static_cast<std::ptrdiff_t>(headerEnd + marker.size()));
	const auto lineEnd = header.find("\r\n");
	const std::string status = lineEnd == std::string::npos ? header : header.substr(0, lineEnd);
	if (status.find(" 101 ") == std::string::npos) {
		throw std::runtime_error("Crossbar: websocket upgrade rejected: " + status);
	}

	std::string accept;
	std::string protocol;
	std::size_t cursor = lineEnd == std::string::npos ? header.size() : lineEnd + 2;
	while (cursor < header.size()) {
		auto next = header.find("\r\n", cursor);
		if (next == std::string::npos) {
			next = header.size();
		}
		const std::string line = header.substr(cursor, next - cursor);
		cursor = next + 2;
		const auto colon = line.find(':');
		if (colon == std::string::npos) {
			continue;
		}
		const std::string name = LowerCopy(TrimCopy(line.substr(0, colon)));
		const std::string value = TrimCopy(line.substr(colon + 1));
		if (name == "sec-websocket-accept") {
			accept = value;
		}
		else if (name == "sec-websocket-protocol") {
			protocol = value;
		}
	}

	if (accept != WebSocketAcceptKey(key)) {
		throw std::runtime_error("Crossbar: websocket accept key mismatch");
	}
	if (!protocol.empty()) {
		bool matched = false;
		std::stringstream tokens(protocol);
		std::string token;
		while (std::getline(tokens, token, ',')) {
			if (TrimCopy(token) == "wamp.2.json") {
				matched = true;
				break;
			}
		}
		if (!matched) {
			throw std::runtime_error("Crossbar: router did not select wamp.2.json");
		}
	}
}

std::optional<std::string> WampConnection::ReadText(int timeoutMs)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs < 0 ? 0 : timeoutMs);
	while (true) {
		while (true) {
			const Frame frame = TryConsumeFrame(incoming_);
			if (frame.kind == FrameKind::NeedMore) {
				break;
			}
			if (frame.opcode == 0x9) {
				SendFrame(0xA, frame.payload.empty() ? nullptr : frame.payload.data(), frame.payload.size());
				continue;
			}
			if (frame.opcode == 0xA) {
				continue;
			}
			if (frame.opcode == 0x8) {
				throw std::runtime_error("Crossbar: websocket closed");
			}
			if (frame.opcode == 0x2) {
				throw std::runtime_error("Crossbar: binary websocket frames are not used for WAMP JSON");
			}
			if (frame.opcode == 0x1) {
				if (fragmentOpcode_ != -1) {
					throw std::runtime_error("Crossbar: websocket text frame interrupted a fragment");
				}
				if (!frame.fin) {
					fragment_.clear();
					if (!frame.payload.empty()) {
						fragment_.assign(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
					}
					fragmentOpcode_ = 0x1;
					continue;
				}
				if (frame.payload.empty()) {
					return std::string();
				}
				return std::string(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
			}
			if (frame.opcode == 0x0) {
				if (fragmentOpcode_ != 0x1) {
					throw std::runtime_error("Crossbar: websocket continuation without a start frame");
				}
				if (!frame.payload.empty()) {
					fragment_.append(reinterpret_cast<const char*>(frame.payload.data()), frame.payload.size());
				}
				if (fragment_.size() > kMaxMessageBytes) {
					throw std::runtime_error("Crossbar: websocket message is too large");
				}
				if (frame.fin) {
					std::string message = std::move(fragment_);
					fragment_.clear();
					fragmentOpcode_ = -1;
					return message;
				}
				continue;
			}
			throw std::runtime_error("Crossbar: unsupported websocket opcode");
		}

		const int remaining = RemainingMs(deadline);
		if (remaining <= 0) {
			return std::nullopt;
		}
		const SocketHandle socket = socket_->Handle();
		if (socket == kInvalidSocket) {
			throw std::runtime_error("Crossbar: connection is closed");
		}
		const WaitKind wait = WaitForSocket(socket, false, remaining);
		if (wait == WaitKind::Timeout) {
			return std::nullopt;
		}
		if (wait != WaitKind::Ready) {
			throw std::runtime_error("Crossbar: websocket read failed");
		}
		unsigned char chunk[kReadChunk];
#ifdef _WIN32
		const int received = ::recv(socket, reinterpret_cast<char*>(chunk), static_cast<int>(sizeof(chunk)), 0);
#else
		const ssize_t received = ::recv(socket, chunk, sizeof(chunk), 0);
#endif
		if (received == 0 || (received < 0 && !IsWouldBlock())) {
			throw std::runtime_error("Crossbar: connection closed while reading");
		}
		if (received > 0) {
			if (incoming_.size() + static_cast<std::size_t>(received) > kMaxMessageBytes + 14) {
				throw std::runtime_error("Crossbar: websocket message is too large");
			}
			incoming_.insert(incoming_.end(), chunk, chunk + received);
		}
	}
}

WampMessage Graftcode::Plugins::Crossbar::ParseWampMessage(const std::string& text)
{
	Json parsed;
	try {
		parsed = Json::parse(text);
	}
	catch (const Json::exception& ex) {
		throw std::runtime_error(std::string("Crossbar: invalid WAMP JSON: ") + ex.what());
	}
	if (!parsed.is_array() || parsed.empty() || !parsed[0].is_number_integer()) {
		throw std::runtime_error("Crossbar: WAMP message must be an array");
	}
	WampMessage message;
	message.type = parsed[0].get<int>();
	message.message = std::move(parsed);
	return message;
}

std::uint64_t Graftcode::Plugins::Crossbar::WampIdAt(const nlohmann::json& message, std::size_t index)
{
	if (index >= message.size() || !message[index].is_number()) {
		throw std::runtime_error("Crossbar: WAMP message is missing an id");
	}
	const auto& value = message[index];
	if (value.is_number_unsigned()) {
		return value.get<std::uint64_t>();
	}
	const auto signedValue = value.get<std::int64_t>();
	if (signedValue < 0) {
		throw std::runtime_error("Crossbar: WAMP id is negative");
	}
	return static_cast<std::uint64_t>(signedValue);
}

std::string Graftcode::Plugins::Crossbar::DescribeWampError(const nlohmann::json& message)
{
	std::string uri = "wamp.error.unknown";
	if (message.size() > 4 && message[4].is_string()) {
		uri = message[4].get<std::string>();
	}
	std::string detail;
	if (message.size() > 5 && message[5].is_array() && !message[5].empty() && message[5][0].is_string()) {
		detail = message[5][0].get<std::string>();
	}
	else if (message.size() > 6 && message[6].is_object()) {
		const auto it = message[6].find("message");
		if (it != message[6].end() && it->is_string()) {
			detail = it->get<std::string>();
		}
	}
	if (detail.empty()) {
		return "Crossbar: " + uri;
	}
	return "Crossbar: " + uri + ": " + detail;
}

std::vector<byte> Graftcode::Plugins::Crossbar::PayloadFromKwargs(const nlohmann::json& message, std::size_t kwargsIndex)
{
	if (message.size() <= kwargsIndex || message[kwargsIndex].is_null()) {
		return {};
	}
	if (!message[kwargsIndex].is_object()) {
		throw std::runtime_error("Crossbar: WAMP kwargs must be an object");
	}
	const auto it = message[kwargsIndex].find("payload");
	if (it == message[kwargsIndex].end() || it->is_null()) {
		return {};
	}
	if (!it->is_string()) {
		throw std::runtime_error("Crossbar: payload must be a base64 string");
	}
	return Base64Decode(it->get<std::string>());
}

void Graftcode::Plugins::Crossbar::SendHello(WampConnection& connection, const std::string& realm, const std::string& role)
{
	Json features = Json::object();
	if (role == "callee") {
		features["shared_registration"] = true;
	}
	Json hello = Json::array({
		1,
		realm,
		Json{{"roles", Json{{role, Json{{"features", features}}}}}}
		});
	connection.SendText(hello.dump());
}

void Graftcode::Plugins::Crossbar::ExpectWelcome(WampConnection& connection, int timeoutMs)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	while (true) {
		const int remaining = RemainingMs(deadline);
		if (remaining <= 0) {
			throw std::runtime_error("Crossbar: timed out waiting for WAMP WELCOME");
		}
		const std::optional<std::string> text = connection.ReadText(remaining);
		if (!text.has_value()) {
			throw std::runtime_error("Crossbar: timed out waiting for WAMP WELCOME");
		}
		const WampMessage message = ParseWampMessage(*text);
		if (message.type == 2) {
			return;
		}
		if (message.type == 3) {
			std::string reason = "wamp.error.unknown";
			if (message.message.size() > 2 && message.message[2].is_string()) {
				reason = message.message[2].get<std::string>();
			}
			throw std::runtime_error("Crossbar: WAMP ABORT " + reason);
		}
		throw std::runtime_error("Crossbar: expected WAMP WELCOME");
	}
}

void Graftcode::Plugins::Crossbar::SendRegister(WampConnection& connection, std::uint64_t requestId, const std::string& procedure)
{
	Json message = Json::array({
		64,
		requestId,
		Json{{"invoke", "roundrobin"}},
		procedure
		});
	connection.SendText(message.dump());
}

std::uint64_t Graftcode::Plugins::Crossbar::ExpectRegistered(WampConnection& connection, std::uint64_t requestId, int timeoutMs)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	while (true) {
		const int remaining = RemainingMs(deadline);
		if (remaining <= 0) {
			throw std::runtime_error("Crossbar: timed out waiting for WAMP REGISTERED");
		}
		const std::optional<std::string> text = connection.ReadText(remaining);
		if (!text.has_value()) {
			throw std::runtime_error("Crossbar: timed out waiting for WAMP REGISTERED");
		}
		const WampMessage message = ParseWampMessage(*text);
		if (message.type == 65 && WampIdAt(message.message, 1) == requestId) {
			return WampIdAt(message.message, 2);
		}
		if (message.type == 8 && message.message.size() > 2 && WampIdAt(message.message, 2) == requestId) {
			throw std::runtime_error(DescribeWampError(message.message));
		}
	}
}

void Graftcode::Plugins::Crossbar::SendCall(
	WampConnection& connection,
	std::uint64_t requestId,
	const std::string& procedure,
	const byte* payload,
	std::size_t payloadSize)
{
	Json message = Json::array({
		48,
		requestId,
		Json::object(),
		procedure,
		Json::array(),
		Json{{"payload", Base64Encode(payload, payloadSize)}}
		});
	connection.SendText(message.dump());
}

void Graftcode::Plugins::Crossbar::SendYield(WampConnection& connection, std::uint64_t requestId, const std::vector<byte>& payload)
{
	const byte* data = payload.empty() ? nullptr : payload.data();
	Json message = Json::array({
		70,
		requestId,
		Json::object(),
		Json::array(),
		Json{{"payload", Base64Encode(data, payload.size())}}
		});
	connection.SendText(message.dump());
}

void Graftcode::Plugins::Crossbar::SendInvocationError(WampConnection& connection, std::uint64_t requestId, const std::string& error)
{
	Json message = Json::array({
		8,
		68,
		requestId,
		Json::object(),
		"wamp.error.runtime_error",
		Json::array({ error })
		});
	connection.SendText(message.dump());
}

CrossbarRpcClient::CrossbarRpcClient(CrossbarClientConfig config)
	: config_(std::move(config))
{
	if (!config_.name.empty() && !IsPluginName(config_.name)) {
		throw std::runtime_error("Crossbar: unsupported plugin name \"" + config_.name + "\"");
	}
	if (config_.host.empty()) {
		config_.host = "localhost";
	}
	if (config_.port == 0) {
		config_.port = 8080;
	}
	if (config_.realm.empty()) {
		config_.realm = "realm1";
	}
	if (config_.procedure.empty()) {
		config_.procedure = "graft.invoke";
	}
	config_.path = NormalizePath(config_.path);
	if (config_.rpcTimeoutMs == 0) {
		config_.rpcTimeoutMs = 30000;
	}
}

CrossbarRpcClient::~CrossbarRpcClient()
{
	stopping_.store(true, std::memory_order_release);
	connection_.Close();
	if (reader_.joinable()) {
		reader_.join();
	}
	pending_.Close("Crossbar client is shutting down");
}

void CrossbarRpcClient::EnsureStarted()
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
	connection_.Connect(config_.host, config_.port, config_.path);
	SendHello(connection_, config_.realm, "caller");
	ExpectWelcome(connection_, 10000);
	readerAlive_.store(true, std::memory_order_release);
	reader_ = std::thread([this] { ReadLoop(); });
}

void CrossbarRpcClient::ReadLoop()
{
	try {
		while (!stopping_.load(std::memory_order_acquire)) {
			const std::optional<std::string> text = connection_.ReadText(200);
			if (!text.has_value()) {
				continue;
			}
			const WampMessage message = ParseWampMessage(*text);
			if (message.type == 50) {
				const std::string id = std::to_string(WampIdAt(message.message, 1));
				pending_.Complete(id, PayloadFromKwargs(message.message, 4));
			}
			else if (message.type == 8 && message.message.size() > 2) {
				const int requestType = message.message[1].is_number_integer() ? message.message[1].get<int>() : 0;
				if (requestType == 48) {
					const std::string id = std::to_string(WampIdAt(message.message, 2));
					pending_.Fail(id, DescribeWampError(message.message));
				}
			}
			else if (message.type == 3 || message.type == 6) {
				throw std::runtime_error("Crossbar: WAMP session closed");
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

std::vector<byte> CrossbarRpcClient::Call(const byte* payload, std::size_t payloadSize)
{
	if (config_.procedure.empty()) {
		throw std::runtime_error("Crossbar procedure is not configured");
	}
	if (payloadSize > 0 && payload == nullptr) {
		throw std::invalid_argument("Crossbar client: null payload with non-zero length");
	}

	EnsureStarted();
	const std::uint64_t requestId = nextRequestId_.fetch_add(1, std::memory_order_relaxed);
	const std::string requestKey = std::to_string(requestId);
	auto ticket = pending_.Register(requestKey);
	SendCall(connection_, requestId, config_.procedure, payloadSize == 0 ? nullptr : payload, payloadSize);

	const std::uint32_t timeoutMs = config_.rpcTimeoutMs == 0 ? 30000u : config_.rpcTimeoutMs;
	std::vector<byte> response;
	if (!ticket.Wait(std::chrono::milliseconds(timeoutMs), response)) {
		throw std::runtime_error("Crossbar RPC timed out after " + std::to_string(timeoutMs)
			+ " ms waiting for request id " + requestKey);
	}
	return response;
}
