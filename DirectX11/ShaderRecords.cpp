#include "ShaderRecords.h"
#include "ShaderCache.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace ShaderRecords {
using namespace ShaderFingerprint;

std::atomic<bool> enabled, capture, pending, fixes;

namespace {
struct Original {
	std::vector<uint8_t> code;
	std::string entry;
	std::optional<Stage> stage;
	std::once_flag once;
	std::optional<Record> record;
	std::optional<Fingerprint> fingerprint;
	bool ready = false;
};

constexpr std::string_view names[] = {"vs", "hs", "ds", "gs", "ps", "cs"};
std::mutex registry;
std::unordered_multimap<uint64_t, Original> originals;
std::unordered_set<uint64_t> ambiguous;
size_t retained = 0;
struct Configuration {
	std::shared_ptr<const Rules> selectors;
	size_t command_count;
	std::vector<Fix> replacements;
};
std::shared_ptr<const Configuration> rules;
std::unordered_map<uint64_t, std::shared_ptr<const Replacement>> selected;

static bool compatible(const Record &original, const Replacement &replacement)
{
	const auto &a = original.features;
	const auto &b = replacement.features;
	return a.stage == b.stage && a.format == b.format && original.entry == replacement.entry &&
		a.resources_known && b.resources_known && !a.specialized && !b.specialized &&
		a.inputs == b.inputs && a.outputs == b.outputs && a.resources == b.resources;
}
std::unordered_map<uint64_t, std::vector<size_t>> changes;

void evaluate(uint64_t hash, const Original &source, const std::shared_ptr<const Configuration> &snapshot)
{
	std::vector<size_t> ids;
	if (source.fingerprint)
		ids = snapshot->selectors->match(*source.record, *source.fingerprint);
	auto first = std::ranges::lower_bound(ids, snapshot->command_count);
	std::shared_ptr<const Replacement> winner;
	int priority = 0;
	for (auto id = first; id != ids.end(); ++id) {
		const auto &fix = snapshot->replacements[*id - snapshot->command_count];
		const int rank = fix.hash == hash ? 3 : fix.mode == Mode::Strict ? 2 : 1;
		const auto &binary = fix.binaries[size_t(source.record->features.format)];
		if (rank > priority) {
			priority = rank;
			winner = binary;
		} else if (rank == priority && (!binary || (winner && winner->code != binary->code))) {
			winner.reset();
		}
	}
	ids.erase(first, ids.end());
	if (winner && (winner->code == source.code || !compatible(*source.record, *winner)))
		winner.reset();
	std::lock_guard guard(registry);
	if (snapshot != rules)
		return;
	const bool unique = originals.count(hash) == 1 && !ambiguous.contains(hash);
	if (!unique) {
		ids.clear();
		selected.erase(hash);
	} else if (winner) {
		selected[hash] = std::move(winner);
	}
	if (!ids.empty() || !unique || selected.contains(hash)) {
		changes[hash] = std::move(ids);
		pending.store(true, std::memory_order_release);
	}
}

void observe(uint64_t hash, std::span<const uint8_t> code, std::optional<Stage> stage, std::string_view entry)
{
	Original *source = nullptr;
	{
		std::lock_guard guard(registry);
		if (ambiguous.contains(hash))
			return;
		auto [first, last] = originals.equal_range(hash);
		for (; first != last; ++first) {
			auto &candidate = first->second;
			if (candidate.stage == stage && candidate.entry == entry && std::ranges::equal(candidate.code, code)) {
				source = &candidate;
				break;
			}
		}
		if (!source) {
			const size_t size = sizeof(Original) + code.size() + entry.size();
			const auto budget = ShaderCache::memory_budget.load(std::memory_order_relaxed);
			if (size > budget || retained > budget - size) {
				if (originals.contains(hash) && ambiguous.insert(hash).second && rules) {
					selected.erase(hash);
					changes[hash].clear();
					pending.store(true, std::memory_order_release);
				}
				++ShaderCache::dropped;
				return;
			}
			source = &originals.emplace(std::piecewise_construct, std::forward_as_tuple(hash), std::tuple{})->second;
			source->stage = stage;
			source->entry = entry;
			source->code.assign(code.begin(), code.end());
			retained += size;
		}
	}
	std::call_once(source->once, [&] {
		static std::atomic<uint64_t> next = 1;
		auto features = stage ? AnalyzeSpirv({reinterpret_cast<const uint32_t *>(code.data()), code.size() / 4}, *stage, entry)
			: AnalyzeD3D(code);
		if (features) {
			source->fingerprint = Summarize(*features);
			source->record.emplace(next.fetch_add(1), hash, std::string(entry), std::move(*features));
		}
		std::shared_ptr<const Configuration> snapshot;
		{
			std::lock_guard guard(registry);
			source->ready = true;
			snapshot = rules;
		}
		if (snapshot)
			evaluate(hash, *source, snapshot);
	});
}
}

