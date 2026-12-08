// payment.zevio – native payment provider plugin for Graftcode Gateway (C ABI: PaymentProviderAbi.h).
//
// Knows only Zevio (https://api.<env>.zevio.io/api/v1, Bearer API key):
//  - quote (GG pricing mode "offer", the default): offer key (config "offers") or direct qrId -> GET /qr/{qrId},
//    must be ACTIVE; returns its gross price (totalAmount), currency and title. The price lives only in Zevio.
//  - createSession: offer-based checkout link. Reference -> offer qrId (config "offers" or a direct qr_ id).
//    In offer mode, does not GET /qr again (GG already took the price from Quote / the signed challenge)
//    and goes straight to POST /payments/{qrId}. In sdk mode, always GET /qr/{qrId} (fresh), requires the offer
//    to be ACTIVE with exactly the quoted price, then posts. POST body sets metadata.challenge_id = sessionRef.
//    Returns paymentUrl (destinationLink) and shortUrl (link).
//  - createSession, product payment (sdk mode, reference is not an offer): POST /payments with title, net amount and taxRate
//    computed from the quoted gross amount, customer, expiresInMinutes, successUrl/cancelUrl (config), metadata.challenge_id.
//    Returns paymentUrl (destinationLink) and shortUrl (link). Needs no offer in Zevio.
//  - verify: GET /payments (newest first, filtered by offer and creation time) and find the payment whose
//    metadata.challenge_id == sessionRef. SUCCESS = paid; PENDING/FAILED (or none yet) = pending; others = failed.
// Knows nothing about x402/MCP – that is Graftcode Gateway core. Never logs or returns the API key.

#include "PaymentProviderAbi.h"
#include "HttpClient.h"
#include "ZevioMoney.h"
#include "ZevioCustomer.h"
#include "ZevioProductPayment.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#define PAYMENT_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define PAYMENT_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

using json = nlohmann::json;
using namespace PaymentZevio;

namespace {
	constexpr const char* kPluginId = "payment.zevio";
	constexpr const char* kSandboxUrl = "https://api.sandbox.zevio.io/api/v1";

	char* dupString(const std::string& s) {
		char* out = static_cast<char*>(std::malloc(s.size() + 1));
		if (!out) return nullptr;
		std::memcpy(out, s.data(), s.size());
		out[s.size()] = '\0';
		return out;
	}
	char* dupJson(const json& j) { return dupString(j.dump()); }

	std::string lower(std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}
	std::string upper(std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
		return s;
	}
	std::string urlEncode(const std::string& s) {
		static const char* hex = "0123456789ABCDEF";
		std::string out;
		for (unsigned char c : s) {
			if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
			else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
		}
		return out;
	}
	/** "2026-11-23T12:30:00Z" minus N seconds -> "2026-11-23T12:20:00.000Z" (Zevio 'from' filter). */
	std::string isoMinus(const std::string& iso, long long seconds) {
		std::tm tm{};
		if (iso.size() < 19) return "";
		tm.tm_year = std::stoi(iso.substr(0, 4)) - 1900;
		tm.tm_mon = std::stoi(iso.substr(5, 2)) - 1;
		tm.tm_mday = std::stoi(iso.substr(8, 2));
		tm.tm_hour = std::stoi(iso.substr(11, 2));
		tm.tm_min = std::stoi(iso.substr(14, 2));
		tm.tm_sec = std::stoi(iso.substr(17, 2));
#ifdef _WIN32
		std::time_t t = _mkgmtime(&tm);
#else
		std::time_t t = timegm(&tm);
#endif
		t -= static_cast<std::time_t>(seconds);
		std::tm out{};
#ifdef _WIN32
		gmtime_s(&out, &t);
#else
		gmtime_r(&t, &out);
#endif
		char buf[40];
		std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S.000Z", &out);
		return buf;
	}

