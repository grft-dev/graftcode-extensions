#include "ZevioMoney.h"

#include <cmath>
#include <stdexcept>

using json = nlohmann::json;

namespace PaymentZevio {
	long long ZevioMoney::toMinor(const json& value) {
		if (value.is_number_integer()) return value.get<long long>() * 100;
		if (value.is_number()) return std::llround(value.get<double>() * 100.0);
		if (value.is_string()) {
			const std::string s = value.get<std::string>();
			const auto dot = s.find('.');
			std::string frac = dot == std::string::npos ? "" : s.substr(dot + 1);
			while (frac.size() < 2) frac += '0';
			return std::stoll(s.substr(0, dot)) * 100 + std::stoll(frac.substr(0, 2));
		}
		throw std::runtime_error("amount is not a number");
	}

	std::string ZevioMoney::formatMinor(long long minor) {
		std::string frac = std::to_string(minor % 100);
		if (frac.size() < 2) frac = "0" + frac;
		return std::to_string(minor / 100) + "." + frac;
	}
}