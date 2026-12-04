#include "AeronConfig.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace Graftcode::Plugins::Aeron
{
	namespace
	{
		using Json = nlohmann::json;

		std::string NormalizeRelaxedJson(std::string jsonSource)
		{
			bool inString = false;
			char prev = '\0';
			for (char& c : jsonSource) {
				if (c == '"' && prev != '\\') {
					inString = !inString;
				}
				if (!inString && c == '=') {
					c = ':';
				}
				prev = c;
			}
			return jsonSource;
		}

		std::optional<Json> ParseJsonText(const std::string& text)
		{
			try {
				return Json::parse(NormalizeRelaxedJson(text));
			}
			catch (...) {
				return std::nullopt;
			}
		}

		std::optional<Json> ParseConfigSource(const std::string& configSource)
		{
			if (configSource.empty()) {
				return std::nullopt;
			}
			if (const std::optional<Json> direct = ParseJsonText(configSource)) {
				return direct;
			}
			try {
				const std::filesystem::path sourcePath(configSource);
				if (!std::filesystem::exists(sourcePath)) {
					return std::nullopt;
				}
				std::ifstream file(sourcePath);
				if (!file.good()) {
					return std::nullopt;
				}
				std::stringstream buffer;
				buffer << file.rdbuf();
				return ParseJsonText(buffer.str());
			}
			catch (...) {
				return std::nullopt;
			}
		}

		void RequireEndpoint(const std::string& endpoint, const char* field)
		{
			const auto colon = endpoint.rfind(':');
			if (colon == std::string::npos || colon == 0 || colon + 1 >= endpoint.size()) {
				throw std::runtime_error(std::string("Aeron: invalid ") + field + " '" + endpoint + "'");
			}
			const std::string host = endpoint.substr(0, colon);
			const std::string portText = endpoint.substr(colon + 1);
			if (host.empty() || portText.empty()) {
				throw std::runtime_error(std::string("Aeron: invalid ") + field + " '" + endpoint + "'");
			}
			try {
				std::size_t consumed = 0;
				const int port = std::stoi(portText, &consumed);
				if (consumed != portText.size() || port <= 0 || port > 65535) {
					throw std::runtime_error(std::string("Aeron: invalid ") + field + " '" + endpoint + "'");
				}
			}
			catch (const std::runtime_error&) {
				throw;
			}
			catch (...) {
				throw std::runtime_error(std::string("Aeron: invalid ") + field + " '" + endpoint + "'");
			}
		}

		std::string OptionalString(const Json& node, const char* key, const std::string& fallback)
		{
			const auto it = node.find(key);
			if (it != node.end() && it->is_string()) {
				return it->get<std::string>();
			}
			return fallback;
		}

		std::int32_t OptionalStream(const Json& node, const char* key, std::int32_t fallback)
		{
			const auto it = node.find(key);
			if (it == node.end()) {
				return fallback;
			}
			if (!it->is_number_integer()) {
				throw std::runtime_error(std::string("Aeron: invalid ") + key);
			}
			const auto parsed = it->get<std::int64_t>();
			if (parsed < 0 || parsed > std::numeric_limits<std::int32_t>::max()) {
				throw std::runtime_error(std::string("Aeron: invalid ") + key);
			}
			return static_cast<std::int32_t>(parsed);
		}

		std::uint32_t OptionalTimeout(const Json& node, std::uint32_t fallback)
		{
			const auto it = node.find("rpcTimeoutMs");
			if (it == node.end()) {
				return fallback;
			}
			if (!it->is_number_integer()) {
				throw std::runtime_error("Aeron: invalid rpcTimeoutMs");
			}
			const auto parsed = it->get<std::int64_t>();
			if (parsed <= 0 || parsed > std::numeric_limits<std::uint32_t>::max()) {
				throw std::runtime_error("Aeron: invalid rpcTimeoutMs");
			}
			return static_cast<std::uint32_t>(parsed);
		}

		bool IsLibraryName(const std::string& name)
		{
			return name == "AeronPlugin" || name == "libAeronPlugin";
		}

		const Json* SelectConfig(const Json& root)
		{
			if (root.contains("configurations") && root["configurations"].is_object()) {
				for (auto it = root["configurations"].begin(); it != root["configurations"].end(); ++it) {
					if (!it->is_object() || !it->contains("plugin") || !(*it)["plugin"].is_object()) {
						continue;
					}
					return &(*it)["plugin"];
				}
			}
			if (root.contains("plugin") && root["plugin"].is_object()) {
				const auto name = root.find("name");
				const bool parentIsLibrary = name != root.end() && name->is_string() && IsLibraryName(name->get<std::string>());
				if (!parentIsLibrary) {
					return &root["plugin"];
				}
			}
			return &root;
		}

		void FinishName(AeronConfig& config)
		{
			if (config.name.empty()) {
				config.name = "AeronPlugin";
				return;
			}
			if (!IsLibraryName(config.name)) {
				throw std::runtime_error("Aeron plugin name must be AeronPlugin or libAeronPlugin");
			}
		}

		void ApplyCommonFields(const Json& node, AeronConfig& config, bool server)
		{
			if (!node.is_object()) {
				throw std::runtime_error("Aeron: configuration must be a JSON object");
			}
			if (node.contains("name")) {
				if (!node["name"].is_string() || node["name"].get<std::string>().empty()) {
					throw std::runtime_error("Aeron: invalid name");
				}
				config.name = node["name"].get<std::string>();
			}

			if (node.contains("endpoint")) {
				config.endpoint = OptionalString(node, "endpoint", config.endpoint);
			}
			RequireEndpoint(config.endpoint, "endpoint");

			if (!server && node.contains("replyEndpoint")) {
				config.replyEndpoint = OptionalString(node, "replyEndpoint", config.replyEndpoint);
			}
			if (!server) {
				RequireEndpoint(config.replyEndpoint, "replyEndpoint");
			}

			config.requestStream = OptionalStream(node, "requestStream", config.requestStream);
			config.replyStream = OptionalStream(node, "replyStream", config.replyStream);
			config.rpcTimeoutMs = OptionalTimeout(node, config.rpcTimeoutMs);
		}
	}

	std::string ChannelForEndpoint(const std::string& endpoint)
	{
		// 4 MiB term: Aeron's max message is one eighth of the term (512 KiB) and the file stays sparse.
		return "aeron:udp?endpoint=" + endpoint + "|term-length=4194304";
	}

	void ApplyClientConfig(
		const std::string& configSource,
		const std::string& host,
		unsigned short port,
		AeronConfig& config)
	{
		if (port != 0 && !host.empty()) {
			config.endpoint = host + ":" + std::to_string(port);
		}
		if (configSource.empty()) {
			RequireEndpoint(config.endpoint, "endpoint");
			RequireEndpoint(config.replyEndpoint, "replyEndpoint");
			return;
		}
		const std::optional<Json> parsed = ParseConfigSource(configSource);
		if (!parsed.has_value()) {
			throw std::runtime_error("Aeron client: configuration is not JSON");
		}
		ApplyCommonFields(*SelectConfig(*parsed), config, false);
		FinishName(config);
	}

	void ApplyServerConfig(const std::string& jsonSource, AeronConfig& config)
	{
		if (jsonSource.empty()) {
			throw std::runtime_error("Aeron server: empty configuration JSON");
		}
		const std::optional<Json> parsed = ParseConfigSource(jsonSource);
		if (!parsed.has_value()) {
			throw std::runtime_error("Aeron server: configuration is not JSON");
		}
		ApplyCommonFields(*SelectConfig(*parsed), config, true);
		FinishName(config);
	}
}