	json validate(const json& config) {
		json errors = json::array();
		if (!config.is_object()) { errors.push_back("config must be an object"); return errors; }
		const std::string env = config.value("environment", "sandbox");
		if (env != "sandbox" && env != "production") errors.push_back("environment must be 'sandbox' or 'production'");
		if (env == "production" && config.value("apiUrl", "").empty())
			errors.push_back("environment 'production' requires an explicit apiUrl");
		if (!config.contains("apiKey") || !config["apiKey"].is_string() || config["apiKey"].get<std::string>().empty())
			errors.push_back("apiKey is required (use {\"secretRef\":\"env:ZEVIO_API_KEY\"} in the GG payment config)");
		// "offers" is optional: tools may name a Zevio offer id (qr_...) directly.
		if (config.contains("offers") && !config["offers"].is_object())
			errors.push_back("offers must map offer keys to Zevio offer ids, e.g. {\"haircut\":\"qr_...\"}");
		else if (config.contains("offers"))
			for (auto& [k, v] : config["offers"].items())
				if (!v.is_string() || v.get<std::string>().rfind("qr_", 0) != 0)
					errors.push_back("offers." + k + " must be a Zevio offer id (qr_...)");
		if (config.contains("productPayments") && !config["productPayments"].is_boolean())
			errors.push_back("productPayments must be true or false");
		if (config.contains("defaultTaxRate") && (!config["defaultTaxRate"].is_number() || config["defaultTaxRate"].get<double>() < 0.0 || config["defaultTaxRate"].get<double>() > 100.0))
			errors.push_back("defaultTaxRate must be a number between 0 and 100");
		for (const char* urlKey : { "successUrl", "cancelUrl" })
			if (config.contains(urlKey) && (!config[urlKey].is_string() || config[urlKey].get<std::string>().rfind("http", 0) != 0))
				errors.push_back(std::string(urlKey) + " must be an http(s) URL");
		return errors;
	}

	json errorResult(const std::string& code, const std::string& message) {
		return json{ {"ok", false}, {"error", { {"code", code}, {"message", message} }} };
	}

	/** Zevio error body is {"errorKey":"..."}; keep it short and never echo request headers. */
	std::string describe(const HttpResponse& r) {
		json body = json::parse(r.body, nullptr, false);
		std::string key = (!body.is_discarded() && body.is_object()) ? body.value("errorKey", "") : "";
		if (key.empty()) key = r.body.substr(0, 200);
		return "HTTP " + std::to_string(r.status) + " " + key;
	}
}

struct PaymentProviderInstance {
	std::unique_ptr<HttpClient> http;
	json offers;
	std::string customerEmail;
	std::string language;
	std::string environment;
	// Product payments (sdk mode, reference is not an offer): POST /payments with a caller-given title and amount.
	bool productPayments{ true };
	ZevioProductPayment::Defaults productDefaults;

	json getJson(const std::string& path) const {
		const HttpResponse r = http->send("GET", path, "");
		if (r.status < 200 || r.status >= 300) throw std::runtime_error("Zevio GET /" + path.substr(0, path.find('?')) + " -> " + describe(r));
		return json::parse(r.body);
	}

	/** Always a fresh GET /qr/{qrId}. */
	json readOffer(const std::string& qrId) const {
		return getJson("qr/" + urlEncode(qrId));
	}

	/** Offer key from config "offers", or a direct Zevio offer id (qr_...). Empty when unknown. */
	std::string resolveOffer(const std::string& key) const {
		if (offers.is_object() && offers.contains(key)) return offers[key].get<std::string>();
		if (key.rfind("qr_", 0) == 0) return key;
		return "";
	}

	/** Gross price of the offer (totalAmount includes VAT; amount is net). */
	static long long offerPriceMinor(const json& offer) {
		return ZevioMoney::toMinor(offer.contains("totalAmount") ? offer["totalAmount"] : offer["amount"]);
	}

	json quote(const json& req) const {
		const std::string key = req.value("offer", "");
		const std::string qrId = resolveOffer(key);
		if (qrId.empty())
			return errorResult("offer_not_configured", "No Zevio offer configured for '" + key + "' (add it to \"offers\" or use a qr_ id)");
		const json offer = readOffer(qrId);
		if (lower(offer.value("status", "")) != "active")
			return errorResult("offer_inactive", "Zevio offer " + qrId + " is not active");
		const long long priceMinor = offerPriceMinor(offer);
		const std::string currency = upper(offer.value("currency", ""));
		if (priceMinor <= 0 || currency.size() != 3)
			return errorResult("offer_invalid", "Zevio offer " + qrId + " has no valid price");
		return json{
			{"ok", true},
			{"amount", ZevioMoney::formatMinor(priceMinor)},
			{"currency", currency},
			{"description", offer.value("title", "")},
			{"reference", key},
			{"offerId", qrId}
		};
	}

