#pragma once

// Replace <Name> and <Stem> before saving this as
// communication-plugins/<id>/<Stem>/<Name>Client.h.
// This file is a template, not a build input.

#include "PendingReplies.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Graftcode::Plugins::<Name>
{
	struct ClientConfig
	{
		std::string name;
		std::string host;
		unsigned short port{ 0 };
		std::uint32_t rpcTimeoutMs{ 30000 };
		std::string requestDestination;
		std::string replyDestination;
	};

	// True for "<Stem>" and "lib<Stem>" only.
	bool IsPluginName(const std::string& name);

	// configSource is JSON text or a path to a JSON file. An empty name stays
	// empty; the caller fills "<Stem>". ipAddress fills an empty host. port
	// fills a port left 0. Does not connect.
	ClientConfig LoadConfig(const std::string& ipAddress, unsigned short port, const std::string& configSource);

	class <Name>Client
	{
	public:
		<Name>Client(std::string host, unsigned short port, std::string configSource);
		~<Name>Client();

		// Connects on the first call. Concurrent calls share one connection and
		// are matched by PendingReplies.
		std::vector<unsigned char> Call(const unsigned char* data, std::size_t size);

	private:
		void EnsureConnected();
		void Publish(
			const std::string& requestDestination,
			const std::string& replyDestination,
			const std::string& correlationId,
			const unsigned char* data,
			std::size_t size);

		ClientConfig config_;
		Graftcode::Plugins::Concurrency::PendingReplies pending_;
		bool connected_{ false };
	};
}
