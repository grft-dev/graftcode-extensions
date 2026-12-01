#include "NsqHttpGet.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <stdexcept>
#include <string>

std::string NsqHttpGet(const std::string& host, unsigned short port, const std::string& path)
{
#ifdef _WIN32
	static const bool started = [] {
		WSADATA data{};
		return WSAStartup(MAKEWORD(2, 2), &data) == 0;
	}();
	if (!started) {
		throw std::runtime_error("NSQ stats: WSAStartup failed");
	}
	using SocketHandle = SOCKET;
	const SocketHandle invalid = INVALID_SOCKET;
#else
	using SocketHandle = int;
	const SocketHandle invalid = -1;
#endif

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;
	addrinfo* results = nullptr;
	const std::string portText = std::to_string(port);
	if (::getaddrinfo(host.c_str(), portText.c_str(), &hints, &results) != 0 || results == nullptr) {
		throw std::runtime_error("NSQ stats: cannot resolve " + host);
	}

	SocketHandle connected = invalid;
	for (addrinfo* info = results; info != nullptr; info = info->ai_next) {
		const SocketHandle candidate = ::socket(info->ai_family, info->ai_socktype, info->ai_protocol);
		if (candidate == invalid) {
			continue;
		}
		if (::connect(candidate, info->ai_addr, static_cast<int>(info->ai_addrlen)) == 0) {
			connected = candidate;
			break;
		}
#ifdef _WIN32
		closesocket(candidate);
#else
		::close(candidate);
#endif
	}
	::freeaddrinfo(results);
	if (connected == invalid) {
		throw std::runtime_error("NSQ stats: cannot connect");
	}

	const std::string request = "GET " + path + " HTTP/1.0\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
#ifdef _WIN32
	if (::send(connected, request.data(), static_cast<int>(request.size()), 0) <= 0) {
		closesocket(connected);
		throw std::runtime_error("NSQ stats: send failed");
	}
#else
	if (::send(connected, request.data(), request.size(), 0) <= 0) {
		::close(connected);
		throw std::runtime_error("NSQ stats: send failed");
	}
#endif

	std::string response;
	char buffer[4096];
	while (true) {
#ifdef _WIN32
		const int received = ::recv(connected, buffer, static_cast<int>(sizeof(buffer)), 0);
#else
		const ssize_t received = ::recv(connected, buffer, sizeof(buffer), 0);
#endif
		if (received <= 0) {
			break;
		}
		response.append(buffer, buffer + received);
	}
#ifdef _WIN32
	closesocket(connected);
#else
	::close(connected);
#endif

	const auto split = response.find("\r\n\r\n");
	if (split == std::string::npos) {
		throw std::runtime_error("NSQ stats: HTTP response has no body");
	}
	return response.substr(split + 4);
}
