#include "../globals.h"
#include "../ShaderCache.h"
#include "ReferenceStore.h"
#include <algorithm>
#include <bcrypt.h>
#include <bitset>

namespace Mesh {
namespace {
struct Header {
	uint32_t version, features, count, incomplete;
};
template<class Record>
constexpr auto kind = std::is_same_v<Record, Reference> ? ShaderCache::Kind::Mesh : ShaderCache::Kind::Buffer;

template<class Record>
constexpr auto label = std::is_same_v<Record, Reference> ? "Mesh" : "Buffer";

template<class Record>
constexpr size_t capacity = (65536 - 64 - sizeof(Header)) / sizeof(Record);

bool valid(const BufferReference &r, uint32_t shard)
{
	return r.build && r.hash && (r.hash >> 24) == shard && r.backend <= LodBackend::Vulkan &&
		r.layout.valid() && r.features.count && r.features.count <= Vertices::workspace_limit / r.layout.stride &&
		(r.layout.role == Role::Index ? r.slot == UINT32_MAX : r.slot < 32) &&
		(!r.producer || r.backend == LodBackend::Dx12);
}

template<class Record>
ShaderCache::File file(const std::wstring &directory, const std::array<uint64_t, 3> &scope, uint32_t shard)
{
	return {directory.c_str(), kind<Record>, {scope[0], scope[1], scope[2], shard, 2, sizeof(Record)}};
}

bool valid(const Reference &r, uint32_t shard)
{
	const auto &f = r.format;
	if (!f.slots || f.slots.position >= 32 || f.slots.uv >= 32 || f.slots.blend >= 32)
		return false;
	const uint32_t slots[]{f.slots.position, f.slots.uv, f.slots.blend};
	uint32_t mask = 0;
	for (unsigned i = 0; i < 3; ++i)
		if (r.bindings.hashes[i])
			mask |= 1u << slots[i];
	if (mask != r.bindings.mask || (mask && (f.backend == LodBackend::Vulkan || r.role >= Role::Index ||
	    r.bindings.hashes[size_t(r.role)] != r.hash)))
		return false;
	return r.build && r.hash && (r.hash >> 24) == shard && r.role <= Role::Index &&
		f.backend <= LodBackend::Vulkan && f.indices_declared <= 1 && f.uv_format &&
		f.layout.position_stride >= 12 && f.layout.position_stride <= 256 &&
		f.layout.position_offset <= f.layout.position_stride - 12 &&
		f.layout.uv_stride && f.layout.uv_stride <= 256 && f.layout.uv_stride == r.streams.uv_stride &&
		r.streams.vertices && r.streams.vertices <= Vertices::workspace_limit / (44 + f.layout.uv_stride) &&
		r.range.count && r.range.count % 3 == 0 && r.range.count == r.surface.count &&
		uint64_t(r.range.first) + r.range.count <= UINT32_MAX / 2;
}
}

template<class Record>
bool Store<Record>::load(uint32_t shard, Bucket &bucket)
{
	static_assert(std::has_unique_object_representations_v<Record>);
	auto source = file<Record>(directory, scope, shard);
	std::vector<BYTE> data;
	std::vector<uint32_t> groups;
	if (!source.load(data, groups, 0)) {
		if (GetFileAttributesW(source.filename().c_str()) != INVALID_FILE_ATTRIBUTES)
			return false;
		return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
	}
	Header header;
	if (data.size() < sizeof(header))
		return false;
	memcpy(&header, data.data(), sizeof(header));
	if (header.version != 2 || header.features != 1 || header.count > capacity<Record> || header.incomplete ||
	    data.size() != sizeof(header) + header.count * sizeof(Record))
		return false;
	bucket.records.resize(header.count);
	if (header.count)
		memcpy(bucket.records.data(), data.data() + sizeof(header), data.size() - sizeof(header));
	return std::ranges::all_of(bucket.records, [=](const auto &r) { return valid(r, shard); });
}

template<class Record>
void Store<Record>::open(const Program &program)
{
	std::wstring path(32768, 0);
	const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
	if (length && length < path.size() && !directory.empty()) {
		path.resize(length);
		path.push_back(0);
		path.append(directory);
		Digest digest;
		if (BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(path.data()),
		    ULONG(path.size() * sizeof(wchar_t)), digest.data(), ULONG(digest.size())))) {
			memcpy(scope.data(), digest.data(), sizeof(scope));
			build = ShaderCache::module_identity(GetModuleHandleW(nullptr));
		}
	}
	std::bitset<256> loaded;
	size_t count = 0, invalid = 0;
	const auto open_bucket = [&](uint32_t hash) {
		const auto shard = hash >> 24;
		if (loaded.test(shard))
			return;
		loaded.set(shard);
		auto &bucket = buckets[shard];
		if (!build || !load(shard, bucket)) {
			bucket.incomplete = true;
			++invalid;
		} else
			count += bucket.records.size();
	};
	for (const auto &[hash, rule] : program.rules)
		open_bucket(hash);
	for (auto hash : program.skin_hashes)
		open_bucket(hash);
	if constexpr (std::is_same_v<Record, BufferReference>) {
		for (auto &[hash, binding] : program.buffers)
			open_bucket(hash);
		for (auto hash : program.skin.part_hashes)
			open_bucket(hash);
	}
	LogInfo("%s references: %zu loaded, %zu incomplete buckets\n", label<Record>, count, invalid);
}

