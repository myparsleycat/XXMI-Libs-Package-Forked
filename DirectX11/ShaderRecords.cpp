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

std::atomic<bool> enabled, capture, pending;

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
std::shared_ptr<const Rules> rules;
std::unordered_map<uint64_t, std::vector<size_t>> changes;

void evaluate(uint64_t hash, const Original &source, const std::shared_ptr<const Rules> &snapshot)
{
	std::vector<size_t> ids;
	if (source.fingerprint)
		ids = snapshot->match(*source.record, *source.fingerprint);
	std::lock_guard guard(registry);
	if (snapshot != rules)
		return;
	const bool unique = originals.count(hash) == 1 && !ambiguous.contains(hash);
	if (!unique)
		ids.clear();
	if (!ids.empty() || !unique) {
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
		std::shared_ptr<const Rules> snapshot;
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

void Configure(std::shared_ptr<const Rules> snapshot)
{
	std::vector<std::pair<uint64_t, const Original *>> known;
	{
		std::lock_guard guard(registry);
		rules = snapshot;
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
