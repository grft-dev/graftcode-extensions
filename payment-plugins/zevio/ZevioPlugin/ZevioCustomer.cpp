#include "ZevioCustomer.h"

#include <algorithm>
#include <cctype>

using json = nlohmann::json;

namespace PaymentZevio {
	std::string ZevioCustomer::lower(std::string text) {
		std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	std::string ZevioCustomer::firstString(const json& data, std::initializer_list<const char*> keys) {
		for (const char* key : keys)
			if (data.contains(key) && data[key].is_string() && !data[key].get<std::string>().empty())
				return data[key].get<std::string>();
		return "";
	}

	json ZevioCustomer::build(const json& request, const std::string& defaultEmail, const std::string& defaultLanguage) {
		const json noData = json::object();
		const json& data = request.contains("providerData") && request["providerData"].is_object() ? request["providerData"] : noData;
		const json& customerIn = data.contains("customer") && data["customer"].is_object() ? data["customer"] : noData;

		std::string email = firstString(customerIn, { "email" });
		if (email.empty()) email = firstString(data, { "customerEmail" });
		if (email.empty()) email = defaultEmail;
		if (email.empty()) return json(nullptr);

		json customer = json::object();
		customer["email"] = email;
		for (const char* key : { "firstName", "lastName" }) {
			const std::string value = firstString(customerIn, { key });
			if (!value.empty()) customer[key] = value;
		}
		std::string language = firstString(customerIn, { "language" });
		if (language.empty()) language = defaultLanguage;
		if (!language.empty()) customer["language"] = lower(language);
		return customer;
	}
}
