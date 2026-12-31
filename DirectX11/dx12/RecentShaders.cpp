#include "RecentShaders.h"
#include "PipelineRegistry.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <tuple>
#include <unordered_set>

#include "../globals.h"
#include "../IniHandler.h"
#include "../ShaderCache.h"
#include "util.h"

namespace RecentShaders {
std::atomic<bool> enabled;

namespace {
using Shader = std::shared_ptr<const Dx12ShaderInfo>;
std::shared_mutex mutex;
Usage *active;
uint64_t window_ms, generation, next_expiry;

struct Entry {
	Shader shader;
	uint64_t hits, last_ago, age;
	bool in_window;
};

std::vector<Entry> pending;
SYSTEMTIME captured_at;
std::atomic_flag busy;

bool needs_pin(const Shader &shader)
{
	if (!shader)
		return false;
	const auto &pinned = Usage::Of(*shader).shader;
	return !pinned || (!pinned->bytecode && shader->bytecode);
}

void pin(const Shader &shader, uint64_t now)
{
	if (!needs_pin(shader))
		return;
	auto &usage = Usage::Of(*shader);
	if (!usage.shader) {
		usage.next = active;
		active = &usage;
	}
	usage.shader = shader;
	if (usage.generation != generation) {
		usage.generation = generation;
		usage.first = now;
		usage.hits.store(0, std::memory_order_relaxed);
	}
}

void record(const Shader &shader, uint64_t now)
{
	if (!shader)
		return;
	auto &usage = Usage::Of(*shader);
	auto last = usage.last.load(std::memory_order_relaxed);
	while (last < now && !usage.last.compare_exchange_weak(last, now, std::memory_order_relaxed)) {}
	usage.hits.fetch_add(1, std::memory_order_relaxed);
}

void release_before(uint64_t cutoff)
{
	auto **link = &active;
	while (auto *usage = *link) {
		if (usage->last.load(std::memory_order_relaxed) < cutoff) {
			*link = usage->next;
			usage->shader.reset();
		} else
			link = &usage->next;
	}
}

bool write_file(const std::filesystem::path &path, const void *data, size_t size)
{
	FILE *file = nullptr;
	if (_wfopen_s(&file, path.c_str(), L"wbx"))
		return false;
	const bool complete = fwrite(data, 1, size, file) == size;
	if (fclose(file) == 0 && complete)
		return true;
	DeleteFileW(path.c_str());
	return false;
}

void save()
{
	const auto &t = captured_at;
	const auto stem = std::format(L"DxilCapture-{:04}-{:02}-{:02}-{:02}{:02}{:02}-{:03}",
		t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
	const auto parent = std::filesystem::path(migoto_directory());
	if (!parent.is_absolute()) {
		LogOverlay(LOG_WARNING, "Cannot locate the DLL directory for shader capture.\n");
		return;
	}
	auto path = parent / stem;
	for (unsigned suffix = 2; !CreateDirectoryEnsuringAccess(path.c_str()); ++suffix) {
		if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
			LogOverlayW(LOG_WARNING, L"Cannot create shader capture directory %ls\n", path.c_str());
			return;
		}
		path = parent / std::format(L"{}-{}", stem, suffix);
	}

	std::ranges::sort(pending, {}, [](const Entry &entry) {
		return std::tuple(!entry.in_window, entry.hits, entry.shader->stage, entry.shader->hash, entry.shader->checksum);
	});
	std::string csv = "hash,stage,format,size,file,new_in_window,last_seen_ms_ago,age_ms,draw_hits,status\n";
	std::unordered_set<std::string> files;
	size_t missing = 0, failed = 0;
	for (const auto &entry : pending) {
		const auto &shader = *entry.shader;
		const char *stage = dx12_stage_names[shader.stage];
		const char *format = shader.dxil ? "dxil" : "dxbc";
		auto file = std::format("{:016x}-{}.{}", shader.hash, stage, format);
		for (unsigned suffix = 2; !files.insert(file).second; ++suffix)
			file = std::format("{:016x}-{}-{}.{}", shader.hash, stage, suffix, format);
		const char *status = "saved";
		if (!shader.bytecode) {
			status = "missing_bytecode";
			++missing;
			file.clear();
		} else if (!write_file(path / file, shader.bytecode, shader.size)) {
			status = "write_failed";
			++failed;
			file.clear();
		}
		csv += std::format("{:016x},{},{},{},{},{},{},{},{},{}\n", shader.hash, stage, format,
			shader.size, file, int(entry.in_window), entry.last_ago, entry.age, entry.hits, status);
	}
	const bool manifest = write_file(path / L"manifest.csv", csv.data(), csv.size());
	const auto folder = path.filename();
	if (!manifest || missing || failed)
		LogOverlayW(LOG_WARNING, L"Incomplete shader capture in %ls. Missing bytecode: %zu, write failures: %zu, manifest: %ls\n",
			folder.c_str(), missing, failed, manifest ? L"saved" : L"failed");
	else
		LogOverlayW(LOG_INFO, L"Saved %zu shaders to %ls\n", pending.size(), folder.c_str());
}

void finish()
{
	pending.clear();
	busy.clear();
}

void CALLBACK run(PTP_CALLBACK_INSTANCE instance, void *module)
{
	FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
	try {
		save();
	} catch (...) {
		finish();
		LogOverlay(LOG_WARNING, "Shader capture could not be completed.\n");
		return;
	}
	finish();
}
}

void Configure(bool active_capture, int seconds)
{
	std::lock_guard lock(mutex);
	window_ms = uint64_t((std::max)(seconds, 1)) * 1000;
	if (enabled.load() == active_capture)
		return;
	enabled.store(active_capture);
	if (active_capture) {
		++generation;
		return;
	}
	release_before(UINT64_MAX);
}

void Record(const Dx12PipelineInfo *pipeline)
{
	if (!pipeline)
		return;
	const auto &cs = pipeline->sources[DX12_STAGE_CS];
	const auto &primary = cs ? cs : pipeline->sources[DX12_STAGE_VS];
	const auto &ps = pipeline->sources[DX12_STAGE_PS];
	// A snapshot, expiration or reload must not split a draw across its stages.
	std::shared_lock read(mutex);
	if (!enabled.load(std::memory_order_relaxed))
		return;
	std::unique_lock write(mutex, std::defer_lock);
	if (needs_pin(primary) || needs_pin(ps)) {
		const auto session = generation;
		read.unlock();
		write.lock();
		if (!enabled.load(std::memory_order_relaxed) || session != generation)
			return;
	}
	const auto now = GetTickCount64();
	if (write.owns_lock()) {
		pin(primary, now);
		pin(ps, now);
	}
	record(primary, now);
	record(ps, now);
}

void Expire()
{
	const auto now = GetTickCount64();
	std::lock_guard lock(mutex);
	if (now < next_expiry)
		return;
	next_expiry = now + 1000;
	if (now > window_ms)
		release_before(now - window_ms);
}

void Dump()
{
	if (busy.test_and_set()) {
		LogOverlay(LOG_NOTICE, "A shader capture is already in progress.\n");
		return;
	}
	try {
		std::lock_guard lock(mutex);
		const auto now = GetTickCount64();
		GetLocalTime(&captured_at);
		for (auto *usage = active; usage; usage = usage->next) {
			const auto ago = now - usage->last.load(std::memory_order_relaxed);
			const auto age = now - usage->first;
			if (ago <= window_ms)
				pending.push_back({usage->shader, usage->hits.load(std::memory_order_relaxed), ago, age, age <= window_ms});
		}
	} catch (const std::bad_alloc &) {
		finish();
		LogOverlay(LOG_WARNING, "Insufficient memory for shader capture.\n");
		return;
	}
	const bool empty = pending.empty();
	if (!empty && ShaderCache::submit_worker(run))
		return;
	finish();
	if (empty)
		LogOverlay(LOG_INFO, "No recent D3D12 shaders to save.\n");
	else
		LogOverlay(LOG_WARNING, "Could not start shader capture.\n");
}
}
