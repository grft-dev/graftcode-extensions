#pragma once

#include "PendingReplies.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifndef byte
typedef unsigned char byte;
#endif

namespace Graftcode::Plugins::Mosquitto
{
	// MQTT 5 property identifiers used for graft request/reply.
	constexpr std::uint8_t kMqttPropertyResponseTopic = 0x08;
	constexpr std::uint8_t kMqttPropertyCorrelationData = 0x09;

	constexpr std::size_t kMqttMaxPacketBytes = 8u * 1024u * 1024u;

	struct MosquittoClientConfig
	{
		std::string name{};
		std::string host{ "localhost" };
		std::uint16_t port{ 1883 };
		std::string requestTopic{ "graft/requests" };
		std::string replyTopic{ "graft/replies" };
		std::string username{};
		std::string password{};
		std::uint32_t rpcTimeoutMs{ 30000 };
	};

	struct MqttProperties
	{
		std::string responseTopic;
		std::vector<byte> correlationData;
		bool hasResponseTopic{ false };
		bool hasCorrelationData{ false };
		std::uint16_t serverKeepAlive{ 0 };
		bool hasServerKeepAlive{ false };
		std::uint16_t receiveMaximum{ 0 };
		bool hasReceiveMaximum{ false };
		std::uint32_t maximumPacketSize{ 0 };
		bool hasMaximumPacketSize{ false };
		std::string reasonString;
		std::string assignedClientIdentifier;
	};

	enum class MqttPacketType : std::uint8_t
	{
		Connect = 1,
		ConnAck = 2,
		Publish = 3,
		PubAck = 4,
		Subscribe = 8,
		SubAck = 9,
		PingReq = 12,
		PingResp = 13,
		Disconnect = 14,
		Other = 0
	};

	struct MqttIncoming
	{
		MqttPacketType type{ MqttPacketType::Other };
		std::uint8_t flags{ 0 };
		std::uint8_t reasonCode{ 0 };
		std::uint8_t qos{ 0 };
		std::uint8_t protocolVersion{ 0 };
		std::uint8_t connectFlags{ 0 };
		bool sessionPresent{ false };
		std::uint16_t packetId{ 0 };
		std::uint16_t keepAlive{ 0 };
		std::string topic;
		std::string protocolName;
		std::string clientId;
		std::string username;
		std::vector<byte> password;
		std::vector<byte> payload;
		MqttProperties properties;
		std::vector<std::string> subscriptions;
		std::vector<std::uint8_t> subscriptionOptions;
		std::vector<std::uint8_t> subackReasons;
	};

	struct MqttMessage
	{
		std::string topic;
		std::vector<byte> payload;
		std::string responseTopic;
		std::vector<byte> correlationData;
		bool includeCorrelation{ false };
	};

	bool IsPluginName(const std::string& name);
	void ApplyConfigSource(const std::string& configSource, MosquittoClientConfig& config);
	void ValidateTopic(const std::string& topic);

	std::string MakeClientId(const std::string& prefix);

	// Full MQTT packet size including the fixed header, or nullopt when more bytes are required.
	std::optional<std::size_t> MqttFramedSize(const byte* data, std::size_t size);
	MqttIncoming DecodePacket(const byte* data, std::size_t size);

	std::vector<byte> EncodeConnect(
		const std::string& clientId,
		const std::string& username,
		const std::string& password,
		std::uint16_t keepAliveSeconds);
	std::vector<byte> EncodeSubscribe(const std::string& topic, std::uint16_t packetId);
	std::vector<byte> EncodePublish(const MqttMessage& message, std::uint16_t packetId);
	std::vector<byte> EncodePubAck(std::uint16_t packetId, std::uint8_t reasonCode);
	std::vector<byte> EncodeSubAck(std::uint16_t packetId, const std::vector<std::uint8_t>& reasons);
	std::vector<byte> EncodeConnAck(std::uint8_t reasonCode, const std::vector<byte>& properties);
	std::vector<byte> EncodePingReq();
	std::vector<byte> EncodePingResp();

	// One MQTT 5 connection. QoS 1 publishes can be matched with PUBACK from another thread.
	class MosquittoConnection
	{
	public:
		MosquittoConnection();
		~MosquittoConnection();

		MosquittoConnection(const MosquittoConnection&) = delete;
		MosquittoConnection& operator=(const MosquittoConnection&) = delete;

		void ConnectBroker(const MosquittoClientConfig& config, const std::string& clientId);
		void Subscribe(const std::string& topic);
		std::uint16_t SendPublish(const MqttMessage& message, bool trackAck);
		void WaitForAck(std::uint16_t packetId, std::chrono::milliseconds timeout);
		void PublishAndWait(const MqttMessage& message, std::chrono::milliseconds timeout);
		std::optional<MqttIncoming> ReadPacket(std::chrono::milliseconds timeout);
		void SendPubAck(std::uint16_t packetId);
		void SendPingResp();
		void CompleteAck(std::uint16_t packetId, std::uint8_t reasonCode);
		void FailAllAcks(const std::string& error);
		void Close();

	private:
		struct SocketState;
		struct AckSlot;

		void TcpConnect(const std::string& host, std::uint16_t port);
		void SendAll(const std::vector<byte>& bytes);
		void NoteActivity();
		void MaybePing();
		bool WaitReadable(std::chrono::milliseconds timeout);
		void ReadSome();
		std::uint16_t AllocatePacketId(bool trackAck, const std::shared_ptr<AckSlot>& slot);
		void EraseAck(std::uint16_t packetId);
		void AcquireInflight();
		void ReleaseInflight();

		std::unique_ptr<SocketState> socket_;
		std::vector<byte> incoming_;
		std::mutex writeMutex_;
		std::mutex ackMutex_;
		std::uint16_t nextPacketId_{ 1 };
		std::map<std::uint16_t, std::shared_ptr<AckSlot>> acks_;
		std::mutex inflightMutex_;
		std::condition_variable inflightCv_;
		int inflight_{ 0 };
		int inflightLimit_{ 16 };
		bool closed_{ false };
		bool handshakeDone_{ false };
		std::uint16_t keepAliveSeconds_{ 60 };
		std::uint32_t maximumPacketSize_{ 0 };
		std::atomic<std::int64_t> lastActivityNs_{ 0 };
	};

	// Request/reply client. Replies on a shared topic are matched by correlation data.
	class MosquittoRpcClient
	{
	public:
		explicit MosquittoRpcClient(MosquittoClientConfig config);
		~MosquittoRpcClient();

		MosquittoRpcClient(const MosquittoRpcClient&) = delete;
		MosquittoRpcClient& operator=(const MosquittoRpcClient&) = delete;

		void Connect();
		std::vector<byte> Call(const byte* payload, std::size_t payloadSize);

	private:
		void EnsureStarted();
		void ReadLoop();

		MosquittoClientConfig config_;
		MosquittoConnection connection_;
		Concurrency::PendingReplies pending_;
		std::mutex startMutex_;
		std::thread reader_;
		std::atomic_bool stopping_{ false };
		std::atomic_bool readerAlive_{ false };
	};
}
