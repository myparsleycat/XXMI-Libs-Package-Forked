#include "Record.h"
#include "../ThirdPartyLibs/nlohmann/json.hpp"
#include <algorithm>

namespace ShaderFingerprint {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Interface, location, mask, scalar, semantic, index)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_ONLY_SERIALIZE(Resource, kind, dimension, space, slot, bytes, used, dynamic)
inline void from_json(const nlohmann::json &document, Resource &resource)
{
	document.at("kind").get_to(resource.kind);
	document.at("dimension").get_to(resource.dimension);
	document.at("space").get_to(resource.space);
	document.at("slot").get_to(resource.slot);
	document.at("bytes").get_to(resource.bytes);
	if (!document.at("used").is_null())
		resource.used = document.at("used").get<uint32_t>();
	if (!document.at("dynamic").is_null())
		resource.dynamic = document.at("dynamic").get<bool>();
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Features, format, stage, inputs, outputs, resources, operations,
	samples, discards, resources_known, specialized)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Record, id, hash, entry, features)

std::string Encode(const Record &record)
{
	nlohmann::json document = record;
	document["version"] = 1;
	return document.dump();
}

std::optional<Record> Decode(std::string_view text)
{
	if (text.size() > MaxRecordBytes)
		return {};
	try {
		auto document = nlohmann::json::parse(text);
		if (document.at("version") != 1)
			return {};
		auto record = document.get<Record>();
		auto &f = record.features;
		if (!record.id || f.format > Format::SPIRV || f.stage > Stage::Compute ||
			(f.format == Format::SPIRV) != !record.entry.empty() || record.entry.contains('\0') ||
			f.operations.empty() || f.discards > f.operations.size() || f.samples > f.operations.size())
			return {};
		for (const auto *fields : {&f.inputs, &f.outputs}) {
			if (!std::ranges::is_sorted(*fields))
				return {};
			for (const auto &field : *fields)
				if (field.scalar > Scalar::Unsigned || field.mask > 15 || (!field.mask && field.scalar != Scalar::Unknown))
					return {};
		}
		if (!std::ranges::is_sorted(f.resources))
			return {};
		for (const auto &resource : f.resources)
			if (resource.kind > Kind::Storage || resource.dimension > Dimension::CubeArray)
				return {};
		// The JSON decoder accepts narrowing numeric conversions and duplicate keys.
		if (Encode(record) != text)
			return {};
		return record;
	} catch (const nlohmann::json::exception &) {
		return {};
	}
}

std::string Token(const Features &features)
{
	const auto bytes = nlohmann::json::to_cbor(features);
	std::string token = "sfc1-";
	constexpr char hex[] = "0123456789abcdef";
	token.reserve(token.size() + 2 * bytes.size());
	for (auto byte : bytes) {
		token += hex[byte >> 4];
		token += hex[byte & 15];
	}
	return token;
}

}
