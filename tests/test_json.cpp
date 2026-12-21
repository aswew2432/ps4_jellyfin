#include "../src/core/json.h"

#include <cassert>
#include <cstdint>
#include <limits>
#include <string>

int main() {
	std::string error;
	Json value = Json::parse(R"({"name":"Jellyfin","ok":true,"n":42,"nested":[null,"x"]})", &error);
	assert(value.is_object() && error.empty());
	assert(value["name"].as_string("") == "Jellyfin");
	assert(value["ok"].as_bool(false));
	assert(value["n"].as_int(-1) == 42);
	assert(value["nested"].is_array() && value["nested"].size() == 2);

	value.set("new", Json("value"));
	assert(value["new"].as_string("") == "value");
	assert(Json::parse(value.dump()).is_object());

	const Json surrogate = Json::parse(R"("\uD83D\uDE00")", &error);
	assert(surrogate.is_string() && surrogate.as_string().size() == 4);
	assert(Json::parse(R"("\uD800")", &error).is_null() && !error.empty());

	const char *invalid[] = { "01", "-", "1.", "1e", "[1,]", "{\"a\":1,}", "true false", "\"raw\nnewline\"" };
	for (const char *text : invalid) {
		error.clear();
		assert(Json::parse(text, &error).is_null());
		assert(!error.empty());
	}

	assert(Json(1e40).as_int(7) == 7);
	assert(Json(-9223372036854775808.0).as_int(7) == std::numeric_limits<int64_t>::min());
	assert(Json(9223372036854775808.0).as_int(7) == 7);
	assert(Json(1e40).as_number(-2) == 1e40);

	std::string too_long = "\"" + std::string(64 * 1024 + 1, 'x') + "\"";
	error.clear();
	assert(Json::parse(too_long, &error).is_null() && !error.empty());

	std::string too_deep(70, '[');
	too_deep += '0';
	too_deep.append(70, ']');
	error.clear();
	assert(Json::parse(too_deep, &error).is_null() && !error.empty());
	return 0;
}
