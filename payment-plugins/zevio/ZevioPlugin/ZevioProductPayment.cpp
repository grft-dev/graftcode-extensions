#include "ZevioProductPayment.h"

#include "ZevioMoney.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <stdexcept>

using json = nlohmann::json;

namespace PaymentZevio {
	namespace {
		constexpr int kFallbackExpiresMinutes = 60;
		constexpr long long kNetSearchWindow = 3;
	}

	std::string ZevioProductPayment::lower(std::string text) {
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	std::string ZevioProductPayment::firstString(const json& data, std::initializer_list<const char*> keys) {
		for (const char* key : keys)
			if (data.contains(key) && data[key].is_string() && !data[key].get<std::string>().empty())
				return data[key].get<std::string>();
		return "";
	}

	long long ZevioProductPayment::vatMinor(long long netMinor, double taxRatePercent) {
		return std::llround(static_cast<double>(netMinor) * taxRatePercent / 100.0);
	}

	long long ZevioProductPayment::netMinorForGross(long long grossMinor, double taxRatePercent) {
		const long long approx = std::llround(static_cast<double>(grossMinor) / (1.0 + taxRatePercent / 100.0));
		// net + VAT never decreases when net grows, so the first net that reaches the gross is the closest one.
		for (long long net = std::max<long long>(1, approx - kNetSearchWindow); net <= approx + kNetSearchWindow; ++net)
			if (net + vatMinor(net, taxRatePercent) >= grossMinor) return net;
		return approx + kNetSearchWindow;
	}

	int ZevioProductPayment::minutesUntil(const std::string& isoUtc, int fallbackMinutes) {
		if (isoUtc.size() < 19) return fallbackMinutes;
		try {
			std::tm tm{};
			tm.tm_year = std::stoi(isoUtc.substr(0, 4)) - 1900;
			tm.tm_mon = std::stoi(isoUtc.substr(5, 2)) - 1;
			tm.tm_mday = std::stoi(isoUtc.substr(8, 2));
			tm.tm_hour = std::stoi(isoUtc.substr(11, 2));
			tm.tm_min = std::stoi(isoUtc.substr(14, 2));
			tm.tm_sec = std::stoi(isoUtc.substr(17, 2));
#ifdef _WIN32
			const std::time_t expires = _mkgmtime(&tm);
#else
			const std::time_t expires = timegm(&tm);
#endif
			const long long seconds = static_cast<long long>(expires) - static_cast<long long>(std::time(nullptr));
			return static_cast<int>(std::max<long long>(1, (seconds + 59) / 60));
		}
		catch (const std::exception&) {
			return fallbackMinutes;
		}
	}

	json ZevioProductPayment::buildBody(const json& request, const Defaults& defaults) {
		const json noData = json::object();
		const json& data = request.contains("providerData") && request["providerData"].is_object() ? request["providerData"] : noData;

		std::string title = firstString(data, { "title", "name" });
		if (title.empty()) title = request.value("description", "");
		if (title.empty()) throw std::runtime_error("product title is missing (providerData.title or description)");

		if (!request.contains("amount")) throw std::runtime_error("amount is missing");
		const long long grossMinor = ZevioMoney::toMinor(request["amount"]);
		if (grossMinor <= 0) throw std::runtime_error("amount must be greater than zero");

		const std::string currency = lower(request.value("currency", ""));
		if (currency.size() != 3) throw std::runtime_error("currency must be a 3-letter code");

		double taxRate = defaults.taxRate;
		if (data.contains("taxRate")) {
			if (!data["taxRate"].is_number()) throw std::runtime_error("taxRate must be a number");
			taxRate = data["taxRate"].get<double>();
		}
		if (taxRate < 0.0 || taxRate > 100.0) throw std::runtime_error("taxRate must be between 0 and 100");

		const long long netMinor = netMinorForGross(grossMinor, taxRate);

		json body = json::object();
		body["title"] = title;
		body["amount"] = static_cast<double>(netMinor) / 100.0;
		if (taxRate == std::floor(taxRate)) body["taxRate"] = static_cast<long long>(taxRate);
		else body["taxRate"] = taxRate;
		body["currency"] = currency;

		const json noCustomer = json::object();
		const json& customerIn = data.contains("customer") && data["customer"].is_object() ? data["customer"] : noCustomer;
		std::string email = firstString(customerIn, { "email" });
		if (email.empty()) email = firstString(data, { "customerEmail" });
		if (email.empty()) email = defaults.customerEmail;
		json customer = json::object();
		customer["email"] = email;
		for (const char* key : { "firstName", "lastName" }) {
			const std::string value = firstString(customerIn, { key });
			if (!value.empty()) customer[key] = value;
		}
		std::string language = firstString(customerIn, { "language" });
		if (language.empty()) language = defaults.language;
		if (!language.empty()) customer["language"] = lower(language);
		body["customer"] = customer;

		body["expiresInMinutes"] = minutesUntil(request.value("expiresAt", ""), kFallbackExpiresMinutes);

		std::string successUrl = firstString(data, { "successUrl" });
		if (successUrl.empty()) successUrl = defaults.successUrl;
		if (!successUrl.empty()) body["successUrl"] = successUrl;
		std::string cancelUrl = firstString(data, { "cancelUrl" });
		if (cancelUrl.empty()) cancelUrl = defaults.cancelUrl;
		if (!cancelUrl.empty()) body["cancelUrl"] = cancelUrl;

		for (const char* key : { "shipping", "paymentMethods", "ui", "resultPages", "checkoutCollection" })
			if (data.contains(key) && data[key].is_object()) body[key] = data[key];

		// Merchant metadata first, then the Gateway's keys (they win). challenge_id is what verify searches for.
		json metadata = json::object();
		if (data.contains("metadata") && data["metadata"].is_object()) metadata = data["metadata"];
		if (request.contains("metadata") && request["metadata"].is_object())
			for (auto& [key, value] : request["metadata"].items()) metadata[key] = value;
		metadata["challenge_id"] = request.value("sessionRef", "");
		const std::string reference = request.value("reference", "");
		if (!reference.empty() && !metadata.contains("reference")) metadata["reference"] = reference;
		body["metadata"] = metadata;
		return body;
	}
}