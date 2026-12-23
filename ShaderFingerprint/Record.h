#pragma once

#include "Features.h"

namespace ShaderFingerprint {

struct Record {
	uint64_t id, hash;
	std::string entry;
	Features features;
	bool operator==(const Record &) const = default;
};

constexpr size_t MaxRecordBytes = 4 * 1024 * 1024;

std::string Encode(const Record &record);
std::optional<Record> Decode(std::string_view text);
std::string Token(const Features &features);

}
