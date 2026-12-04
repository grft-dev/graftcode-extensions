#include "WireNet.h"

#include <stdexcept>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace Graftcode::Plugins::Wire {
namespace {

constexpr std::uint32_t kMaxPayload = 8u * 1024u * 1024u;
constexpr std::uint16_t kMaxCorrelationId = 1024;

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalid = INVALID_SOCKET;

std::string LastError(const char* what)
{
    return std::string(what) + " failed: " + std::to_string(WSAGetLastError());
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalid = -1;

std::string LastError(const char* what)
{
    return std::string(what) + " failed: " + std::strerror(errno);
}
#endif

NativeSocket AsNative(std::uintptr_t handle)
{
    return static_cast<NativeSocket>(handle);
}

std::uintptr_t AsHandle(NativeSocket socket)
{
    return static_cast<std::uintptr_t>(socket);
}

void AppendLe16(std::vector<unsigned char>& out, std::uint16_t value)
{
    out.push_back(static_cast<unsigned char>(value & 0xff));
    out.push_back(static_cast<unsigned char>((value >> 8) & 0xff));
}

void AppendLe32(std::vector<unsigned char>& out, std::uint32_t value)
{
    out.push_back(static_cast<unsigned char>(value & 0xff));
    out.push_back(static_cast<unsigned char>((value >> 8) & 0xff));
    out.push_back(static_cast<unsigned char>((value >> 16) & 0xff));
    out.push_back(static_cast<unsigned char>((value >> 24) & 0xff));
}

std::uint16_t ReadLe16(const unsigned char* data)
{
    return static_cast<std::uint16_t>(data[0] | (data[1] << 8));
}

std::uint32_t ReadLe32(const unsigned char* data)
{
    return static_cast<std::uint32_t>(data[0])
        | (static_cast<std::uint32_t>(data[1]) << 8)
        | (static_cast<std::uint32_t>(data[2]) << 16)
        | (static_cast<std::uint32_t>(data[3]) << 24);
}

void Tune(NativeSocket socket)
{
    int yes = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
    setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
}

Socket Open(const char* host, unsigned short port, bool listening)
{
    Socket::Startup();
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (listening) {
        hints.ai_flags = AI_PASSIVE;
    }
    const std::string portText = std::to_string(port);
    addrinfo* result = nullptr;
    const int lookup = getaddrinfo(host, portText.c_str(), &hints, &result);
    if (lookup != 0 || result == nullptr) {
        throw std::runtime_error(std::string("Wire address lookup failed for port ") + portText);
    }

    NativeSocket socket = kInvalid;
    int bindResult = 0;
    for (addrinfo* it = result; it != nullptr; it = it->ai_next) {
        socket = ::socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (socket == kInvalid) {
            continue;
        }
        Tune(socket);
        if (listening) {
            bindResult = ::bind(socket, it->ai_addr, static_cast<int>(it->ai_addrlen));
            if (bindResult == 0) {
                break;
            }
        } else if (::connect(socket, it->ai_addr, static_cast<int>(it->ai_addrlen)) == 0) {
            break;
        }
#ifdef _WIN32
        closesocket(socket);
#else
        ::close(socket);
#endif
        socket = kInvalid;
    }
    freeaddrinfo(result);
    if (socket == kInvalid) {
        throw std::runtime_error(listening ? LastError("Wire bind") : LastError("Wire connect"));
    }
    if (listening && ::listen(socket, 16) != 0) {
#ifdef _WIN32
        closesocket(socket);
#else
        ::close(socket);
#endif
        throw std::runtime_error(LastError("Wire listen"));
    }
    return Socket(AsHandle(socket));
}

}

Socket::Socket(std::uintptr_t handle)
    : handle_(handle)
{
}

Socket::~Socket()
{
    close();
}

Socket::Socket(Socket&& other) noexcept
    : handle_(other.handle_)
{
    other.handle_ = AsHandle(kInvalid);
}

Socket& Socket::operator=(Socket&& other) noexcept
{
    if (this != &other) {
        close();
        handle_ = other.handle_;
        other.handle_ = AsHandle(kInvalid);
    }
    return *this;
}

bool Socket::valid() const
{
    return AsNative(handle_) != kInvalid;
}

void Socket::close()
{
    if (!valid()) {
        return;
    }
#ifdef _WIN32
    closesocket(AsNative(handle_));
#else
    ::close(AsNative(handle_));
#endif
    handle_ = AsHandle(kInvalid);
}

void Socket::interrupt()
{
    close();
}

void Socket::Startup()
{
#ifdef _WIN32
    static const int started = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data);
    }();
    if (started != 0) {
        throw std::runtime_error("WSAStartup failed");
    }
