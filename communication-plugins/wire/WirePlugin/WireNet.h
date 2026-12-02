#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Wire {

struct Frame {
    std::string correlationId;
    std::vector<unsigned char> payload;
};

class Socket {
public:
    Socket() = default;
    ~Socket();
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    bool valid() const;
    void close();
    void interrupt();

    static void Startup();
    static Socket Listen(const std::string& host, unsigned short port);
    static Socket Connect(const std::string& host, unsigned short port);
    Socket Accept();
    bool waitReadable(int timeoutMs);

    void writeFrame(const Frame& frame);
    bool readFrame(Frame& frame);
    explicit Socket(std::uintptr_t handle);

private:
    void sendAll(const unsigned char* data, std::size_t size);
    bool recvAll(unsigned char* data, std::size_t size);

    std::uintptr_t handle_{ ~std::uintptr_t{ 0 } };
};

}