	json createSession(const json& req) const {
		const std::string reference = req.value("reference", "");
		const std::string qrId = resolveOffer(reference);
		std::string pricingMode = lower(req.value("pricingMode", "offer"));
		if (pricingMode.empty()) pricingMode = "offer";
		// sdk mode and the reference is not an offer: the caller sets title and amount, no predefined offer is needed.
		if (qrId.empty() && pricingMode == "sdk" && productPayments)
			return createProductSession(req);
		if (qrId.empty())
			return errorResult("offer_not_configured", "No Zevio offer configured for reference '" + reference + "'");

		// "offer" (the default, including when pricingMode is missing or empty): GG already took the price from
		// Quote / its catalog — do not GET /qr again (avoids a second read and a later 402 failing if the provider
		// is briefly unavailable). "sdk" mode always fetches a fresh offer and checks.
		if (pricingMode != "offer") {
			const json offer = readOffer(qrId);
			if (lower(offer.value("status", "")) != "active")
				return errorResult("offer_inactive", "Zevio offer " + qrId + " is not active");
			const long long offerMinor = offerPriceMinor(offer);
			const std::string offerCurrency = upper(offer.value("currency", ""));
			const long long quoteMinor = ZevioMoney::toMinor(req["amount"]);
			if (offerMinor != quoteMinor || offerCurrency != upper(req.value("currency", "")))
				return errorResult("price_mismatch", "Zevio offer " + qrId + " costs " + ZevioMoney::formatMinor(offerMinor) + " " + offerCurrency
					+ ", the merchant quoted " + ZevioMoney::formatMinor(quoteMinor) + " " + upper(req.value("currency", "")));
		}

		json metadata = req.value("metadata", json::object());
		metadata["challenge_id"] = req.value("sessionRef", "");
		json body{
			{"activationLink", false},
			{"metadata", metadata}
		};
		const json customer = ZevioCustomer::build(req, customerEmail, language);
		if (!customer.is_null()) body["customer"] = customer;
		const HttpResponse r = http->send("POST", "payments/" + urlEncode(qrId), body.dump());
		if (r.status < 200 || r.status >= 300)
			return errorResult("zevio_error", "POST /payments/" + qrId + " -> " + describe(r));
		const json created = json::parse(r.body);
		const std::string link = created.value("link", "");
		const std::string destination = created.value("destinationLink", "");
		if (link.empty() && destination.empty())
			return errorResult("zevio_error", "Zevio returned no payment link");
		return json{
			{"ok", true},
			{"scheme", "zevio-checkout"},
			{"sessionId", req.value("sessionRef", "")},
			{"offerId", qrId},
			{"paymentUrl", destination.empty() ? link : destination},
			{"shortUrl", link.empty() ? destination : link}
		};
	}

	/** Product payment: POST /payments (hosted page, no offer). Zevio creates the payment record only when the payer pays. */
	json createProductSession(const json& req) const {
		json body;
		try { body = ZevioProductPayment::buildBody(req, productDefaults); }
		catch (const std::exception& e) { return errorResult("invalid_product_payment", e.what()); }
		const HttpResponse r = http->send("POST", "payments", body.dump());
		if (r.status < 200 || r.status >= 300)
			return errorResult("zevio_error", "POST /payments -> " + describe(r));
		const json created = json::parse(r.body);
		const std::string link = created.value("link", "");
		const std::string destination = created.value("destinationLink", "");
		if (link.empty() && destination.empty())
			return errorResult("zevio_error", "Zevio returned no payment link");
		return json{
			{"ok", true},
			{"scheme", "zevio-checkout"},
			{"sessionId", req.value("sessionRef", "")},
			{"paymentUrl", destination.empty() ? link : destination},
			{"shortUrl", link.empty() ? destination : link}
		};
	}