#else
    (void)0;
#endif
}

Socket Socket::Listen(const std::string& host, unsigned short port)
{
    const bool any = host.empty() || host == "0.0.0.0" || host == "*";
    return Open(any ? nullptr : host.c_str(), port, true);
}

Socket Socket::Connect(const std::string& host, unsigned short port)
{
    if (host.empty()) {
        throw std::runtime_error("Wire connect host is empty");
    }
    return Open(host.c_str(), port, false);
}

bool Socket::waitReadable(int timeoutMs)
{
    if (!valid()) {
        return false;
    }
    fd_set fds;
    FD_ZERO(&fds);
    const NativeSocket native = AsNative(handle_);
    FD_SET(native, &fds);
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
#ifdef _WIN32
    const int ready = ::select(0, &fds, nullptr, nullptr, &tv);
#else
    const int ready = ::select(static_cast<int>(native) + 1, &fds, nullptr, nullptr, &tv);
#endif
    return ready > 0;
}

Socket Socket::Accept()
{
    if (!valid()) {
        return Socket();
    }
    const NativeSocket accepted = ::accept(AsNative(handle_), nullptr, nullptr);
    if (accepted == kInvalid) {
        return Socket();
    }
    Tune(accepted);
    return Socket(AsHandle(accepted));
}

void Socket::sendAll(const unsigned char* data, std::size_t size)
{
    std::size_t sent = 0;
    while (sent < size) {
        const int chunk = ::send(
            AsNative(handle_),
            reinterpret_cast<const char*>(data + sent),
            static_cast<int>(size - sent),
            0);
        if (chunk <= 0) {
            throw std::runtime_error(LastError("Wire send"));
        }
        sent += static_cast<std::size_t>(chunk);
    }
}

bool Socket::recvAll(unsigned char* data, std::size_t size)
{
    std::size_t got = 0;
    while (got < size) {
        const int chunk = ::recv(
            AsNative(handle_),
            reinterpret_cast<char*>(data + got),
            static_cast<int>(size - got),
            0);
        if (chunk <= 0) {
            return false;
        }
        got += static_cast<std::size_t>(chunk);
    }
    return true;
}

void Socket::writeFrame(const Frame& frame)
{
    if (frame.correlationId.size() > kMaxCorrelationId) {
        throw std::runtime_error("Wire correlation id is too long");
    }
    if (frame.payload.size() > kMaxPayload) {
        throw std::runtime_error("Wire payload is too long");
    }
    std::vector<unsigned char> bytes;
    bytes.reserve(6 + frame.correlationId.size() + frame.payload.size());
    AppendLe32(bytes, static_cast<std::uint32_t>(frame.payload.size()));
    AppendLe16(bytes, static_cast<std::uint16_t>(frame.correlationId.size()));
    bytes.insert(bytes.end(), frame.correlationId.begin(), frame.correlationId.end());
    bytes.insert(bytes.end(), frame.payload.begin(), frame.payload.end());
    sendAll(bytes.data(), bytes.size());
}

bool Socket::readFrame(Frame& frame)
{
    unsigned char prefix[6];
    if (!recvAll(prefix, sizeof(prefix))) {
        return false;
    }
    const std::uint32_t payloadLength = ReadLe32(prefix);
    const std::uint16_t idLength = ReadLe16(prefix + 4);
    if (payloadLength > kMaxPayload || idLength > kMaxCorrelationId) {
        return false;
    }
    std::string correlationId(idLength, '\0');
    if (idLength > 0 && !recvAll(reinterpret_cast<unsigned char*>(correlationId.data()), idLength)) {
        return false;
    }
    std::vector<unsigned char> payload(payloadLength);
    if (payloadLength > 0 && !recvAll(payload.data(), payloadLength)) {
        return false;
    }
    frame.correlationId = std::move(correlationId);
    frame.payload = std::move(payload);
    return true;
}

}
