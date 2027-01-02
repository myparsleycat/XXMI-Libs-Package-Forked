#include "../lock.h"
#include "../IniSections.h"
#include "../globals.h"
#include "Program.h"

#include <algorithm>
#include <cmath>
#include <ranges>

namespace ModEngine {

bool DefineStorage(CustomResource &resource, std::wstring_view lifetime)
{
	auto &storage = resource.storage = std::make_unique<Storage>();
	if (!resource.filename.empty() || resource.initial_data || resource.sampler || resource.override_type == CustomResourceType::VIDEO)
		return false;
	if (lifetime == L"pass") storage->lifetime = Lifetime::Pass;
	else if (lifetime == L"draw") storage->lifetime = Lifetime::Draw;
	else if (lifetime == L"frame") storage->lifetime = Lifetime::Frame;
	else if (lifetime == L"camera") storage->lifetime = Lifetime::Camera;
	else if (lifetime == L"history") storage->lifetime = Lifetime::History;
	else if (lifetime == L"persistent") storage->lifetime = Lifetime::Persistent;
	else return false;
	return true;
}

bool ParseNames(const std::wstring &value, std::vector<std::wstring> &names)
{
	for (auto item : value | std::views::split(L',')) {
		std::wstring_view name(item);
		const auto first = name.find_first_not_of(L" \t");
		if (first == name.npos)
			return false;
		names.emplace_back(name.substr(first, name.find_last_not_of(L" \t") - first + 1));
		std::ranges::transform(names.back(), names.back().begin(), ::towlower);
	}
	return !names.empty();
}

bool CompileAccess(Program &program, const IniSection &section)
{
	bool needs_camera = false;
	for (auto [key, mode] : { std::pair{L"reads", AccessMode::Read}, {L"writes", AccessMode::Write}, {L"previous", AccessMode::Previous} }) {
		auto field = section.kv_map.find(key);
		if (field == section.kv_map.end())
			continue;
		std::vector<std::wstring> names;
		if (!ParseNames(field->second, names))
			return false;
		for (const auto &name : names) {
			std::wstring qualified;
			auto it = customResources.end();
			if (get_namespaced_section_name_lower(&name, &section.ini_namespace, &qualified))
				it = customResources.find(qualified);
			if (it == customResources.end())
				it = customResources.find(name);
			if (it == customResources.end() || !it->second.storage ||
				std::ranges::contains(program.resources, &it->second, &Access::resource))
				return false;
			const auto lifetime = it->second.storage->lifetime;
			if (lifetime == Lifetime::Invalid || (mode == AccessMode::Previous && lifetime != Lifetime::History))
				return false;
			needs_camera |= lifetime == Lifetime::Camera || lifetime == Lifetime::History;
			program.resources.push_back({ &it->second, mode });
		}
	}
	auto camera = section.kv_map.find(L"camera");
	if (camera == section.kv_map.end())
		return !needs_camera;
	auto expression = camera->second;
	std::ranges::transform(expression, expression.begin(), ::towlower);
	CommandListScope globals(1);
	return needs_camera && program.camera.parse(&expression, &section.ini_namespace, &globals);
}

ResourceScope::~ResourceScope()
{
	if (state->resource_scope == this) {
		invalidate_resolved_resources(state);
		state->resource_scope = parent;
	}
	for (auto &binding : bindings)
		if (binding.owns)
			binding.storage->busy.clear(std::memory_order_release);
}

CustomResource *ResourceScope::Resolve(Storage &storage) const
{
	auto it = std::ranges::find(bindings, &storage, &Binding::storage);
	return it == bindings.end() ? nullptr : &it->version->value;
}

bool ResourceScope::Enter(Program &program)
{
	// Presentation replay can roll back Legacy resource pointers, but cannot
	// roll back the contents of a published engine texture.
	if (state->pass != CommandListPass::NORMAL)
		return false;
	unsigned camera = 0;
	if (program.camera.evaluatable) {
		const float id = program.camera.evaluate(state);
		if (!(id >= 0 && id < 16 && std::floor(id) == id))
			return false;
		camera = unsigned(id);
	}
	const unsigned frame = state->frame ? state->frame->number : G->frame_no.load(std::memory_order_relaxed);
	bindings.reserve(program.resources.size());
	for (const auto &access : program.resources) {
		auto &storage = *access.resource->storage;
		const bool write = access.mode == AccessMode::Write;
		const auto lifetime = storage.lifetime;
		const unsigned expected = frame - (access.mode == AccessMode::Previous);
		unsigned slot = lifetime == Lifetime::Camera ? camera : 0;
		if (lifetime == Lifetime::History)
			slot = camera * 2 + expected % 2;

		CustomResource *inherited = nullptr;
		for (auto *outer = parent; outer && !inherited; outer = outer->parent)
			inherited = outer->Resolve(storage);
		if ((write && inherited) || (!write && lifetime == Lifetime::Pass && !inherited))
			return false;

		bool acquire = !inherited;
		if (lifetime == Lifetime::Draw && !inherited) {
			acquire = !std::ranges::contains(state->draw_resources, &storage);
			if (acquire && !write)
				return false;
		}
		if (acquire && storage.busy.test_and_set(std::memory_order_acquire))
			return false;
		bindings.push_back({ &storage, nullptr, write, acquire });
		auto it = storage.versions.find(slot);
		if (write && it != storage.versions.end() && it->second.value.device && it->second.value.device != state->mOrigDevice1) {
			storage.versions.erase(it);
			it = storage.versions.end();
		}
		if (it == storage.versions.end()) {
			if (!write)
				return false;
			it = storage.versions.try_emplace(slot).first;
			auto &value = it->second.value;
			value.name = access.resource->name;
			value.CopyMetadataFrom(*access.resource);
			value.written_by_command_list = true;
		}
		auto &version = it->second;
		bindings.back().version = &version;
		if (!write && ((inherited && inherited != &version.value) ||
			!Ready(version.value, state) ||
			(lifetime != Lifetime::Persistent && version.frame != expected)))
			return false;
	}
	invalidate_resolved_resources(state);
	for (auto &binding : bindings) {
		if (binding.owns && binding.storage->lifetime == Lifetime::Draw) {
			state->draw_resources.push_back(binding.storage);
			binding.owns = false;
		}
		if (binding.write) {
			binding.version->frame = frame;
			auto &value = binding.version->value;
			value.is_null = true;
			value.substantiated = true;
		}
	}
	state->resource_scope = this;
	return true;
}

bool ResourceScope::Finish(bool success)
{
	for (auto &binding : bindings) {
		const auto &value = binding.version->value;
		if (binding.write && !Ready(value, state))
			success = false;
	}
	if (!success)
		for (auto &binding : bindings)
			if (binding.write)
				binding.version->value.is_null = true;
	return success;
}

}
