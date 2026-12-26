#include "LodCapture.h"
#include "LodMapping.h"

#include "Globals.h"
#include "IniHandler.h"
#include "Input.h"
#include "Overlay.h"
#include "ShaderCache.h"
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <variant>
#include "../ThirdPartyLibs/nlohmann/json.hpp"

namespace LodCapture {
namespace {
constexpr unsigned max_capture_frames = 120;

struct Batch {
	std::vector<std::variant<Draw, Skin>> events;
	std::vector<unsigned> children;
	unsigned frame, order, submissions, queue;
	bool vulkan;
};

struct Capture {
	std::vector<Batch> batches;
	std::vector<const void *> queues;
	unsigned wait_frames = max_capture_frames;
	unsigned remaining, events, submitted, dropped;
	uint64_t configuration, id;
	std::filesystem::path path;
};

std::mutex lock;
uint64_t sequence, configuration;
std::atomic<unsigned> mapped_bytes;
std::unique_ptr<Capture> collecting, saving;

void CALLBACK write_capture(PTP_CALLBACK_INSTANCE instance, void *module)
{
	FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
	using nlohmann::json;
	try {
		auto buffer = [](const Stream &s) {
			return json{{"stride", s.stride}, {"serial", s.serial}, {"offset", s.offset}, {"upload_hash", s.upload_hash}};
		};
		std::ofstream file(saving->path, std::ios::binary | std::ios::noreplace);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		unsigned rows = 0;
		for (const auto &batch : saving->batches) {
			if (!batch.submissions)
				continue;
			for (const auto &event : batch.events) {
				++rows;
				json row{{"api", batch.vulkan ? "vk" : "dx12"}, {"frame", batch.frame}, {"queue", batch.queue},
					{"order", batch.order}, {"submissions", batch.submissions}};
				if (auto *skin = std::get_if<Skin>(&event)) {
					row.update({{"kind", "skin"}, {"cs", skin->shader}, {"count", skin->count},
						{"source", buffer(skin->source)}, {"weights", buffer(skin->weights)}, {"output", buffer(skin->output)}});
					file << row << '\n';
					continue;
				}
				const auto &d = std::get<Draw>(event);
				auto streams = json::array();
				for (const auto &s : d.streams) {
					auto entry = buffer(s);
					entry["slot"] = s.slot;
					streams.push_back(std::move(entry));
				}
				row.update({{"kind", "draw"}, {"vs", d.vs}, {"ps", d.ps},
					{"ib", d.ib}, {"offset", d.offset}, {"width", d.width}, {"index_hash", d.index_hash},
					{"count", d.count}, {"first", d.first}, {"base", d.base_vertex},
					{"instances", d.instances}, {"first_instance", d.first_instance}, {"streams", std::move(streams)},
					{"processed", d.processed}, {"skipped", d.skipped}, {"mod_draw", d.mod_draw}});
				if (d.index_upload_hash)
					row["index_upload"] = {{"hash", d.index_upload_hash}, {"bytes", d.index_upload_bytes}};
				file << row << '\n';
			}
		}
		file << json{{"version", 1}, {"pid", GetCurrentProcessId()}, {"configuration", saving->configuration},
			{"capture", saving->id}, {"submitted", saving->submitted}, {"rows", rows}, {"dropped", saving->dropped}} << '\n';
		file.close();
		if (saving->dropped)
			LogOverlay(LOG_WARNING, "LOD capture exceeded the event limit (%S)\n", saving->path.filename().c_str());
		else if (!rows)
			LogOverlay(LOG_WARNING, "No submitted draws or skinning dispatches in %S\n", saving->path.filename().c_str());
		else
			LogOverlay(LOG_NOTICE, "LOD capture saved to %S\n", saving->path.filename().c_str());
	} catch (const std::exception &error) {
		LogOverlay(LOG_WARNING, "Cannot save LOD capture to %S (%s)\n", saving->path.c_str(), error.what());
	}
	std::unique_ptr<Capture> finished;
	std::lock_guard guard(lock);
	finished = std::move(saving);
}

void start(unsigned frames)
{
	if (saving || collecting)
		return;
	collecting = std::make_unique<Capture>();
	collecting->remaining = frames;
	collecting->configuration = configuration;
	collecting->id = ++sequence;
	collecting->path = std::filesystem::path(migoto_directory()) /
		std::format(L"lod-{}-{}-{}.jsonl", GetCurrentProcessId(), GetTickCount64(), sequence);
	mapped_bytes.store(0, std::memory_order_relaxed);
	active.store(sequence);
}

Batch &batch_for(Recording &list)
{
	if (list.session != sequence) {
		list.session = sequence;
		list.batch = unsigned(collecting->batches.size());
		collecting->batches.emplace_back();
	}
	return collecting->batches[list.batch];
}

bool reserve_event()
{
	if (collecting->events == 65536) {
		++collecting->dropped;
		return false;
	}
	++collecting->events;
	return true;
}
}

void configure()
{
	LodMapping::configure();
	const int frames = GetIniInt(L"Hunting", L"lod_capture_frames", 0, nullptr);
	RegisterIniKeyBinding(L"Hunting", L"lod_capture", [](HackerDevice *, void *) {
		std::lock_guard guard(lock);
		start(8);
	}, nullptr, 0, nullptr);
	std::lock_guard guard(lock);
	active.store(LodMapping::idle_session());
	collecting.reset();
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	configuration = now.QuadPart;
	if (frames > 0)
		start((std::min)(unsigned(frames), max_capture_frames));
}

void present()
{
	LodMapping::present();
	std::lock_guard guard(lock);
	mapped_bytes.store(0, std::memory_order_relaxed);
	if (!collecting)
		return;
	// Config load and boundary input can arm a capture after submission but before Present.
	auto &frames = collecting->submitted ? collecting->remaining : collecting->wait_frames;
	if (!collecting->dropped && --frames)
		return;
	active.store(LodMapping::idle_session());
	saving = std::move(collecting);
	if (!ShaderCache::submit_worker(write_capture)) {
		saving.reset();
		LogOverlay(LOG_WARNING, "Cannot schedule LOD capture write\n");
	}
}

bool reserve_mapped_bytes(unsigned bytes)
{
	if (bytes > 1024 * 1024)
		return false;
	auto used = mapped_bytes.load(std::memory_order_relaxed);
	while (used + bytes <= 8 * 1024 * 1024) {
		if (mapped_bytes.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed))
			return true;
	}
	return false;
}

