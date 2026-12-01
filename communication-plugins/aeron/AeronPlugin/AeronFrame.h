#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace Graftcode::Plugins::Aeron
{
	struct AeronFrame
	{
		std::string replyEndpoint;
		std::string correlationId;
		std::vector<std::uint8_t> payload;
	};

	inline void AppendU16(std::vector<std::uint8_t>& out, std::uint16_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value & 0xffu));
		out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
	}

	inline std::uint16_t ReadU16(const std::uint8_t* data)
	{
		return static_cast<std::uint16_t>(data[0] | (static_cast<unsigned>(data[1]) << 8));
	}

	inline void AppendCountedBytes(std::vector<std::uint8_t>& out, const std::string& value, const char* field)
	{
		if (value.size() > 65535u) {
			throw std::runtime_error(std::string("Aeron frame field is longer than 65535 bytes: ") + field);
		}
		AppendU16(out, static_cast<std::uint16_t>(value.size()));
		out.insert(out.end(), value.begin(), value.end());
	}

	// Little-endian: uint16 endpoint length, endpoint bytes, uint16 correlation length, correlation bytes, payload.
	inline std::vector<std::uint8_t> EncodeFrame(
		const std::string& replyEndpoint,
		const std::string& correlationId,
		const std::uint8_t* payload,
		std::size_t payloadSize)
	{
		if (payloadSize > 0 && payload == nullptr) {
			throw std::invalid_argument("Aeron frame: null payload with non-zero length");
		}
		std::vector<std::uint8_t> out;
		out.reserve(4u + replyEndpoint.size() + correlationId.size() + payloadSize);
		AppendCountedBytes(out, replyEndpoint, "reply endpoint");
		AppendCountedBytes(out, correlationId, "correlation id");
		if (payloadSize > 0) {
			out.insert(out.end(), payload, payload + payloadSize);
		}
		return out;
	}

	inline bool TryDecodeFrame(const std::uint8_t* data, std::size_t size, AeronFrame& frame)
	{
		frame = AeronFrame{};
		if (data == nullptr || size < 4u) {
			return false;
		}
		const std::uint16_t endpointLength = ReadU16(data);
		std::size_t offset = 2u;
		if (size < offset + endpointLength + 2u) {
			return false;
		}
		frame.replyEndpoint.assign(reinterpret_cast<const char*>(data + offset), endpointLength);
		offset += endpointLength;
		const std::uint16_t correlationLength = ReadU16(data + offset);
		offset += 2u;
		if (size < offset + correlationLength) {
			return false;
		}
		frame.correlationId.assign(reinterpret_cast<const char*>(data + offset), correlationLength);
		offset += correlationLength;
		frame.payload.assign(data + offset, data + size);
		return true;
	}
}
