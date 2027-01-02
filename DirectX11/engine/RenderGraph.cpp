#include "../lock.h"
#include "../IniSections.h"
#include "../desktop/Commands.h"
#include "Program.h"

#include <algorithm>
#include <bit>
#include <ranges>

namespace ModEngine {

const wchar_t *RenderGraph::Compile(const IniSection &section)
{
	auto list = section.kv_map.find(L"passes");
	std::vector<std::wstring> names;
	if (section.malformed || list == section.kv_map.end() || !ParseNames(list->second, names) || names.size() > 64)
		return L"expected a list of 1 to 64 passes";

	std::vector<Node> nodes;
	std::unordered_map<Program*, size_t> indices;
	std::unordered_map<CustomResource*, uint64_t> writers;
	for (const auto &name : names) {
		auto *pass = Find(name, &section.ini_namespace);
		if (!pass || !pass->valid || pass->kind != Kind::Pass || !indices.emplace(pass, nodes.size()).second)
			return L"each entry must name a distinct valid pass";
		const uint64_t bit = uint64_t{1} << nodes.size();
		nodes.push_back({pass, nullptr, bit});
		for (const auto &access : pass->resources)
			if (access.mode == AccessMode::Write && !writers.emplace(access.resource, bit).second)
				return L"multiple passes write the same resource";
	}

	for (const auto &[field, value] : section.kv_map) {
		if (!_wcsicmp(field.c_str(), L"passes"))
			continue;
		auto key = field;
		std::ranges::transform(key, key.begin(), ::towlower);
		const bool fallback = key.starts_with(L"fallback.");
		if (!fallback && !key.starts_with(L"after."))
			return L"expected passes, after.<pass> or fallback.<pass>";
		auto it = indices.find(Find(key.substr(key.find(L'.') + 1), &section.ini_namespace));
		names.clear();
		if (it == indices.end() || !ParseNames(value, names))
			return L"unknown node or empty dependency";
		auto &node = nodes[it->second];
		if (fallback) {
			auto *other = Find(names.front(), &section.ini_namespace);
			if (node.fallback || names.size() != 1 || !other || other->kind != Kind::Pass ||
				!other->valid || indices.contains(other))
				return L"fallback must name one valid pass outside the node list";
			node.fallback = other;
		} else {
			for (const auto &name : names) {
				auto dependency = indices.find(Find(name, &section.ini_namespace));
				if (dependency == indices.end())
					return L"after must refer to a node in this graph";
				node.inputs |= nodes[dependency->second].bit;
			}
		}
	}

	uint64_t ready = 0;
	std::array<uint64_t, 64> successors{};
	std::array<uint64_t, 64> pending{};
	for (size_t i = 0; i < nodes.size(); ++i) {
		auto &node = nodes[i];
		node.fallback_inputs = node.inputs;
		for (auto *pass : {node.pass, node.fallback}) {
			if (!pass)
				continue;
			auto &inputs = pass == node.pass ? node.inputs : node.fallback_inputs;
			std::ptrdiff_t outputs = 0;
			for (const auto &access : pass->resources) {
				auto writer = writers.find(access.resource);
				if (access.mode == AccessMode::Write) {
					if (writer == writers.end() || writer->second != node.bit)
						return L"fallback outputs differ from the primary pass";
					++outputs;
				} else if (access.mode == AccessMode::Read && writer != writers.end()) {
					if (access.resource->storage->lifetime == Lifetime::Pass)
						return L"a pass-local output cannot feed another graph node";
					inputs |= writer->second;
				}
			}
			if (pass == node.fallback && outputs != std::ranges::count(node.pass->resources, AccessMode::Write, &Access::mode))
				return L"fallback must publish every output of the primary pass";
		}
		pending[i] = node.inputs | node.fallback_inputs;
		if (!pending[i])
			ready |= node.bit;
		for (auto bits = pending[i]; bits; bits &= bits - 1)
			successors[std::countr_zero(bits)] |= node.bit;
	}

	order.reserve(nodes.size());
	while (ready) {
		const auto index = std::countr_zero(ready);
		ready &= ready - 1;
		order.push_back(nodes[index]);
		for (auto bits = successors[index]; bits; bits &= bits - 1) {
			const auto next = std::countr_zero(bits);
			pending[next] &= ~nodes[index].bit;
			if (!pending[next])
				ready |= nodes[next].bit;
		}
	}
	return order.size() == nodes.size() ? nullptr : L"dependency cycle";
}

static Result execute(Program &pass, CommandListState *state, bool blocked)
{
	auto *trace = DesktopAnalysis::commands;
	const auto &name = pass.body.command_list.ini_section;
	DesktopAnalysis::CommandBatch::Item item(trace, name, state->post, &name);
	const Result result = blocked ? Result::Blocked : pass.Run(state);
	if (trace) {
		switch (result) {
			case Result::Complete: trace->Result("pass_complete"); break;
			case Result::NoMatch: trace->Result("pass_no_match"); break;
			case Result::MissingResource: trace->Result("pass_missing_resource"); break;
			case Result::MaterialUnavailable: trace->Result("pass_material_unavailable"); break;
			case Result::ShaderUnavailable: trace->Result("pass_shader_unavailable"); break;
			case Result::Blocked: trace->Result("pass_dependency_unavailable"); break;
			case Result::Failed: trace->Result("pass_failed"); break;
		}
	}
	return result;
}

Result RenderGraph::Run(CommandListState *state) const
{
	uint64_t complete = 0;
	for (const auto &node : order) {
		auto result = execute(*node.pass, state, (node.inputs & ~complete) != 0);
		if (node.fallback && result != Result::Complete && result != Result::Failed)
			result = execute(*node.fallback, state, (node.fallback_inputs & ~complete) != 0);
		if (state->aborted)
			return Result::Failed;
		if (result == Result::Complete)
			complete |= node.bit;
	}
	return complete ? Result::Complete : Result::Blocked;
}

}
