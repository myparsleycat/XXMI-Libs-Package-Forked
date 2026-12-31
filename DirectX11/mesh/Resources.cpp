#include "Resources.h"
#include "Analysis.h"
#include <algorithm>
#include <cstring>

namespace Mesh {
Upload::Upload(UploadId identity, const uint8_t *source, Copy copy)
	: bytes(std::make_shared_for_overwrite<uint8_t[]>(identity.bytes)), id(identity)
{
	if (copy)
		copy(bytes.get(), source, size());
	else
		std::memcpy(bytes.get(), source, size());
}

const Palette *Upload::palette() const
{
	std::call_once(palette_once, [this] {
		auto result = std::make_unique<Palette>();
		if (active_bones(*this, *result, valid_weights.load(std::memory_order_relaxed))) {
			valid_weights.store(true, std::memory_order_relaxed);
			bones = std::move(result);
		}
	});
	return bones.get();
}

std::shared_ptr<Resources> Resources::configure(ResourceRequirements next)
{
	const auto bytes = next.verify ? (std::max)(next.geometry_limit, 4u << 20) : next.geometry_limit;
	if (!bytes) {
		if (limit.exchange(0))
			invalidate_buffers();
		verify.store(false);
		current.store(nullptr);
		return {};
	}

	auto resources = active();
	if (!resources)
		resources = std::make_shared<Resources>();
	const bool strict = next.verify;
	{
		std::lock_guard lock(resources->mutex);
		if (next.preferred != resources->requirements.preferred) {
			auto &ages = resources->ages;
			ages[0].splice(ages[0].end(), ages[1]);
			for (auto it = ages[0].begin(); it != ages[0].end();) {
				auto entry = it++;
				if (next.preferred.contains(uint32_t(*entry)))
					ages[1].splice(ages[1].end(), ages[0], entry);
			}
		}
		if (!strict)
			resources->cache.reset();
		resources->requirements = std::move(next);
	}
	current.store(resources, std::memory_order_release);
	verify.store(strict);
	limit.store(bytes);
	return resources;
}

uint64_t Resources::keep(uint32_t hash, const uint8_t *data, uint32_t size, const std::atomic_uint &frame_number, Upload::Copy copy)
{
	const uint64_t key = (uint64_t(hash) << 32) | size;
	bool strict;
	{
		std::unique_lock lock(mutex);
		strict = requirements.verify;
		if (auto it = contents.find(key); it != contents.end()) {
			auto saved = it->second.bytes;
			if (!saved)
				return 0;
			lock.unlock();
			if (std::memcmp(saved->data(), data, size) == 0)
				return strict ? saved->id.version : 1;
			lock.lock();
			conflicts.insert(hash);
			ambiguous.store(true, std::memory_order_release);
			return 0;
		}
		const auto now = frame_number.load(std::memory_order_relaxed);
		if (frame != now) {
			frame = now;
			copied = 0;
		}
		const auto priority = requirements.geometry_limit;
		if (size > (8u << 20) - copied || (priority && size > priority && copied + size > (4u << 20) &&
		    !requirements.preferred.contains(size))) {
			++totals.rejected;
			return 0;
		}
		// Large scenes upload unrelated buffers between a declared stream and its first draw.
		// Prefer declared sizes within the same total budget, without pinning them.
		const auto full = [&] { return contents.size() >= 2048 || retained + size > (32u << 20); };
		for (auto &queue : ages) {
			for (auto oldest = queue.begin(); oldest != queue.end() && full();) {
				auto victim = contents.find(*oldest++);
				if (victim->second.bytes.use_count() != 1)
					continue;
				retained -= uint32_t(victim->second.bytes->size());
				queue.erase(victim->second.age);
				contents.erase(victim);
			}
		}
		if (full()) {
			++totals.rejected;
			return 0;
		}
		copied += size;
		auto &queue = history(size);
		contents.emplace(key, Block{nullptr, queue.insert(queue.end(), key)});
		retained += size;
		totals.copied += size;
		totals.peak_retained = (std::max)(totals.peak_retained, retained);
		totals.peak_frame_copy = (std::max)(totals.peak_frame_copy, copied);
	}
	static std::atomic<uint64_t> next{2};
	const UploadId id{next.fetch_add(1, std::memory_order_relaxed), hash, size};
	auto buffer = std::make_shared<Upload>(id, data, copy);
	std::lock_guard lock(mutex);
	auto &entry = contents.at(key);
	entry.bytes = std::move(buffer);
	return strict ? id.version : 1;
}

Snapshot Resources::block(Content input, uint64_t version)
{
	if (input.size > UINT32_MAX)
		return {};
	auto it = contents.find((uint64_t(input.hash) << 32) | input.size);
	if (it == contents.end() || !it->second.bytes ||
	    (version ? it->second.bytes->id.version != version : conflicts.contains(input.hash)))
		return {};
	auto &queue = history(uint32_t(input.size));
	queue.splice(queue.end(), queue, it->second.age);
	return it->second.bytes;
}

std::shared_ptr<Analysis> Resources::analysis()
{
	std::lock_guard lock(mutex);
	if (!cache && requirements.verify)
		cache = std::make_shared<Analysis>();
	return cache;
}

Snapshot Resources::resolve(const View &view)
{
	if (view.version <= 1)
		return {};
	std::lock_guard lock(mutex);
	return block({view.data, view.bytes}, view.version);
}
}
