#pragma once

#include <utility>

#include "../../../../../DirectX11/desktop/Protocol.h"
#include "../../../../../ThirdPartyLibs/nlohmann/json.hpp"

using JsonValue = nlohmann::basic_json<nlohmann::ordered_map, std::vector, std::string, bool,
	int64_t, uint64_t, float>;

class JsonWriter {
	JsonValue *current;

	void write(const char *name, JsonValue value)
	{
		if (name)
			(*current)[name] = std::move(value);
		else
			current->push_back(std::move(value));
	}

	template <class F> void container(const char *name, JsonValue value, F fn)
	{
		JsonValue *parent = std::exchange(current, &value);
		fn();
		current = parent;
		write(name, std::move(value));
	}

public:
	explicit JsonWriter(JsonValue &root) : current(&root) {}

	void u8(const char *name, uint8_t value) { write(name, value); }
	void u16(const char *name, uint16_t value) { write(name, value); }
	void i16(const char *name, int16_t value) { write(name, value); }
	void u32(const char *name, uint32_t value) { write(name, value); }
	void u64(const char *name, uint64_t value) { write(name, value); }
	void i32(const char *name, int32_t value) { write(name, value); }
	void f32(const char *name, float value) { write(name, value); }
	void boolean(const char *name, bool value) { write(name, value); }
	void str(const char *name, const std::string &value) { write(name, value); }
	void check(bool) {}

	template <class F> void object(const char *name, F fn)
	{
		container(name, JsonValue::object(), fn);
	}

	template <class F> void optional(const char *name, bool present, F fn)
	{
		if (present)
			fn();
		else
			write(name, nullptr);
	}

	template <class F> void conditional(const char *name, bool present, F fn) { optional(name, present, fn); }

	template <class T, class F> void list(const char *name, int, size_t, std::vector<T> &values, F fn)
	{
		fixed(name, values.data(), values.size(), fn);
	}

	template <class T, class F> void fixed(const char *name, T *values, size_t size, F fn)
	{
		container(name, JsonValue::array(), [&] {
			for (size_t i = 0; i < size; i++)
				fn(values[i]);
		});
	}
};

template <class M> JsonValue ToJson(M &message)
{
	JsonValue value = JsonValue::object();
	JsonWriter writer(value);
	DesktopProtocol::Serialize(writer, message);
	return value;
}
