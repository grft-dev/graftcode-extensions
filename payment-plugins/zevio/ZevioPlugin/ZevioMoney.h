#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace PaymentZevio {
	/** Money helpers for Zevio JSON. Zevio amounts are decimals in major units (49.99), internally we use minor units (4999). */
	class ZevioMoney {
	public:
		/** JSON number or decimal string -> minor units (grosze). Throws std::runtime_error when the value is not a number. */
		static long long toMinor(const nlohmann::json& value);

		/** Minor units -> decimal string with two digits, e.g. 4999 -> "49.99". */
		static std::string formatMinor(long long minor);
	};
}