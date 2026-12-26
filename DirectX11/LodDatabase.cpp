#include "LodDatabase.h"
#include "Globals.h"
#include "IniHandler.h"
#include "Overlay.h"
#include "ShaderCache.h"
#include "../ThirdPartyLibs/nlohmann/json.hpp"
#include <filesystem>
#include <fstream>
#include <format>
#include <mutex>

namespace LodMapping {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Part, hash, width, count, first, base, offset, upload_bytes)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Signature, vs, ps, instances, first_instance, layout, source, target, vulkan, bones)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Hint, hash, first, count)

namespace {
namespace fs = std::filesystem;
using nlohmann::json;
using Hints = std::set<std::pair<Hint, Hint>>;
constexpr size_t limit = 4096;
constexpr size_t max_bytes = 16 << 20;

struct Store {
	uint64_t build;
	std::set<Signature> verified, candidates;
	Hints active, disabled;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Store, build, verified, candidates, active, disabled)

std::mutex jobs;
std::atomic<uint64_t> epoch, scan_id;
fs::path path;
bool writing, scanning;
std::optional<Hints> scanned;
std::optional<Store> pending;

void extract(const Definitions &definitions, Hints &out)
{
	for (const auto &[name, hint] : definitions) {
		auto pos = name.rfind(L"lod");
		if (pos == std::wstring::npos || pos + 3 == name.size() ||
				name.find_first_not_of(L"0123456789", pos + 3) != std::wstring::npos)
			continue;
		auto base = name.substr(0, pos);
		if (base.ends_with(L'.') || base.ends_with(L'_'))
			base.pop_back();
		auto it = definitions.find(base);
		if (it == definitions.end())
			it = definitions.find(name.substr(0, pos) + L"0");
		if (it != definitions.end() && it->second != hint && out.size() < limit)
			out.emplace(it->second, hint);
	}
}

void CALLBACK save(PTP_CALLBACK_INSTANCE instance, void *module)
{
	FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
	for (;;) {
		Store data;
		uint64_t id;
		fs::path destination;
		{
			std::lock_guard guard(jobs);
			if (!pending) {
				writing = false;
				return;
			}
			data = std::move(*pending);
			pending.reset();
			id = epoch;
			destination = path;
		}
		auto temporary = destination;
		temporary += std::format(L".{}.{}.tmp", GetCurrentProcessId(), GetTickCount64());
		bool created = false;
		try {
			std::string bytes = json(data).dump();
			if (bytes.size() > max_bytes)
				throw std::length_error("LOD database exceeds size limit");
			json header{{"version", 2}, {"bytes", bytes.size()}, {"crc32c", crc32c_hw(0, bytes.data(), bytes.size())}};
			std::ofstream file(temporary, std::ios::binary | std::ios::noreplace);
			file.exceptions(std::ios::failbit | std::ios::badbit);
			created = true;
			file << header << '\n' << bytes;
			file.close();
			std::lock_guard guard(jobs);
			if (id == epoch && !pending) {
				if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
					throw std::runtime_error("cannot replace LOD database");
				created = false;
			}
		} catch (const std::exception &error) {
			LogOverlay(LOG_WARNING, "LOD save failed (%s)\n", error.what());
		}
		if (created && !DeleteFileW(temporary.c_str()))
			LogInfo("Cannot remove LOD temporary file %S\n", temporary.c_str());
	}
}

struct File {
	fs::path name;
	uintmax_t size;
	fs::file_time_type modified;
	bool operator==(const File &) const = default;
};

std::vector<File> inventory(const fs::path &root, uint64_t id)
{
	std::vector<File> files;
	for (fs::recursive_directory_iterator it(root), end; it != end; ++it) {
		if (scan_id != id)
			return {};
		const auto &name = it->path();
		if (GetFileAttributesW(name.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) {
			it.disable_recursion_pending();
			continue;
		}
		if (_wcsicmp(name.extension().c_str(), L".ini") || !it->is_regular_file())
			continue;
		auto relative = name.lexically_relative(root);
		if (!std::ranges::any_of(relative, [](const fs::path &part) { return !_wcsnicmp(part.c_str(), L"disabled", 8); }))
			continue;
		if (files.size() == 16384)
			throw std::length_error("too many disabled definitions");
		files.push_back({name, it->file_size(), it->last_write_time()});
	}
	std::ranges::sort(files, {}, &File::name);
	return files;
}

void CALLBACK read_disabled(PTP_CALLBACK_INSTANCE instance, void *module)
{
	FreeLibraryWhenCallbackReturns(instance, static_cast<HMODULE>(module));
	uint64_t id;
	fs::path root;
	{
		std::lock_guard guard(jobs);
		if (!scanning)
			return;
		id = scan_id;
		root = path.parent_path() / L"Mods";
	}
	try {
		auto files = inventory(root, id);
		Hints result;
		std::vector<wchar_t> sections(65536);
		for (auto &file : files) {
			auto name = file.name.c_str();
			auto n = GetPrivateProfileSectionNamesW(sections.data(), DWORD(sections.size()), name);
			if (n >= sections.size() - 2)
				throw std::length_error("too many INI sections");
			Definitions entries;
			for (auto *p = sections.data(); p < sections.data() + n; p += wcslen(p) + 1) {
				if (scan_id != id)
					return;
				if (_wcsnicmp(p, L"TextureOverride", 15))
					continue;
				wchar_t value[16];
				if (!GetPrivateProfileStringW(p, L"hash", nullptr, value, ARRAYSIZE(value), name))
					continue;
				wchar_t *end;
				auto hash = wcstoul(value, &end, 16);
				if (!hash || *end || wcslen(value) > 8)
					continue;
				std::wstring key(p);
				std::ranges::transform(key, key.begin(), towlower);
				entries[key] = {hash, GetPrivateProfileIntW(p, L"match_first_index", UINT_MAX, name),
					GetPrivateProfileIntW(p, L"match_index_count", UINT_MAX, name)};
			}
			extract(entries, result);
		}
		if (scan_id != id)
			return;
		if (files != inventory(root, id))
			throw std::runtime_error("disabled definitions changed");
		std::lock_guard guard(jobs);
		if (id == scan_id) {
			scanned = std::move(result);
			scanning = false;
		}
	} catch (const std::exception &error) {
		std::lock_guard guard(jobs);
		if (id == scan_id) {
			LogOverlay(LOG_WARNING, "LOD scan failed (%s)\n", error.what());
			scanning = false;
		}
	}
}
}

void Database::close()
{
	std::lock_guard guard(jobs);
	++epoch;
	++scan_id;
	scanning = false;
	scanned.reset();
	pending.reset();
	*this = {};
}

void Database::open(const Definitions &definitions)
{
	wchar_t exe[32768];
	if (!GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe)))
		return;
	auto game = fs::path(exe);
	static const auto identity = ShaderCache::module_identity(GetModuleHandleW(nullptr));
	build = identity;
	std::lock_guard guard(jobs);
	path = fs::path(migoto_directory()) / (game.filename().wstring() + L".lod.json");
	try {
		std::error_code error;
		auto size = fs::file_size(path, error);
		if (!error && size < max_bytes + 256) {
			std::ifstream file(path, std::ios::binary);
			std::string line;
			std::getline(file, line);
			auto header = json::parse(line);
			std::string bytes(std::istreambuf_iterator<char>(file), {});
			if (header.at("version") == 2 && header.at("bytes") == bytes.size() &&
					header.at("crc32c") == crc32c_hw(0, bytes.data(), bytes.size())) {
				auto data = json::parse(bytes).get<Store>();
				if (build && data.build == build && data.verified.size() <= limit && data.candidates.size() <= limit &&
						data.active.size() <= limit && data.disabled.size() <= limit) {
					verified = std::move(data.verified);
					candidates = std::move(data.candidates);
					disabled = std::move(data.disabled);
					active = std::move(data.active);
				}
			}
		}
	} catch (const std::exception &error) {
		LogInfo("Ignored LOD database (%s)\n", error.what());
	}
	auto previous = active.size();
	extract(definitions, active);
	dirty = active.size() != previous;
	LogInfo("LOD database: %zu verified, %zu candidates, %zu active and %zu disabled hints\n",
		verified.size(), candidates.size(), active.size(), disabled.size());
}

