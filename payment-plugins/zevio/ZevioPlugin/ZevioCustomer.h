#pragma once

#include <nlohmann/json.hpp>

#include <initializer_list>
#include <string>

namespace PaymentZevio {
	/**
	 * The "customer" object of a Zevio payment request. There is no made-up default e-mail: a payment is attributed
	 * to a customer only when a real e-mail is known.
	 */
	class ZevioCustomer {
	public:
		ZevioCustomer() = delete;
		~ZevioCustomer() = delete;
		ZevioCustomer(const ZevioCustomer&) = delete;
		ZevioCustomer& operator=(const ZevioCustomer&) = delete;

		/**
		 * E-mail, in this order: request.providerData.customer.email, request.providerData.customerEmail,
		 * defaultEmail (the plugin config "customerEmail", empty unless the operator set it).
		 * Also takes firstName and lastName from providerData.customer, and language from providerData.customer.language
		 * or defaultLanguage (lower case).
		 * Returns null JSON when no e-mail is known. Zevio then asks the payer for the e-mail on its payment page,
		 * so the request is sent without "customer" instead of with an invented address.
		 */
		static nlohmann::json build(const nlohmann::json& request, const std::string& defaultEmail, const std::string& defaultLanguage);

	private:
		static std::string lower(std::string text);
		/** First non-empty string among data[keys...]; empty when none. */
		static std::string firstString(const nlohmann::json& data, std::initializer_list<const char*> keys);
	};
}