void record(Recording &list, uint64_t session, Draw draw)
{
	if (LodMapping::enabled()) {
		if (session == UINT64_MAX) {
			LodMapping::record(list, std::move(draw));
			return;
		}
		auto blend = std::move(draw.blend);
		auto probe = std::move(draw.probe);
		auto sample = draw;
		sample.blend = std::move(blend);
		sample.probe = std::move(probe);
		LodMapping::record(list, std::move(sample));
	}
	std::lock_guard guard(lock);
	if (collecting && session == sequence && reserve_event())
		batch_for(list).events.emplace_back(std::move(draw));
}

void record(Recording &list, uint64_t session, const Skin &skin)
{
	if (LodMapping::enabled())
		LodMapping::record(list, skin);
	if (session == UINT64_MAX)
		return;
	std::lock_guard guard(lock);
	if (collecting && session == sequence && reserve_event())
		batch_for(list).events.emplace_back(skin);
}

void processed(const Recording &list, bool skipped, bool mod_draw)
{
	if (list.automatic)
		LodMapping::processed(skipped, mod_draw);
	if (list.session != active.load(std::memory_order_relaxed))
		return;
	std::lock_guard guard(lock);
	if (!collecting || list.session != sequence || collecting->dropped)
		return;
	auto &event = std::get<Draw>(collecting->batches[list.batch].events.back());
	event.processed = true;
	event.skipped = skipped;
	event.mod_draw = mod_draw;
}

void execute(Recording &parent, const Recording &child)
{
	if (child.automatic)
		LodMapping::execute(parent, child);
	if (!child.session)
		return;
	std::lock_guard guard(lock);
	if (collecting && child.session == sequence && reserve_event())
		batch_for(parent).children.push_back(child.batch);
}

void submit(const Recording &list, bool vulkan, const void *queue)
{
	if (list.automatic)
		LodMapping::submit(list, vulkan, queue);
	if (!list.session)
		return;
	std::lock_guard guard(lock);
	if (!collecting || list.session != sequence)
		return;
	auto &queues = collecting->queues;
	auto index = unsigned(std::ranges::find(queues, queue) - queues.begin());
	if (index == queues.size())
		queues.push_back(queue);
	auto accept = [&](Batch &batch) {
		if (batch.submissions++)
			return;
		batch.frame = G->frame_no;
		batch.order = ++collecting->submitted;
		batch.vulkan = vulkan;
		batch.queue = index;
	};
	auto &batch = collecting->batches[list.batch];
	accept(batch);
	for (unsigned child : batch.children)
		accept(collecting->batches[child]);
}
}
