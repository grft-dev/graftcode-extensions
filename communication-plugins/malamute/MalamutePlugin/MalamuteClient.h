#pragma once

#include "MalamuteProtocol.h"
#include "PendingReplies.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Graftcode::Plugins::Malamute
{
	struct MalamuteClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ 9999 };
		std::string service{ "graft" };
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	bool IsPluginName(const std::string& name);
	void ApplyConfigSource(const std::string& configSource, MalamuteClientConfig& config);

	// One DEALER socket speaking MLP. The I/O thread owns the socket after the handshake.
	class MalamuteSession
	{
	public:
		using DeliverHandler = std::function<void(MalamuteSession& session, const MalamuteMessage& message)>;
		using BrokenHandler = std::function<void(const std::string& error)>;

		MalamuteSession(std::string host, std::uint16_t port, std::string clientAddress, std::uint32_t rpcTimeoutMs);
		~MalamuteSession();

		MalamuteSession(const MalamuteSession&) = delete;
		MalamuteSession& operator=(const MalamuteSession&) = delete;

		const std::string& ClientAddress() const { return clientAddress_; }
		bool Broken() const { return broken_.load(std::memory_order_acquire); }
		const std::string& BrokenError() const { return brokenError_; }

		// Blocks on this thread until RequestStop. Offers serviceName, then reads.
		void Run(const std::string& serviceName, DeliverHandler onDeliver, BrokenHandler onBroken = {});
		// Handshake, offer, then read on a background thread.
		void StartBackground(const std::string& serviceName, DeliverHandler onDeliver, BrokenHandler onBroken = {});
		void RequestStop();

		void SendService(
			const std::string& service,
			const std::string& subject,
			const std::string& tracker,
			std::uint32_t timeoutMs,
			std::vector<unsigned char> payload);

	private:
		struct Outbound
		{
			std::vector<std::vector<unsigned char>> frames;
		};

		void EnsureSocket();
		void Handshake(const std::string& serviceName);
		void IoLoop();
		void SendFrames(const std::vector<std::vector<unsigned char>>& frames);
		void Enqueue(MalamuteMessage message);
		void DrainOutbound();
		MalamuteMessage RecvMessage();
		bool Poll(std::chrono::milliseconds timeout);
		MalamuteMessage WaitForControl();
		void HandleMessage(const MalamuteMessage& message);
		void Fail(const std::string& error);

		struct SocketState;
		std::unique_ptr<SocketState> sockets_;

		std::string host_;
		std::uint16_t port_;
		std::string clientAddress_;
		std::uint32_t rpcTimeoutMs_;
		DeliverHandler onDeliver_;
		BrokenHandler onBroken_;

		std::mutex outboundMutex_;
		std::deque<Outbound> outbound_;

		std::thread io_;
		std::atomic_bool stop_{ false };
		std::atomic_bool broken_{ false };
		std::string brokenError_;
	};

	class MalamuteClient
	{
	public:
		explicit MalamuteClient(MalamuteClientConfig config);
		~MalamuteClient();

		MalamuteClient(const MalamuteClient&) = delete;
		MalamuteClient& operator=(const MalamuteClient&) = delete;

		std::vector<unsigned char> Call(const unsigned char* payload, std::size_t payloadSize);

	private:
		std::shared_ptr<MalamuteSession> EnsureSession();

		MalamuteClientConfig config_;
		Concurrency::PendingReplies pending_;
		std::mutex sessionMutex_;
		std::shared_ptr<MalamuteSession> session_;
	};
}
