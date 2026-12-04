#include "MalamuteProtocol.h"

#include <stdexcept>

namespace Graftcode::Plugins::Malamute
{
	namespace
	{
		class Writer
		{
		public:
			void U8(std::uint8_t value) { bytes_.push_back(value); }

			void U16(std::uint16_t value)
			{
				bytes_.push_back(static_cast<unsigned char>((value >> 8) & 0xFF));
				bytes_.push_back(static_cast<unsigned char>(value & 0xFF));
			}

			void U32(std::uint32_t value)
			{
				bytes_.push_back(static_cast<unsigned char>((value >> 24) & 0xFF));
				bytes_.push_back(static_cast<unsigned char>((value >> 16) & 0xFF));
				bytes_.push_back(static_cast<unsigned char>((value >> 8) & 0xFF));
				bytes_.push_back(static_cast<unsigned char>(value & 0xFF));
			}

			void String(const std::string& value)
			{
				if (value.size() > kMaxStringBytes) {
					throw std::runtime_error("Malamute field exceeds 255 bytes");
				}
				U8(static_cast<std::uint8_t>(value.size()));
				bytes_.insert(bytes_.end(), value.begin(), value.end());
			}

			std::vector<unsigned char> Take() { return std::move(bytes_); }

		private:
			std::vector<unsigned char> bytes_;
		};

		class Reader
		{
		public:
			Reader(const unsigned char* data, std::size_t size)
				: cursor_(data), end_(data + size)
			{
			}

			std::uint8_t U8()
			{
				Need(1);
				return *cursor_++;
			}

			std::uint16_t U16()
			{
				Need(2);
				const auto value = static_cast<std::uint16_t>((cursor_[0] << 8) | cursor_[1]);
				cursor_ += 2;
				return value;
			}

			std::uint32_t U32()
			{
				Need(4);
				const auto value = (static_cast<std::uint32_t>(cursor_[0]) << 24)
					| (static_cast<std::uint32_t>(cursor_[1]) << 16)
					| (static_cast<std::uint32_t>(cursor_[2]) << 8)
					| static_cast<std::uint32_t>(cursor_[3]);
				cursor_ += 4;
				return value;
			}

			std::string String()
			{
				const std::uint8_t length = U8();
				Need(length);
				std::string value(reinterpret_cast<const char*>(cursor_), reinterpret_cast<const char*>(cursor_) + length);
				cursor_ += length;
				return value;
			}

		private:
			void Need(std::size_t count)
			{
				if (cursor_ == nullptr || static_cast<std::size_t>(end_ - cursor_) < count) {
					throw std::runtime_error("Malamute frame is truncated");
				}
			}

			const unsigned char* cursor_;
			const unsigned char* end_;
		};

		bool HasContent(std::uint8_t id)
		{
			return id == kServiceSend || id == kServiceDeliver;
		}
	}

	std::vector<std::vector<unsigned char>> Encode(const MalamuteMessage& message)
	{
		Writer writer;
		writer.U16(kWireSignature);
		writer.U8(message.id);

		switch (message.id) {
		case kConnectionOpen:
			writer.String(kProtocolName);
			writer.U16(kProtocolVersion);
			writer.String(message.address);
			break;
		case kConnectionPing:
		case kConnectionPong:
		case kConnectionClose:
			break;
		case kServiceOffer:
			writer.String(message.address);
			writer.String(message.pattern);
			break;
		case kServiceSend:
			writer.String(message.address);
			writer.String(message.subject);
			writer.String(message.tracker);
			writer.U32(message.timeout);
			break;
		case kServiceDeliver:
			writer.String(message.sender);
			writer.String(message.address);
			writer.String(message.subject);
			writer.String(message.tracker);
			break;
		case kOk:
		case kError:
			writer.U16(message.statusCode);
			writer.String(message.statusReason);
			break;
		case kCredit:
			writer.U16(message.credit);
			break;
		case kConfirm:
			writer.String(message.tracker);
			writer.U16(message.statusCode);
			writer.String(message.statusReason);
			break;
		default:
			throw std::runtime_error("Malamute command is not encoded by this plugin");
		}

		std::vector<std::vector<unsigned char>> frames;
		frames.push_back(writer.Take());
		if (HasContent(message.id)) {
			if (message.content.empty()) {
				frames.emplace_back();
			}
			else {
				frames.insert(frames.end(), message.content.begin(), message.content.end());
			}
		}
		return frames;
	}

	MalamuteMessage Decode(const std::vector<std::vector<unsigned char>>& frames)
	{
		if (frames.empty()) {
			throw std::runtime_error("Malamute message has no frames");
		}

		Reader reader(frames[0].data(), frames[0].size());
		const std::uint16_t signature = reader.U16();
		if (signature != kWireSignature) {
			throw std::runtime_error("Malamute signature is invalid");
		}

		MalamuteMessage message;
		message.id = reader.U8();
		switch (message.id) {
		case kConnectionOpen: {
			const std::string protocol = reader.String();
			const std::uint16_t version = reader.U16();
			if (protocol != kProtocolName || version != kProtocolVersion) {
				throw std::runtime_error("Malamute CONNECTION-OPEN is not version 1");
			}
			message.address = reader.String();
			break;
		}
		case kConnectionPing:
		case kConnectionPong:
		case kConnectionClose:
			break;
		case kServiceOffer:
			message.address = reader.String();
			message.pattern = reader.String();
			break;
		case kServiceSend:
			message.address = reader.String();
			message.subject = reader.String();
			message.tracker = reader.String();
			message.timeout = reader.U32();
			break;
		case kServiceDeliver:
			message.sender = reader.String();
			message.address = reader.String();
			message.subject = reader.String();
			message.tracker = reader.String();
			break;
		case kOk:
		case kError:
			message.statusCode = reader.U16();
			message.statusReason = reader.String();
			break;
		case kCredit:
			message.credit = reader.U16();
			break;
		case kConfirm:
			message.tracker = reader.String();
			message.statusCode = reader.U16();
			message.statusReason = reader.String();
			break;
		default:
			break;
		}

		if (HasContent(message.id) && frames.size() > 1) {
			message.content.assign(frames.begin() + 1, frames.end());
		}
		return message;
	}

	std::vector<unsigned char> JoinContent(const MalamuteMessage& message)
	{
		std::size_t total = 0;
		for (const auto& frame : message.content) {
			total += frame.size();
		}
		std::vector<unsigned char> joined;
		joined.reserve(total);
		for (const auto& frame : message.content) {
			joined.insert(joined.end(), frame.begin(), frame.end());
		}
		return joined;
	}
}
