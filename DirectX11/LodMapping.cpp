#include "LodMapping.h"
#include "LodDiscovery.h"
#include "LodDatabase.h"
#include "Globals.h"
#include "IniHandler.h"
#include "Input.h"
#include "Overlay.h"
#include "ResourceLoading.h"
#include "FrameCapture.h"
#include "dx12/Dx12Common.h"
#include "dx12/RayScene.h"
#include "../ThirdPartyLibs/nlohmann/json.hpp"
#include <charconv>
#include <ranges>
#include <mutex>

template<class Index>
static void include_indices(LodCapture::IndexRange &range, std::span<const uint8_t> bytes)
{
	for (size_t i = 0; i < bytes.size(); i += sizeof(Index)) {
		Index value;
		memcpy(&value, bytes.data() + i, sizeof(value));
		range.low = (std::min)(range.low, unsigned(value));
		range.high = (std::max)(range.high, unsigned(value));
	}
}

void LodCapture::IndexRange::append(std::span<const uint8_t> bytes, unsigned width)
{
	hash = crc32c_hw(hash, bytes.data(), bytes.size());
	if (width == 2)
		include_indices<uint16_t>(*this, bytes);
	else
		include_indices<uint32_t>(*this, bytes);
}

namespace LodMapping {
using LodCapture::BlendSample;
using LodCapture::IndexProbe;
using LodCapture::IndexRange;
using LodCapture::ProbeKey;
using LodCapture::Stream;
namespace {
using nlohmann::json;

struct Rule {
	TextureOverride *section;
	uint32_t hash;
	bool guarded = false, skip = false;
	const CustomResource *index = nullptr;
	std::map<unsigned, const CustomResource *> vertices;
	unsigned required = 0;
	bool compatible = false;
	bool instanced = false, caller = false;
	std::optional<Hint> target;
	const CustomResource *blend = nullptr;
	std::unique_ptr<CustomResource> remapped;
	std::map<const CustomResource *, std::vector<uint8_t>> packed;
	std::vector<unsigned> selected;
};

static std::unique_ptr<CustomResource> blend_buffer(const CustomResource *input, std::span<const uint8_t> data)
{
	auto buffer = std::make_unique<CustomResource>();
	buffer->initial_data = malloc(data.size());
	if (!buffer->initial_data)
		return {};
	buffer->initial_data_size = data.size();
	memcpy(buffer->initial_data, data.data(), data.size());
	buffer->name = input->name;
	buffer->override_type = input->override_type;
	buffer->override_stride = input->override_stride;
	buffer->override_format = input->override_format;
	return buffer;
}

bool prepare_blend(Rule &rule, const json &description, const FileContents &indices,
		unsigned width, unsigned first, unsigned count, int base)
{
	auto unique = [&](const CustomResource *input) {
		return std::ranges::count(rule.vertices, input, &std::pair<const unsigned, const CustomResource *>::second) == 1;
	};
	if (description.is_null()) {
		for (auto &[slot, input] : rule.vertices) {
			if ((input->override_stride != 8 && input->override_stride != 12) || !unique(input))
				continue;
			FileContents data;
			if (data.open(input->filename.c_str()) && data.identity.size <= (1u << 20) && data.read())
				rule.packed[input].assign(data.data, data.data + data.size);
		}
		if (rule.packed.empty())
			return true;
	}
	std::vector<unsigned> vertices;
	std::vector<bool> seen(rule.required);
	for (unsigned i = 0; i < count; ++i) {
		unsigned index = 0;
		memcpy(&index, indices.data + (first + i) * width, width);
		unsigned vertex = unsigned(int64_t(index) + base);
		if (!seen[vertex]) {
			vertices.push_back(vertex);
			seen[vertex] = true;
		}
	}
	if (description.is_null()) {
		rule.selected = std::move(vertices);
		return true;
	}
	auto *input = rule.vertices.at(description.at("slot").get<unsigned>());
	FileContents data;
	if (!unique(input) || !data.open(input->filename.c_str()) || data.identity.size > (64u << 20) || !data.read())
		return false;
	Palette source{description.at("source_rows").get<std::vector<uint32_t>>()};
	Palette target{description.at("target_rows").get<std::vector<uint32_t>>()};
	if (description.contains("source_poses") || description.contains("target_poses")) {
		description.at("source_poses").get_to(source.poses);
		description.at("target_poses").get_to(target.poses);
	}
	auto buffer = blend_buffer(input, {data.data, data.size});
	if (!buffer)
		return false;
	std::span bytes(static_cast<uint8_t *>(buffer->initial_data), data.size);
	using Dx12Ray::PackedBlend;
	auto format = description.at("format").get<std::string>();
	bool valid = (format == "u8x4" && input->override_stride == 8 && remap_blend<PackedBlend<4>>(bytes, vertices, source, target)) ||
		(format == "u8x4_unorm16" && input->override_stride == 12 && remap_blend<MixedBlend>(bytes, vertices, source, target)) ||
		(format == "u8x8" && input->override_stride == 16 && remap_blend<PackedBlend<8>>(bytes, vertices, source, target)) ||
		(format == "u16x4" && input->override_stride == 16 && remap_blend<PackedBlend<4, UINT16>>(bytes, vertices, source, target)) ||
		(format == "u16x8" && input->override_stride == 32 && remap_blend<PackedBlend<8, UINT16>>(bytes, vertices, source, target));
	if (!valid)
		return false;
	rule.blend = input;
	rule.remapped = std::move(buffer);
	return true;
}

static uint32_t read_hash(const json &field)
{
	const auto hash = field.get<std::string>();
	uint32_t value;
	auto parsed = std::from_chars(hash.data(), hash.data() + hash.size(), value, 16);
	if (parsed.ec != std::errc{} || parsed.ptr != hash.data() + hash.size() || !value)
		throw std::invalid_argument("invalid index hash");
	return value;
}

static Hint read_target(const json &mapping)
{
	auto first = mapping.at("first").get<int64_t>();
	auto count = mapping.at("count").get<int64_t>();
	if (!mapping.at("first").is_number_integer() || !mapping.at("count").is_number_integer() ||
			first < 0 || first >= UINT_MAX || count <= 0 || count > UINT_MAX - first)
		throw std::invalid_argument("invalid index range");
	return {read_hash(mapping.at("hash")), unsigned(first), unsigned(count)};
}

bool check_indices(Rule &rule, DrawCommand &draw)
{
	bool instanced = draw.type == DrawCommandType::DRAW_INDEXED_INSTANCED;
	rule.caller = draw.type == DrawCommandType::FROM_CALLER;
	rule.instanced = instanced || rule.caller;
	if ((!rule.instanced && draw.type != DrawCommandType::DRAW_INDEXED) || !rule.index || rule.required)
		return false;
	if (instanced) {
		auto *instances = draw.args[1].evaluatable->as_operand;
		auto *first = draw.args[4].evaluatable->as_operand;
		if (!instances || instances->type != ParamOverrideType::INSTANCE_COUNT ||
				!first || first->type != ParamOverrideType::FIRST_INSTANCE)
			return false;
	}
	float count, first, base;
	if (rule.caller) {
		if (rule.section->match_first_index.op != FuzzyMatchOp::EQUAL || rule.section->match_index_count.op != FuzzyMatchOp::EQUAL)
			return false;
		count = float(rule.section->match_index_count.val);
		first = float(rule.section->match_first_index.val);
		base = 0;
	} else if (!draw.args[0].static_evaluate(&count) || !draw.args[1 + instanced].static_evaluate(&first) ||
			!draw.args[2 + instanced].static_evaluate(&base))
		return false;
	if (!(count > 0 && count <= 16777216 && count == floorf(count)) ||
			!(first >= 0 && first <= 16777216 && first == floorf(first)) ||
			!(base >= -16777216 && base <= 16777216 && base == floorf(base)))
		return false;
	unsigned width = rule.index->override_format == DXGI_FORMAT_R16_UINT ? 2 :
		rule.index->override_format == DXGI_FORMAT_R32_UINT ? 4 : 0;
	FileContents data;
	if (!width || !data.open(rule.index->filename.c_str()) || data.identity.size > (128u << 20) ||
			(uint64_t(first) + unsigned(count)) * width > data.identity.size || !data.read())
		return false;
	for (unsigned i = 0; i < unsigned(count); ++i) {
		unsigned value = 0;
		memcpy(&value, data.data + (unsigned(first) + i) * width, width);
		int64_t vertex = int64_t(value) + int(base);
		if (vertex < 0 || vertex >= UINT_MAX)
			return false;
		rule.required = (std::max)(rule.required, unsigned(vertex) + 1);
	}
	for (auto &[slot, buffer] : rule.vertices) {
		FileContents vb;
		if (buffer->override_stride <= 0 || !vb.open(buffer->filename.c_str()) ||
				uint64_t(rule.required) * buffer->override_stride > vb.identity.size)
			return false;
	}
	std::string text;
	if (GetIniString(rule.section->ini_section.c_str(), L"lod_mapping", nullptr, &text)) {
		try {
			auto mapping = json::parse(text);
			rule.target = read_target(mapping);
			if (mapping.contains("blend"))
				return prepare_blend(rule, mapping.at("blend"), data, width, unsigned(first), unsigned(count), int(base));
		} catch (const std::exception &error) {
			LogInfo("Invalid LOD mapping [%S] (%s)\n", rule.section->ini_section.c_str(), error.what());
			return false;
		}
	}
	if (rule.required <= 131072)
		prepare_blend(rule, nullptr, data, width, unsigned(first), unsigned(count), int(base));
	return true;
}

bool passive(const CommandList &list, unsigned &budget, unsigned depth = 0)
{
	if (depth > MAX_COMMAND_LIST_RECURSION)
		return false;
	for (auto &entry : list.commands) {
		if (!budget--)
			return false;
		if (auto *run = dynamic_cast<RunExplicitCommandList *>(entry.get())) {
			if (!run->command_list_section || run->run_pre_and_post_together ||
					!passive(run->command_list_section->post_command_list, budget, depth + 1))
				return false;
			continue;
		}
		auto *branch = dynamic_cast<IfCommand *>(entry.get());
		if (!branch || !passive(*branch->true_commands_post, budget, depth + 1) ||
				!passive(*branch->false_commands_post, budget, depth + 1))
			return false;
	}
	return true;
}

bool scan(const CommandList &list, Rule &rule, unsigned &budget, unsigned depth = 0, bool allow_guard = true)
{
	if (depth > MAX_COMMAND_LIST_RECURSION || list.material_scope())
		return false;
	allow_guard = allow_guard && list.commands.size() == 1;
	for (const auto &entry : list.commands) {
		if (!budget--)
			return false;
		auto *command = entry.get();
		if (auto *branch = dynamic_cast<IfCommand *>(command)) {
			if (!allow_guard || !branch->false_commands_pre->commands.empty())
				return false;
			rule.guarded = true;
			return scan(*branch->true_commands_pre, rule, budget, depth + 1);
		}
		if (auto *run = dynamic_cast<RunExplicitCommandList *>(command)) {
			if (!run->command_list_section || run->run_pre_and_post_together ||
					!scan(run->command_list_section->command_list, rule, budget, depth + 1, allow_guard))
				return false;
		} else if (dynamic_cast<SkipCommand *>(command)) {
			rule.skip = true;
		} else if (auto *copy = dynamic_cast<ResourceCopyOperation *>(command)) {
			const auto *buffer = copy->src.StaticCustomResource();
			auto &dst = copy->dst;
			if (!buffer || buffer->filename.empty() || buffer->written_by_command_list || rule.required ||
					copy->src.pool_dynamic_index_expression || dst.slot_filter ||
					dst.evaluation_mode != ResourceCopyTargetEvaluationMode::RESOURCE ||
					buffer->override_type != CustomResourceType::BUFFER || buffer->override_byte_width != -1 ||
					copy->src.evaluation_mode != ResourceCopyTargetEvaluationMode::RESOURCE ||
					dst.slot_expression || dst.IsRange())
				return false;
			if (dst.type == ResourceCopyTargetType::INDEX_BUFFER && !rule.index)
				rule.index = buffer;
			else if (dst.type == ResourceCopyTargetType::VERTEX_BUFFER && !rule.vertices.contains(dst.slot))
				rule.vertices[dst.slot] = buffer;
			else
				return false;
		} else if (auto *draw = dynamic_cast<DrawCommand *>(command)) {
			if (!check_indices(rule, *draw))
				return false;
		} else {
			return false;
		}
	}
	return true;
}

struct Config {
	std::vector<Rule> rules;
	std::unordered_map<TextureOverride *, unsigned> ids;
	std::optional<std::pair<uint32_t, Hint>> selection;
};

struct Replacement {
	Rules ids;
	IndexRange range{};
	BlendSample blend;
	std::map<unsigned, std::shared_ptr<CustomResource>> buffers;
};

using Replacements = std::map<Part, Replacement>;
struct Snapshot {
	std::shared_ptr<Config> config;
	std::map<Context, Replacements> plans;
};

std::atomic<std::shared_ptr<const Snapshot>> published;
std::mutex mutex;
unsigned frame;
unsigned submitted_frame;
std::map<Context, Track> tracks;
std::map<Context, Observation> samples;
std::atomic<uint64_t> generation;
std::atomic<bool> precision;
Database database;
std::map<ProbeKey, std::weak_ptr<IndexProbe>> scheduled;
std::vector<std::shared_ptr<IndexProbe>> pending;
std::map<ProbeKey, IndexRange> completed;
unsigned probe_bytes, probe_peak;
uint64_t copied;
constexpr size_t max_contexts = 4096;
constexpr size_t max_parts = 32;
constexpr size_t max_events = 8192;
}

struct Event {
	Context context;
	Part part;
	const Config *config;
	uint64_t epoch;
	IndexRange range;
	BlendSample blend;
	const Replacement *plan = nullptr;
	Rules direct;
	bool conflict = false, replaced = false, executed = false, inactive = false;
	std::vector<std::pair<unsigned, uint64_t>> capacities;
};

struct Batch {
	uint64_t epoch;
	std::shared_ptr<const Snapshot> snapshot;
	std::vector<Event> events;
	std::map<const Replacements *, std::set<Part>> seen;
	std::vector<std::shared_ptr<IndexProbe>> probes;
	std::vector<std::shared_ptr<Batch>> children;
	std::map<std::pair<uint64_t, uint64_t>, Skin> skins;
	bool submitted = false;
};

namespace {
Batch *batch(Recording &list)
{
	auto epoch = generation.load();
	if (!list.automatic) {
		auto index = published.load();
		if (!index || epoch != generation.load())
			return nullptr;
		list.automatic = std::make_shared<Batch>();
		list.automatic->epoch = epoch;
		list.automatic->snapshot = std::move(index);
	}
	return list.automatic->epoch == epoch ? list.automatic.get() : nullptr;
}
}

static void reset()
{
	tracks.clear();
	samples.clear();
	scheduled.clear();
	pending.clear();
	// Static uploads can precede the first config reload. Only exact ranges
	// can be reidentified by the same buffer serial, offset, width and content hash.
	std::erase_if(completed, [](const auto &entry) {
		return !entry.first.hash || entry.first.hash != entry.second.hash;
	});
	copied = probe_bytes = probe_peak = 0;
}

void configure()
{
	auto setting = GetIniInt(L"Hunting", L"lod_mode", 0, nullptr);
	std::lock_guard guard(mutex);
	mode.store(0);
	++generation;
	published.store(nullptr);
	database.close();
	reset();
	frame = 0;
	if (setting < 1 || setting > 3) {
		completed.clear();
		return;
	}
	auto config = std::make_shared<Config>();
	std::string selection;
	if (GetIniString(L"Hunting", L"lod_select", nullptr, &selection)) {
		try {
			auto value = json::parse(selection);
			config->selection.emplace(read_hash(value.at("source")), read_target(value));
		} catch (const std::exception &error) {
			LogOverlay(LOG_WARNING, "LOD discovery disabled: invalid lod_select (%s)\n", error.what());
			return;
		}
	}
	Definitions definitions;
	size_t blend_budget = 64u << 20;
	for (auto &[hash, sections] : G->mTextureOverrideMap) {
		for (auto &section : sections) {
			auto name = section.ini_section;
			std::ranges::transform(name, name.begin(), towlower);
			auto fixed = [](const FuzzyMatch &filter) { return filter.op == FuzzyMatchOp::EQUAL ? filter.val : UINT_MAX; };
			definitions[name] = {hash, fixed(section.match_first_index), fixed(section.match_index_count)};
			if (section.command_list.commands.empty())
				continue;
			Rule rule{&section, hash};
			unsigned budget = 256;
			rule.compatible = passive(section.post_command_list, budget) && scan(section.command_list, rule, budget) && rule.skip && rule.required;
			size_t bytes = rule.selected.size() * sizeof(unsigned) +
				(rule.remapped ? rule.remapped->initial_data_size : 0);
			for (auto &[input, data] : rule.packed)
				bytes += data.size();
			if (!rule.compatible || bytes > blend_budget)
				rule = Rule{&section, hash};
			else
				blend_budget -= bytes;
			config->ids[&section] = unsigned(config->rules.size());
			config->rules.push_back(std::move(rule));
		}
	}
	database.open(definitions);
	if (!definitions.empty() && GetIniBool(L"Hunting", L"lod_scan_disabled_on_load", false, nullptr))
		database.scan();
	LogInfo("LOD discovery: %zu compatible overrides\n", size_t(std::ranges::count(config->rules, true, &Rule::compatible)));
	auto snapshot = std::make_shared<Snapshot>();
	snapshot->config = std::move(config);
	published.store(snapshot);
	mode.store(setting);
	precision.store(setting == 3);
	RegisterIniKeyBinding(L"Hunting", L"lod_scan_disabled", [](HackerDevice *, void *) {
		std::lock_guard guard(mutex);
		database.scan();
	}, nullptr, 0, nullptr);
	RegisterIniKeyBinding(L"Hunting", L"lod_clear", [](HackerDevice *, void *) {
		std::lock_guard guard(mutex);
		database.clear();
		auto next = std::make_shared<Snapshot>();
		next->config = published.load()->config;
		++generation;
		published.store(next);
		reset();
	}, nullptr, 0, nullptr);
	RegisterIniKeyBinding(L"Hunting", L"lod_precision", [](HackerDevice *, void *) {
		precision.store(!precision.load());
		LogOverlay(LOG_NOTICE, "LOD precision search %s\n", precision.load() ? "enabled" : "disabled");
	}, nullptr, 0, nullptr);
}

static void cache_range(const ProbeKey &key, const IndexRange &range)
{
	auto [entry, inserted] = completed.insert_or_assign(key, range);
	if (inserted && completed.size() > 1024)
		completed.erase(entry == completed.begin() ? std::next(entry) : completed.begin());
}

void index_upload(uint64_t serial, uint64_t offset, std::span<const uint8_t> bytes)
{
	// The index format is chosen at binding time, after the upload heap can be released.
	IndexRange narrow, wide;
	const bool aligned = bytes.size() % sizeof(uint32_t) == 0;
	Dx12ReadWriteCombined(bytes.data(), bytes.size(), [&](const BYTE *chunk, size_t size) {
		narrow.append({chunk, size}, 2);
		if (aligned)
			include_indices<uint32_t>(wide, {chunk, size});
	});
	wide.hash = narrow.hash;
	std::unique_lock guard(mutex, std::try_to_lock);
	if (!guard.owns_lock())
		return;
	cache_range({serial, offset, 2, unsigned(bytes.size()), narrow.hash, 0}, narrow);
	if (aligned)
		cache_range({serial, offset, 4, unsigned(bytes.size()), wide.hash, 0}, wide);
}

bool request(Draw &draw)
{
	if (!enabled() || !draw.ib || !draw.width || !draw.count || (!draw.index_hash && !draw.index_upload_hash) ||
			draw.count > UINT_MAX / draw.width)
		return false;
	const unsigned bytes = draw.width * draw.count;
	uint64_t offset = draw.offset + uint64_t(draw.first) * draw.width;
	ProbeKey key{draw.ib, offset, draw.width, bytes, draw.index_hash, draw.index_upload_hash};
	std::unique_lock guard(mutex, std::try_to_lock);
	if (!guard.owns_lock())
		return false;
	if (auto found = completed.find(key); found != completed.end()) {
		draw.range = found->second;
		return false;
	}
	const bool manual = precision.load(std::memory_order_relaxed);
	if (bytes > (manual ? 262144u : 65536u) || scheduled.size() >= (manual ? 32 : 8) ||
			probe_bytes + bytes > (manual ? 1048576u : 131072u) ||
			scheduled.contains(key))
		return false;
	draw.probe = std::make_shared<IndexProbe>(key);
	scheduled.emplace(key, draw.probe);
	probe_bytes += bytes;
	probe_peak = (std::max)(probe_peak, unsigned(scheduled.size()));
	return true;
}

static void poll()
{
	probe_bytes = 0;
	std::erase_if(pending, [](const auto &probe) {
		if (!probe->readback || frame - probe->submitted > 60)
			return true;
		auto bytes = probe->readback->TryMap();
		const auto &key = probe->key;
		if (bytes.size() != key.bytes)
			return false;
		IndexRange bounds;
		bounds.append(bytes, key.width);
		cache_range(key, bounds);
		copied += bytes.size();
		LogInfo("LOD index readback: %08x range %u-%u, %llu bytes total, peak %u pending\n",
			bounds.hash, bounds.low, bounds.high, copied, probe_peak);
		return true;
	});
	std::erase_if(scheduled, [](auto &pair) { return pair.second.expired(); });
}

void record(Recording &list, const Skin &skin)
{
	if (auto *b = batch(list); b && b->skins.size() < 512)
		b->skins[{skin.output.serial, skin.output.offset}] = skin;
}

void record(Recording &list, Draw &&draw)
{
	uint32_t hash = draw.index_hash ? draw.index_hash : draw.index_upload_hash;
	if (!draw.ib || !hash || !draw.vs || !draw.ps || draw.streams.empty() || !draw.count ||
			!draw.instances ||
			std::ranges::any_of(draw.streams, [](const Stream &s) { return !s.serial; }) ||
			std::ranges::none_of(draw.streams, [&](const Stream &s) {
				return s.stride && s.slot != draw.blend.slot && !(draw.per_instance & (1u << s.slot));
			}))
		return;
	auto *b = batch(list);
	if (!b || b->events.size() >= max_events)
		return;
	if (draw.probe)
		b->probes.push_back(std::move(draw.probe));
	Context key{draw.vs, draw.ps, draw.instances, draw.first_instance, std::move(draw.streams)};
	key.pipeline = draw.pipeline;
	key.per_instance = draw.per_instance;
	const auto slots = key.streams.size();
	for (size_t i = 0; i < slots; ++i) {
		auto &s = key.streams[i];
		if (draw.blend.slot == s.slot) {
			s.serial = s.offset = 0;
			continue;
		}
		auto it = b->skins.find({s.serial, s.offset});
		if (it == b->skins.end())
			continue;
		const auto &skin = it->second;
		if (!skin.source.serial || !skin.weights.serial)
			return;
		key.skin.push_back({skin.shader, 0, s.slot, skin.count, 0});
		key.skin.push_back(skin.source);
		key.skin.push_back(skin.weights);
		if (skin.source.upload_hash && skin.weights.upload_hash) {
			s.serial = skin.source.serial;
			s.offset = skin.source.offset;
		}
	}
	Part part{hash, draw.width, draw.count, draw.first, draw.base_vertex, draw.offset, draw.index_upload_bytes};
	auto &event = b->events.emplace_back(std::move(key), part, b->snapshot->config.get(), b->epoch,
		draw.range, std::move(draw.blend));
	if (draw.index_hash && draw.range.hash && draw.range.hash != draw.index_hash)
		event.conflict = true;
	current = &event;
	if (mode.load() == 2)
		return;
	auto plans = b->snapshot->plans.find(event.context);
	if (plans == b->snapshot->plans.end())
		return;
	auto &seen = b->seen[&plans->second];
	if (!seen.insert(part).second || seen.size() > max_parts)
		return;
	auto it = plans->second.find(part);
	if (it == plans->second.end() || it->second.blend != event.blend || event.range != it->second.range ||
			std::ranges::any_of(seen, [&](const Part &p) { return !plans->second.contains(p); }))
		return;
	event.plan = &it->second;
}

bool mapped()
{
	return current->epoch == generation.load() && current->plan && !current->conflict;
}

void capacity(unsigned slot, uint64_t bytes)
{
	current->capacities.emplace_back(slot, bytes);
}

static CustomResource *remapped(unsigned id)
{
	if (auto it = current->plan->buffers.find(id); it != current->plan->buffers.end())
		return it->second.get();
	return current->config->rules[id].remapped.get();
}

CustomResource *replacement(CommandListState *state, const CustomResource *source)
{
	if (!source || !current->executed || !mapped())
		return nullptr;
	for (auto id : current->plan->ids) {
		const auto &rule = current->config->rules[id];
		if (rule.section != state->texture_override)
			continue;
		auto vertex = rule.vertices.find(current->plan->blend.slot);
		if (rule.remapped ? rule.blend == source : vertex != rule.vertices.end() && vertex->second == source)
			return remapped(id);
	}
	return nullptr;
}

void supplement(TextureOverrideMatches &matches, CommandListState *state)
{
	if (state->post || !mapped() || current->executed || !state->call_info || state->call_info->skip)
		return;
	for (auto *match : matches)
		if (!match->command_list.commands.empty() || !match->post_command_list.commands.empty()) {
			current->conflict = true;
			return;
		}
	for (auto id : current->plan->ids) {
		const auto &rule = current->config->rules[id];
		if (!rule.instanced && (current->context.instances != 1 || current->context.first_instance))
			return;
		const auto ready = [state](const CustomResource *buffer) {
			return buffer->resource && buffer->device == state->mOrigDevice1 && !buffer->is_null;
		};
		if (!ready(rule.index))
			return;
		for (auto &[slot, buffer] : rule.vertices)
			if (buffer == rule.index || !ready(buffer))
				return;
		if (auto *blend = remapped(id)) {
			blend->Substantiate(state->mOrigDevice1, D3D11_BIND_VERTEX_BUFFER, D3D11_RESOURCE_MISC_FLAG(0));
			if (!blend->resource || blend->device != state->mOrigDevice1)
				return;
		}
		for (const auto &vb : current->context.streams) {
			if (current->context.per_instance & (1u << vb.slot)) {
				if (rule.vertices.contains(vb.slot))
					return;
				continue;
			}
			if (auto it = rule.vertices.find(vb.slot); it != rule.vertices.end()) {
				if (it->second->override_stride != vb.stride)
					return;
			} else {
				auto available = std::ranges::find(current->capacities, vb.slot, &std::pair<unsigned, uint64_t>::first);
				if (available == current->capacities.end() || uint64_t(rule.required) * vb.stride > available->second)
					return;
			}
		}
	}
	current->executed = true;
	for (auto id : current->plan->ids)
		matches.push_back(current->config->rules[id].section);
}

void matched(TextureOverrideMatches &matches)
{
	if (current->epoch != generation.load() || current->executed)
		return;
	for (auto *match : matches) {
		if (match->command_list.commands.empty() && match->post_command_list.commands.empty())
			continue;
		auto it = current->config->ids.find(match);
		if (it == current->config->ids.end() || std::ranges::find(current->direct, it->second) != current->direct.end())
			current->conflict = true;
		else
			current->direct.push_back(it->second);
	}
}

void processed(bool skipped, bool mod_draw)
{
	if (!current)
		return;
	current->replaced = skipped && mod_draw;
	if (!skipped && !mod_draw && !current->direct.empty() &&
			std::ranges::all_of(current->direct, [](unsigned id) { return current->config->rules[id].guarded; })) {
		current->inactive = true;
		return;
	}
	if (skipped != mod_draw || (!current->executed && current->replaced != !current->direct.empty()))
		current->conflict = true;
}

void execute(Recording &parent, const Recording &child)
{
	if (auto *b = batch(parent); b && b != child.automatic.get() && b->children.size() < 512)
		b->children.push_back(child.automatic);
}

static void advance();

void submit(const Recording &list, bool vulkan, const void *queue)
{
	std::lock_guard guard(mutex);
	unsigned number = G->frame_no;
	if (number != submitted_frame && !samples.empty())
		advance();
	submitted_frame = number;
	auto accept = [queue, vulkan](Batch &b) {
		if (b.submitted || b.epoch != generation.load())
			return;
		b.submitted = true;
		for (auto &probe : b.probes) {
			probe->submitted = frame;
			pending.push_back(std::move(probe));
		}
		b.probes.clear();
		for (auto &event : b.events) {
			if (samples.size() >= max_contexts && !samples.contains(event.context))
				continue;
			auto &sample = samples[event.context];
			if (event.inactive) {
				sample.inactive = true;
				continue;
			}
			if (sample.queue && (sample.queue != queue || sample.vulkan != vulkan))
				sample.conflict = true;
			sample.queue = queue;
			sample.vulkan = vulkan;
			if (event.blend.slot != UINT_MAX)
				sample.blends.emplace(event.part, std::move(event.blend));
			if (event.range.hash)
				sample.ranges[event.part] = event.range;
			if (sample.native.size() + sample.replaced.size() >= max_parts || event.conflict)
				sample.conflict = true;
			else if (event.replaced && !event.executed) {
				if (contains(sample.replaced, event.part))
					sample.conflict = true;
				else
					sample.replaced.emplace_back(event.part, event.direct);
			} else
				sample.native.push_back(event.part);
		}
	};
	accept(*list.automatic);
	for (auto &child : list.automatic->children)
		accept(*child);
}

static Signature signature(const Context &context, const Track &track, const Parts &target, const Observation *pending = nullptr)
{
	Signature key{context.vs, context.ps, context.instances, context.first_instance};
	key.vulkan = track.vulkan;
	key.layout.push_back(context.per_instance);
	for (auto &s : context.streams)
		key.layout.insert(key.layout.end(), {s.slot, s.stride, s.upload_hash});
	for (auto &s : context.skin)
		key.layout.insert(key.layout.end(), {s.slot, s.stride, s.upload_hash});
	for (auto &[part, ids] : track.source)
		key.source.push_back(part);
	key.target = target;
	if (key.source.size() == 1 && target.size() == 1 && !track.blends.empty()) {
		const auto &to = pending ? pending->blends : track.blends;
		auto first = track.blends.find(key.source.front());
		auto second = to.find(target.front());
		if (first != track.blends.end() && second != to.end()) {
			if (auto rows = infer_rows(first->second, second->second)) {
				for (unsigned i = 0; i < rows->rows.size(); ++i)
					if (rows->rows[i] != UINT32_MAX)
						key.bones.emplace_back(i, rows->rows[i]);
			}
		}
	}
	return key;
}

void present()
{
	if (!enabled())
		return;
	std::lock_guard guard(mutex);
	if (!samples.empty() || !tracks.empty())
		advance();
	poll();
	database.update();
}

static std::optional<Replacements> compile(Track &track, const Parts &targets, const Config &config)
{
	std::map<unsigned, Part> assignments;
	for (const auto &[part, rules] : track.source) {
		for (unsigned id : rules) {
			const Rule &rule = config.rules[id];
			if (!rule.compatible)
				return {};
			for (const auto &target : targets) {
				Hint to{track.ranges.at(target).hash, target.first, target.count};
				if (rule.caller && (target.count != part.count || target.first != part.first || part.base || target.base))
					return {};
				if (config.selection && (config.selection->first != rule.hash || config.selection->second != to))
					return {};
				bool matches = rule.target ? *rule.target == to : database.suggested({rule.hash, part.first, part.count}, to);
				if (matches && !assignments.emplace(id, target).second)
					return {};
			}
			if (rule.target && !assignments.contains(id))
				return {};
		}
	}
	auto plan = partition(track.source, targets, assignments);
	if (!plan)
		return {};
	for (auto &[part, rules] : track.source)
		for (auto id : rules)
			if (!track.intersects(part, assignments.contains(id) ? assignments.at(id) : targets.front())) {
				track.phase = Track::Phase::Conflict;
				return {};
			}
	for (auto &[target, ids] : *plan) {
		if (ids.size() < 2)
			continue;
		const auto &first = config.rules[ids.front()];
		std::set<const CustomResource *> indices;
		for (auto id : ids) {
			const auto &rule = config.rules[id];
			if (rule.guarded || !indices.insert(rule.index).second ||
					!std::ranges::equal(rule.vertices | std::views::keys, first.vertices | std::views::keys))
				return {};
		}
	}
	Replacements result;
	for (auto &[target, ids] : *plan) {
		auto &entry = result[target];
		entry.ids = std::move(ids);
		entry.range = track.ranges.at(target);
		auto sample = track.blends.find(target);
		if (sample == track.blends.end())
			continue;
		entry.blend = sample->second;
		for (auto id : entry.ids) {
			const auto &rule = config.rules[id];
			auto vertex = rule.vertices.find(entry.blend.slot);
			if (vertex == rule.vertices.end())
				return {};
			if (rule.remapped) {
				if (vertex->second != rule.blend)
					return {};
				continue;
			}
			const auto &from = *std::ranges::find_if(track.source, [&](const auto &source) {
				return std::ranges::find(source.second, id) != source.second.end();
			});
			auto near_sample = track.blends.find(from.first);
			if (entry.blend.vertices.empty() || near_sample == track.blends.end() || near_sample->second.vertices.empty())
				return {};
			auto packed = rule.packed.find(vertex->second);
			if (packed == rule.packed.end())
				return {};
			auto rows = infer_rows(near_sample->second, entry.blend);
			Palette local;
			local.rows.resize(256);
			std::iota(local.rows.begin(), local.rows.end(), 0u);
			auto buffer = blend_buffer(vertex->second, packed->second);
			if (!rows || !buffer)
				return {};
			std::span bytes(static_cast<BYTE *>(buffer->initial_data), buffer->initial_data_size);
			bool valid = vertex->second->override_stride == 12 ?
				remap_blend<MixedBlend>(bytes, rule.selected, *rows, local) :
				remap_blend<Dx12Ray::PackedBlend<4>>(bytes, rule.selected, *rows, local);
			if (!valid)
				return {};
			entry.buffers.emplace(id, std::move(buffer));
		}
	}
	return result;
}

static void advance()
{
	auto index = published.load();
	if (!index)
		return;
	++frame;
	std::shared_ptr<Snapshot> next;
	for (auto &[context, sample] : samples) {
		if (sample.inactive && !sample.conflict)
			continue;
		if (sample.replaced.empty() && !tracks.contains(context))
			continue;
		if (tracks.size() >= max_contexts && !tracks.contains(context))
			continue;
		auto &track = tracks[context];
		if (track.last_frame + 1 != frame)
			track = {};
		if (track.queue && (track.queue != sample.queue || track.vulkan != sample.vulkan))
			sample.conflict = true;
		track.queue = sample.queue;
		track.vulkan = sample.vulkan;
		std::ranges::sort(sample.native);
		bool reuse = false;
		if (track.phase == Track::Phase::Near && !sample.native.empty() && !sample.conflict) {
			auto key = signature(context, track, sample.native, &sample);
			reuse = database.known(key);
			database.observe(key, false);
		}
		if (track.observe(frame, sample, reuse)) {
			Replacements combined;
			for (auto &targets : track.path) {
				if (!track.has_ranges(targets))
					continue;
				auto plan = compile(track, targets, *index->config);
				if (track.phase == Track::Phase::Conflict)
					break;
				database.observe(signature(context, track, targets), true);
				if (!plan) {
					LogInfo("LOD held: unresolved dependencies or incomplete partition (%zu -> %zu)\n", track.source.size(), targets.size());
					continue;
				}
				combined.merge(*plan);
				if (!plan->empty()) {
					track.phase = Track::Phase::Conflict;
					break;
				}
				LogInfo("LOD verified %zu -> %zu on frame %u\n", track.source.size(), targets.size(), frame);
			}
			if (track.phase == Track::Phase::Returned && (!combined.empty() || index->plans.contains(context))) {
				if (!next)
					next = std::make_shared<Snapshot>(*index);
				if (combined.empty())
					next->plans.erase(context);
				else
					next->plans[context] = std::move(combined);
			}
		}
	}
	samples.clear();
	for (auto it = tracks.begin(); it != tracks.end();) {
		auto &[context, track] = *it;
		bool stale = frame != track.last_frame;
		if (track.phase == Track::Phase::Conflict && !track.path.empty()) {
			for (auto &targets : track.path)
				database.invalidate(signature(context, track, targets));
			track.path.clear();
			LogInfo("LOD held: conflicting draw group on frame %u\n", frame);
		}
		if ((stale || track.phase != Track::Phase::Returned) && index->plans.contains(context)) {
			if (!next)
				next = std::make_shared<Snapshot>(*index);
			next->plans.erase(context);
		}
		if (stale)
			it = tracks.erase(it);
		else
			++it;
	}
	if (next)
		published.store(next);
}
}