template<class Record>
bool Store<Record>::learn(Record record)
{
	const auto shard = record.hash >> 24;
	auto &bucket = buckets[shard];
	record.build = build;
	if (bucket.incomplete || !valid(record, shard))
		return false;
	const auto same = [record](Record existing) {
		existing.build = record.build;
		return existing == record;
	};
	if (std::ranges::any_of(bucket.records, same))
		return false;
	const auto name = (kind<Record> == ShaderCache::Kind::Mesh ? L"Local\\XXMI.Mesh." : L"Local\\XXMI.Buffer.") + std::to_wstring(scope[0]) + L"." + std::to_wstring(shard);
	struct Writer {
		HANDLE handle;
		~Writer() { if (handle) CloseHandle(handle); }
	} writer{CreateMutexW(nullptr, FALSE, name.c_str())};
	const DWORD wait = writer.handle ? WaitForSingleObject(writer.handle, 0) : WAIT_FAILED;
	const bool exclusive = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
	if (exclusive) {
		Bucket latest;
		if (!load(shard, latest))
			bucket.incomplete = true;
		else {
			for (auto &other : latest.records)
				if (std::ranges::find(bucket.records, other) == bucket.records.end()) {
					if (bucket.records.size() == capacity<Record>) {
						bucket.incomplete = true;
						break;
					}
					bucket.records.push_back(other);
				}
		}
	}
	if (bucket.incomplete || std::ranges::any_of(bucket.records, same)) {
		if (exclusive)
			ReleaseMutex(writer.handle);
		return true;
	}
	bucket.incomplete = bucket.records.size() >= capacity<Record>;
	if (!bucket.incomplete)
		bucket.records.push_back(record);
	const Header header{2, 1, uint32_t(bucket.records.size()), bucket.incomplete};
	std::vector<BYTE> data(sizeof(header) + bucket.records.size() * sizeof(Record));
	memcpy(data.data(), &header, sizeof(header));
	memcpy(data.data() + sizeof(header), bucket.records.data(), data.size() - sizeof(header));
	const bool saved = exclusive && file<Record>(directory, scope, shard).save(data, {});
	if (exclusive)
		ReleaseMutex(writer.handle);
	auto &stats = ShaderCache::background[size_t(kind<Record>)];
	++(saved ? stats.writes : stats.failures);
	LogInfo("%s references: %08x, %zu records, incomplete=%d, saved=%d\n",
		label<Record>, record.hash, bucket.records.size(), bucket.incomplete, saved);
	return true;
}

std::optional<BufferReference> BufferReference::from_mesh(const Reference &r, Role role)
{
	// A range digest cannot prove that it covered the entire index allocation.
	if (role >= Role::Index || (r.format.producer && !r.format.compute()))
		return {};
	const auto i = size_t(role);
	const auto hash = r.bindings.mask ? r.bindings.hashes[i] : r.role == role ? r.hash : 0;
	if (!hash)
		return {};
	const auto &f = r.format;
	const BufferLayout layouts[]{{Role::Position, f.layout.position_stride, f.layout.position_offset},
		{Role::Texcoord, f.layout.uv_stride, 0, f.uv_format}, {Role::Blend, 32}};
	const Digest *digests[]{&r.streams.positions, &r.streams.uv, &r.streams.influences};
	const uint32_t slots[]{f.slots.position, f.slots.uv, f.slots.blend};
	return BufferReference{r.build, f.producer, hash, f.backend, layouts[i], {*digests[i], r.streams.vertices}, slots[i]};
}

template class Store<Reference>;
template class Store<BufferReference>;
}
