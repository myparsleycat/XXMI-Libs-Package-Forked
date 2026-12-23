#include "Record.h"
#include "../ThirdPartyLibs/nlohmann/json.hpp"
#include <algorithm>

namespace ShaderFingerprint {

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Interface, location, mask, scalar, semantic, index, active)
inline void to_json(nlohmann::json &document, const Resource &resource)
{
	document = {{"kind", resource.kind}, {"dimension", resource.dimension}, {"space", resource.space},
		{"slot", resource.slot}, {"bytes", resource.bytes}, {"used", resource.used}, {"dynamic", resource.dynamic}};
	if (resource.sampler_mode != ShaderSamplers::None)
		document["sampler_mode"] = resource.sampler_mode;
}

inline void from_json(const nlohmann::json &document, Resource &resource)
{
	document.at("kind").get_to(resource.kind);
	document.at("dimension").get_to(resource.dimension);
	document.at("space").get_to(resource.space);
	document.at("slot").get_to(resource.slot);
	document.at("bytes").get_to(resource.bytes);
	resource.sampler_mode = document.value("sampler_mode", ShaderSamplers::None);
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
				if (field.scalar > Scalar::Unsigned || field.mask > 15 || (field.active & ~field.mask) || (!field.mask && field.scalar != Scalar::Unknown))
					return {};
		}
		if (!std::ranges::is_sorted(f.resources))
			return {};
		for (const auto &resource : f.resources)
			if (resource.kind > Kind::Storage || resource.dimension > Dimension::CubeArray ||
				resource.sampler_mode > ShaderSamplers::Mono ||
				(resource.sampler_mode != ShaderSamplers::None && (resource.kind != Kind::Sampler || f.format == Format::SPIRV)))
				return {};
		// The JSON decoder accepts narrowing numeric conversions and duplicate keys.
		if (Encode(record) != text)
			return {};
		return record;
	} catch (const nlohmann::json::exception &) {
		return {};
	}
}

}
