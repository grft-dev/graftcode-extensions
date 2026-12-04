#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Malamute
{
	// zeromq/malamute codec (mlm_proto.c): signature is 0xAAA0 | 8.
	// The protocol name string inside CONNECTION-OPEN is "MALAMUTE", version 1.
	constexpr std::uint16_t kWireSignature = static_cast<std::uint16_t>(0xAAA0 | 8);
	constexpr std::uint16_t kProtocolVersion = 1;
	constexpr const char* kProtocolName = "MALAMUTE";
	constexpr std::size_t kMaxStringBytes = 255;

	constexpr std::uint8_t kConnectionOpen = 1;
	constexpr std::uint8_t kConnectionPing = 2;
	constexpr std::uint8_t kConnectionPong = 3;
	constexpr std::uint8_t kConnectionClose = 4;
	constexpr std::uint8_t kServiceSend = 11;
	constexpr std::uint8_t kServiceOffer = 12;
	constexpr std::uint8_t kServiceDeliver = 13;
	constexpr std::uint8_t kOk = 14;
	constexpr std::uint8_t kError = 15;
	constexpr std::uint8_t kCredit = 16;
	constexpr std::uint8_t kConfirm = 17;

	constexpr std::uint16_t kStatusSuccess = 200;

	struct MalamuteMessage
	{
		std::uint8_t id{ 0 };
		std::string address;
		std::string sender;
		std::string subject;
		std::string tracker;
		std::string pattern;
		std::string statusReason;
		std::uint32_t timeout{ 0 };
		std::uint16_t statusCode{ 0 };
		std::uint16_t credit{ 0 };
		std::vector<std::vector<unsigned char>> content;
	};

	// Header frame plus content frames. SERVICE-SEND / SERVICE-DELIVER always
	// carry one content frame, matching mlm_proto_send when content is set.
	std::vector<std::vector<unsigned char>> Encode(const MalamuteMessage& message);
	MalamuteMessage Decode(const std::vector<std::vector<unsigned char>>& frames);

	std::vector<unsigned char> JoinContent(const MalamuteMessage& message);
}