std::vector<uint64_t> FixHashes()
{
	std::lock_guard guard(registry);
	std::vector<uint64_t> hashes;
	for (const auto &[hash, binary] : selected)
		if (originals.count(hash) == 1)
			hashes.push_back(hash);
	return hashes;
}

std::shared_ptr<const Replacement> LookupFix(uint64_t hash, std::string_view entry)
{
	std::lock_guard guard(registry);
	auto i = selected.find(hash);
	if (i == selected.end() || originals.count(hash) != 1 || i->second->entry != entry)
		return {};
	return i->second;
}

void Configure(std::shared_ptr<const Rules> selectors, size_t command_count, std::vector<Fix> replacements)
{
	auto snapshot = selectors ? std::make_shared<const Configuration>(std::move(selectors), command_count,
		std::move(replacements)) : nullptr;
	std::vector<std::pair<uint64_t, const Original *>> known;
	{
		std::lock_guard guard(registry);
		rules = snapshot;
		fixes = snapshot && !snapshot->replacements.empty();
		selected.clear();
		changes.clear();
		pending = false;
		if (snapshot)
			for (const auto &[hash, source] : originals)
				if (source.ready)
					known.emplace_back(hash, &source);
	}
	for (auto [hash, source] : known)
		evaluate(hash, *source, snapshot);
}

std::unordered_map<uint64_t, std::vector<size_t>> Collect()
{
	std::lock_guard guard(registry);
	pending = false;
	return std::exchange(changes, {});
}

void Observe(uint64_t hash, const void *code, size_t size)
{
	observe(hash, {static_cast<const uint8_t *>(code), size}, {}, {});
}

void Observe(uint64_t hash, std::span<const uint32_t> code, const char *stage, std::string_view entry)
{
	auto found = std::ranges::find(names, stage);
	if (found != std::end(names))
		observe(hash, {reinterpret_cast<const uint8_t *>(code.data()), code.size_bytes()}, Stage(found - names), entry);
}

static const Original *lookup(uint64_t hash, std::string_view stage, std::string_view entry)
{
	std::lock_guard guard(registry);
	if (ambiguous.contains(hash))
		return nullptr;
	auto [first, last] = originals.equal_range(hash);
	const Original *result = nullptr;
	for (; first != last; ++first) {
		auto &candidate = first->second;
		if ((!entry.empty() && candidate.entry != entry) || (candidate.stage && names[size_t(*candidate.stage)] != stage))
			continue;
		if (!candidate.ready || !candidate.record)
			return nullptr;
		if (stage != names[size_t(candidate.record->features.stage)])
			continue;
		if (result)
			return nullptr;
		result = &candidate;
	}
	return result;
}

const Record *Find(uint64_t hash, std::string_view stage, std::string_view entry)
{
	auto source = lookup(hash, stage, entry);
	return source ? &*source->record : nullptr;
}

bool Matches(uint64_t hash, const Selector &selector, std::string_view entry)
{
	auto source = lookup(hash, names[size_t(selector.references.front().stage)], entry);
	return source && source->fingerprint && selector.matches(*source->record, *source->fingerprint);
}

namespace {
std::mutex writer;
std::filesystem::path folder;
std::unordered_set<uint64_t> saved;
std::ofstream draws;
}

void SetCaptureDirectory(const wchar_t *directory)
{
	std::lock_guard guard(writer);
	draws = {};
	saved.clear();
	if (directory && capture.load(std::memory_order_relaxed)) {
		folder = directory;
		draws.open(folder / "shader-draws.tsv");
	}
}

void Save(const char *api, unsigned frame, unsigned draw, uint64_t hash,
	const char *stage, std::string_view entry)
{
	const auto *record = Find(hash, stage, entry);
	if (!record)
		return;
	std::lock_guard guard(writer);
	if (!draws.is_open())
		return;
	if (!saved.contains(record->id)) {
		auto data = Encode(*record);
		if (data.size() > MaxRecordBytes)
			return;
		std::ofstream file(folder / std::format("shader-{}.sfc", record->id), std::ios::binary);
		file.write(data.data(), data.size());
		file.close();
		if (!file)
			return;
		saved.insert(record->id);
	}
	draws << std::format("{}\t{}\t{}\t{}\t{}\n", api, frame, draw, stage, record->id);
}

}