	json verify(const json& req) const {
		const std::string sessionRef = req.value("sessionRef", "");
		std::string url = "payments?limit=100&sortBy=createdAt&sortOrder=desc";
		// Offer payments are narrowed by qrId. A product payment has no offer (reference is not an offer), so the list is
		// only narrowed by creation time; the payment is still found by metadata.challenge_id below.
		const std::string qrId = resolveOffer(req.value("reference", ""));
		if (!qrId.empty()) url += "&qrId=" + urlEncode(qrId);
		const std::string from = isoMinus(req.value("issuedAt", ""), 600);
		if (!from.empty()) url += "&from=" + urlEncode(from);

		json list;
		try { list = getJson(url); }
		catch (const std::exception& e) {
			return json{ {"status", "failed"}, {"error", "provider_unavailable"}, {"detail", e.what()} };
		}
		const json* items = nullptr;
		if (list.is_array()) items = &list;
		else for (const char* key : { "payments", "items", "data" })
			if (list.contains(key) && list[key].is_array()) { items = &list[key]; break; }
		if (!items) return json{ {"status", "failed"}, {"error", "provider_unavailable"}, {"detail", "Unexpected GET /payments response"} };

		// Zevio has no "link status": each attempt is a payment. SUCCESS wins, otherwise the newest attempt.
		const json* newest = nullptr;
		for (const auto& p : *items) {
			if (!p.is_object() || !p.contains("metadata") || !p["metadata"].is_object()) continue;
			if (p["metadata"].value("challenge_id", "") != sessionRef) continue;
			if (lower(p.value("status", "")) == "success") { newest = &p; break; }
			if (!newest) newest = &p;
		}
		if (!newest)
			return json{ {"status", "pending"}, {"detail", "Zevio has no payment for this challenge yet - pay at paymentUrl."} };
		const std::string status = lower(newest->value("status", ""));
		if (status == "pending" || status == "failed")
			return json{ {"status", "pending"}, {"detail", "Zevio payment status is " + status + " - finish (or retry) the payment at paymentUrl."} };
		if (status != "success")
			return json{ {"status", "failed"}, {"error", "payment_not_completed:" + status}, {"detail", "Zevio payment status is " + status} };

		const long long paidMinor = ZevioMoney::toMinor(newest->contains("totalAmount") ? (*newest)["totalAmount"] : (*newest)["amount"]);
		const std::string currency = upper(newest->value("currency", ""));
		if (currency != upper(req.value("currency", "")))
			return json{ {"status", "failed"}, {"error", "currency_mismatch"}, {"detail", "Paid in " + currency} };
		if (paidMinor < ZevioMoney::toMinor(req["amount"]))
			return json{ {"status", "failed"}, {"error", "amount_too_low"}, {"detail", "Paid " + ZevioMoney::formatMinor(paidMinor)} };
		return json{
			{"status", "paid"},
			{"paymentId", newest->value("paymentId", newest->value("id", ""))},
			{"amount", ZevioMoney::formatMinor(paidMinor)},
			{"currency", currency},
			{"settlementStatus", "Settled"},
			{"method", newest->value("method", "")}
		};
	}
};

PAYMENT_PLUGIN_EXPORT uint32_t PaymentProviderAbiVersion(void) { return GG_PAYMENT_PROVIDER_ABI_VERSION; }

PAYMENT_PLUGIN_EXPORT const char* PaymentProviderId(void) { return kPluginId; }

PAYMENT_PLUGIN_EXPORT char* PaymentProviderCapabilities(void) {
	return dupJson(json{
		{"id", kPluginId},
		{"provider", "zevio"},
		{"scheme", "zevio-checkout"},
		{"interactions", json::array({ "checkout_link" })},
		{"pricing", json::array({ "offer", "sdk" })},
		{"productPayments", true},
		{"currencies", json::array({ "PLN" })},
		{"verification", "poll"},
		{"webhooks", false},
		{"environments", json::array({ "sandbox", "production" })}
	});
}

PAYMENT_PLUGIN_EXPORT char* PaymentProviderConfigSchema(void) {
	return dupJson(json{
		{"$schema", "https://json-schema.org/draft/2020-12/schema"},
		{"type", "object"},
		{"required", json::array({ "apiKey" })},
		{"properties", {
			{"environment", { {"enum", json::array({ "sandbox", "production" })}, {"default", "sandbox"} }},
			{"apiUrl", { {"type", "string"}, {"description", "Override of the Zevio API base URL (required for production)"} }},
			{"apiKey", { {"type", "string"}, {"description", "Zevio API key (Bearer). Pass as secretRef in GG config; never logged."}, {"writeOnly", true} }},
			{"customerEmail", { {"type", "string"}, {"description", "Optional fallback payer e-mail, used only when the quote carries none (providerData.customer.email). No default: without any e-mail Zevio asks the payer on its payment page"} }},
			{"language", { {"enum", json::array({ "PL", "EN" })}, {"default", "PL"} }},
			{"timeoutMs", { {"type", "integer"}, {"default", 30000} }},
			{"productPayments", { {"type", "boolean"}, {"default", true},
				{"description", "In sdk pricing mode, a reference that is not an offer is paid as a product (POST /payments) with the quoted amount and description as title"} }},
			{"defaultTaxRate", { {"type", "number"}, {"minimum", 0}, {"maximum", 100}, {"default", 23},
				{"description", "VAT percent for product payments. The quoted amount is gross; Zevio is sent the net amount and this rate"} }},
			{"successUrl", { {"type", "string"}, {"pattern", "^https?://"}, {"description", "Where Zevio sends the payer after a product payment succeeds"} }},
			{"cancelUrl", { {"type", "string"}, {"pattern", "^https?://"}, {"description", "Where Zevio sends the payer after a product payment is cancelled"} }},
			{"offers", { {"type", "object"}, {"additionalProperties", { {"type", "string"}, {"pattern", "^qr_"} }},
				{"description", "Offer key (tool pricing.offer or sdk quote reference) -> Zevio offer qrId"} }}
		}}
	});
}

