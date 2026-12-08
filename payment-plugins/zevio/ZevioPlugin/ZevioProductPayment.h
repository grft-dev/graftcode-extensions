#pragma once

#include <nlohmann/json.hpp>

#include <initializer_list>
#include <string>

namespace PaymentZevio {
	/**
	 * Product payment: a payment for an amount and title given by the caller, not for a predefined Zevio offer (qrId).
	 * Builds the body of POST /payments (hosted payment page). Zevio's "amount" there is NET; the payer pays
	 * net + VAT (taxRate), while Graftcode Gateway quotes and verifies the GROSS amount.
	 */
	class ZevioProductPayment {
	public:
		/** Plugin configuration used when the request does not carry its own values. */
		struct Defaults {
			std::string customerEmail; // plugin config; empty when the operator did not set one
			std::string language;
			std::string successUrl;
			std::string cancelUrl;
			double taxRate{ 23.0 };
		};

		/**
		 * createSession request from Graftcode Gateway -> POST /payments body.
		 * Reads sessionRef, amount (gross), currency, description, expiresAt, metadata and the optional "providerData"
		 * object (title, name, taxRate, customer, customerEmail, successUrl, cancelUrl, metadata, shipping,
		 * paymentMethods, ui, resultPages, checkoutCollection). Recurring, promotions and additionalCharges are never
		 * forwarded because they would change the amount that is charged.
		 * Throws std::runtime_error with a message that names the field only (never its value).
		 */
		static nlohmann::json buildBody(const nlohmann::json& request, const Defaults& defaults);

		/** VAT in minor units for a net amount, rounded half up. */
		static long long vatMinor(long long netMinor, double taxRatePercent);

		/** Smallest net amount (minor units) whose net + VAT is at least grossMinor (exactly grossMinor when possible). */
		static long long netMinorForGross(long long grossMinor, double taxRatePercent);

		/** Whole minutes from now until an ISO UTC time ("2026-11-23T13:00:00Z"), at least 1; fallbackMinutes when unparsable. */
		static int minutesUntil(const std::string& isoUtc, int fallbackMinutes);

	private:
		static std::string lower(std::string text);
		/** First non-empty string among data[keys...]; empty when none. */
		static std::string firstString(const nlohmann::json& data, std::initializer_list<const char*> keys);
	};
}