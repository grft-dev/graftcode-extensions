// Unit tests of the payer e-mail rules (no network, no Zevio). Build with -DZEVIO_BUILD_TESTS=ON and run payment_zevio_tests.
#include "ZevioCustomer.h"
#include "ZevioProductPayment.h"

#include <iostream>
#include <string>

using json = nlohmann::json;
using PaymentZevio::ZevioCustomer;
using PaymentZevio::ZevioProductPayment;

namespace {
	int failures = 0;

	void expect(bool condition, const std::string& message) {
		if (!condition) {
			std::cerr << "FAILED: " << message << '\n';
			++failures;
		}
	}
}

int main() {
	const json withEmail = json::parse(R"({"providerData":{"customer":{"email":"payer@example.com","firstName":"Anna","lastName":"Nowak"}}})");
	const json customer = ZevioCustomer::build(withEmail, "", "PL");
	expect(customer["email"] == "payer@example.com", "e-mail comes from providerData.customer.email");
	expect(customer["firstName"] == "Anna" && customer["lastName"] == "Nowak", "names come from providerData.customer");
	expect(customer["language"] == "pl", "language falls back to the config language (lower case)");

	const json flat = json::parse(R"({"providerData":{"customerEmail":"flat@example.com"}})");
	expect(ZevioCustomer::build(flat, "", "")["email"] == "flat@example.com", "providerData.customerEmail is accepted");

	expect(ZevioCustomer::build(withEmail, "config@example.com", "PL")["email"] == "payer@example.com", "the quote e-mail wins over the config e-mail");
	expect(ZevioCustomer::build(json::object(), "config@example.com", "PL")["email"] == "config@example.com", "the config e-mail is the fallback");

	const json none = ZevioCustomer::build(json::object(), "", "PL");
	expect(none.is_null(), "no e-mail anywhere gives no customer (no invented address)");

	const ZevioProductPayment::Defaults defaults;
	const json request = json::parse(R"({"sessionRef":"c1","amount":"49.99","currency":"PLN","description":"Mug x1"})");
	const json bodyWithout = ZevioProductPayment::buildBody(request, defaults);
	expect(!bodyWithout.contains("customer"), "a product payment without any e-mail is sent without customer");
	expect(bodyWithout.dump().find("example.com") == std::string::npos, "no placeholder e-mail in the request body");

	json requestWithEmail = request;
	requestWithEmail["providerData"] = json::parse(R"({"customer":{"email":"payer@example.com"}})");
	const json bodyWith = ZevioProductPayment::buildBody(requestWithEmail, defaults);
	expect(bodyWith["customer"]["email"] == "payer@example.com", "a product payment carries the e-mail from the quote");

	if (failures != 0) {
		std::cerr << failures << " ZevioCustomer test(s) failed\n";
		return 1;
	}
	std::cout << "ZevioCustomer tests passed\n";
	return 0;
}