void Database::clear()
{
	auto version = build;
	close();
	build = version;
	if (!DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
		LogOverlay(LOG_WARNING, "Cannot remove %S\n", path.c_str());
	else
		LogOverlay(LOG_NOTICE, "LOD mappings cleared\n");
}

void Database::scan()
{
	std::lock_guard guard(jobs);
	++scan_id;
	scanned.reset();
	if (scanning) {
		scanning = false;
		LogOverlay(LOG_NOTICE, "LOD scan cancelled\n");
	} else if ((scanning = ShaderCache::submit_worker(read_disabled))) {
		LogOverlay(LOG_NOTICE, "Scanning disabled mods for LOD definitions\n");
	} else {
		LogOverlay(LOG_WARNING, "Cannot schedule LOD scan\n");
	}
}

void Database::update()
{
	std::lock_guard guard(jobs);
	if (scanned) {
		disabled = std::move(*scanned);
		scanned.reset();
		dirty = true;
		LogOverlay(LOG_NOTICE, "LOD scan complete (%zu hints)\n", disabled.size());
	}
	if (dirty) {
		pending.emplace(build, verified, candidates, active, disabled);
		if (!writing && !(writing = ShaderCache::submit_worker(save))) {
			pending.reset();
			LogOverlay(LOG_WARNING, "Cannot schedule LOD save\n");
		}
		dirty = false;
	}
}

bool Database::known(const Signature &key) const
{
	return verified.contains(key);
}

bool Database::suggested(const Hint &from, const Hint &to) const
{
	for (unsigned mask = 0; mask < 16; ++mask) {
		Hint source{from.hash, mask & 1 ? UINT_MAX : from.first, mask & 2 ? UINT_MAX : from.count};
		Hint target{to.hash, mask & 4 ? UINT_MAX : to.first, mask & 8 ? UINT_MAX : to.count};
		if (active.contains({source, target}) || disabled.contains({source, target}))
			return true;
	}
	return false;
}

void Database::observe(const Signature &key, bool confirmed)
{
	if (confirmed) {
		dirty |= candidates.erase(key) != 0;
		if (verified.size() < limit)
			dirty |= verified.insert(key).second;
	} else if (candidates.size() < limit && !known(key))
		dirty |= candidates.insert(key).second;
}

void Database::invalidate(const Signature &key)
{
	dirty |= verified.erase(key) != 0;
	dirty |= candidates.erase(key) != 0;
}
}