PAYMENT_PLUGIN_EXPORT char* PaymentProviderValidateConfig(const char* configJson) {
	const json config = json::parse(configJson ? configJson : "", nullptr, false);
	if (config.is_discarded()) return dupJson(json{ {"ok", false}, {"errors", json::array({ "config is not valid JSON" })} });
	const json errors = validate(config);
	return dupJson(errors.empty() ? json{ {"ok", true} } : json{ {"ok", false}, {"errors", errors} });
}

PAYMENT_PLUGIN_EXPORT PaymentProviderInstance* CreatePaymentProvider(const char* configJson, char** errorJson) {
	try {
		const json config = json::parse(configJson ? configJson : "");
		const json errors = validate(config);
		if (!errors.empty()) throw std::runtime_error(errors.dump());
		auto instance = std::make_unique<PaymentProviderInstance>();
		instance->environment = config.value("environment", "sandbox");
		const std::string baseUrl = config.value("apiUrl", "").empty() ? std::string(kSandboxUrl) : config.value("apiUrl", "");
		instance->http = std::make_unique<HttpClient>(baseUrl, config["apiKey"].get<std::string>(), config.value("timeoutMs", 30000));
		instance->offers = config.value("offers", json::object());
		instance->customerEmail = config.value("customerEmail", "");
		instance->language = config.value("language", "PL");
		instance->productPayments = config.value("productPayments", true);
		instance->productDefaults.customerEmail = instance->customerEmail;
		instance->productDefaults.language = instance->language;
		instance->productDefaults.successUrl = config.value("successUrl", "");
		instance->productDefaults.cancelUrl = config.value("cancelUrl", "");
		instance->productDefaults.taxRate = config.value("defaultTaxRate", 23.0);
		return instance.release();
	}
	catch (const std::exception& e) {
		if (errorJson) *errorJson = dupJson(json{ {"error", e.what()} });
		return nullptr;
	}
}

PAYMENT_PLUGIN_EXPORT void DestroyPaymentProvider(PaymentProviderInstance* instance) {
	delete instance;
}

PAYMENT_PLUGIN_EXPORT char* PaymentProviderQuote(PaymentProviderInstance* instance, const char* requestJson) {
	try {
		if (!instance) return dupJson(errorResult("not_initialized", "provider instance is null"));
		return dupJson(instance->quote(json::parse(requestJson ? requestJson : "")));
	}
	catch (const std::exception& e) {
		return dupJson(errorResult("zevio_error", e.what()));
	}
}

PAYMENT_PLUGIN_EXPORT char* PaymentProviderCreateSession(PaymentProviderInstance* instance, const char* requestJson) {
	try {
		if (!instance) return dupJson(errorResult("not_initialized", "provider instance is null"));
		return dupJson(instance->createSession(json::parse(requestJson ? requestJson : "")));
	}
	catch (const std::exception& e) {
		return dupJson(errorResult("zevio_error", e.what()));
	}
}

PAYMENT_PLUGIN_EXPORT char* PaymentProviderVerify(PaymentProviderInstance* instance, const char* requestJson) {
	try {
		if (!instance) return dupJson(json{ {"status", "failed"}, {"error", "not_initialized"} });
		return dupJson(instance->verify(json::parse(requestJson ? requestJson : "")));
	}
	catch (const std::exception& e) {
		return dupJson(json{ {"status", "failed"}, {"error", "provider_unavailable"}, {"detail", e.what()} });
	}
}

PAYMENT_PLUGIN_EXPORT void PaymentProviderFreeBuffer(void* buffer) {
	std::free(buffer);
}
