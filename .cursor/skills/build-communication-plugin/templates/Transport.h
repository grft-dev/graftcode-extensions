#pragma once

// Replace <Name> before saving this as communication-plugins/<id>/<Stem>/Transport<Name>.h.
// This file is a template, not a build input.

#include "ITransport.h"
#include "<Name>Client.h"

#include <memory>
#include <string>
#include <vector>

namespace Graftcode::Plugins::<Name>
{
	class Transport<Name> : public Hypertube::Native::Interfaces::ITransport
	{
	public:
		Transport<Name>(std::string host, unsigned short port, std::string configSource);
		~Transport<Name>() override = default;

		int Initialize(byte callingRuntimeNumber, byte calledRuntimeNumber, byte calledRuntimeVersion) override;
		std::vector<byte> SendCommand(byte* messageByteArray, int32_t messageByteArrayLen) override;

	private:
		std::unique_ptr<<Name>Client> client_;
	};
}
