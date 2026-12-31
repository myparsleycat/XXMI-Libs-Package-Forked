#include "../globals.h"
#include "Program.h"
#include "Runtime.h"
#include "Capture.h"
#include "../lod/Geometry.h"
#include "../lod/Program.h"
#include "../vk/VkDrawPath.h"
#include "../dx12/Bridge.h"
#include <algorithm>
#include <array>

namespace Mesh {
namespace {
using Target = ResourceCopyTargetType;

bool fixed(const ResourceCopyTarget &target)
{
	return !target.slot_expression && !target.IsRange() && !target.custom_resource_pool &&
		!target.slot_filter && target.evaluation_mode == ResourceCopyTargetEvaluationMode::RESOURCE;
}

struct Commands {
	std::vector<CommandListCommand *> items;
	std::array<const CommandList *, MAX_COMMAND_LIST_RECURSION> stack;
	unsigned visited = 0;

	bool expand(CommandList &list, unsigned depth = 0)
	{
		if (list.ResolveCommandList() != &list || list.runtime_populated || list.material_scope() ||
		    (!list.commands.empty() && !list.program) ||
		    depth == stack.size() || std::find(stack.begin(), stack.begin() + depth, &list) != stack.begin() + depth)
			return false;
		stack[depth] = &list;
		for (auto &command : list.commands) {
			if (++visited > 256)
				return false;
			if (auto *run = dynamic_cast<RunExplicitCommandList *>(command.get())) {
				auto *target = run->command_list_section;
				if (!target)
					return false;
				if (run->run_pre_and_post_together) {
					if (!expand(target->command_list, depth + 1) || !expand(target->post_command_list, depth + 1))
						return false;
				} else if (!expand(list.post ? target->post_command_list : target->command_list, depth + 1))
					return false;
			} else
				items.push_back(command.get());
		}
		return true;
	}
};

bool plain(const TextureOverride &section)
{
	return section.iterations.empty() && section.filter_index == FLT_MAX && !section.expand_region_copy &&
		!section.deny_cpu_read && section.override_byte_width == -1 && section.override_num_elements == -1 &&
		section.format == -1 && section.width == -1 && section.height == -1 &&
		section.width_multiply == 1 && section.height_multiply == 1;
}

struct Compiler {
	std::unordered_map<CustomResource *, uint32_t> sizes;

	bool analyse(std::span<TextureOverride> sections, Rule &rule)
	{
		Commands pre, post;
		for (auto &section : sections)
			if (!plain(section) || !pre.expand(section.command_list) || !post.expand(section.post_command_list))
				return false;
		return analyse(sections, rule, pre, post);
	}

	bool analyse(std::span<TextureOverride> sections, Rule &rule, const Commands &pre, const Commands &post)
	{
		rule.sections = uint32_t(sections.size());
		bool skip = false;
		uint32_t slots = 0;
		std::unordered_map<CustomResource *, uint32_t> saved;
		for (auto *command : pre.items) {
			if (auto *copy = dynamic_cast<ResourceCopyOperation *>(command)) {
				if (copy->options != ResourceCopyOptions::REFERENCE || !fixed(copy->src) || !fixed(copy->dst))
					return false;
				if (copy->dst.type == Target::CUSTOM_RESOURCE && copy->src.type == Target::VERTEX_BUFFER) {
					auto *storage = copy->dst.StaticCustomResource();
					if (!storage || !storage->filename.empty() || copy->src.slot >= 32 ||
					    (slots & (1u << copy->src.slot)) || !saved.emplace(storage, copy->src.slot).second)
						return false;
					continue;
				}
				const bool index = copy->dst.type == Target::INDEX_BUFFER;
				if (index ? pre.items.size() != 1 || sections.size() != 1 || !post.items.empty() :
				    copy->dst.type != Target::VERTEX_BUFFER || copy->dst.slot >= 32)
					return false;
				auto *file = copy->StaticFileReference();
				if (!file || file->override_type != CustomResourceType::BUFFER || file->override_byte_width > 0)
					return false;
				const uint32_t stride = index ? (file->override_format == DXGI_FORMAT_R16_UINT ? 2u :
					file->override_format == DXGI_FORMAT_R32_UINT ? 4u : 0u) : uint32_t(file->override_stride);
				if (!stride || stride > 256 || (!index && (slots & (1u << copy->dst.slot))))
					return false;
				auto [it, inserted] = sizes.try_emplace(file);
				if (inserted) {
					FileContents contents;
					if (contents.open(file->filename.c_str()) && contents.identity.size <= UINT32_MAX)
						it->second = uint32_t(contents.identity.size);
				}
				if (!it->second || it->second % stride)
					return false;
				rule.bindings.push_back({index ? UINT32_MAX : copy->dst.slot, stride, it->second / stride,
					uint32_t(G->mesh_resources.size())});
				G->mesh_resources.push_back(file);
				if (index)
					return true;
				slots |= 1u << copy->dst.slot;
			} else if (dynamic_cast<SkipCommand *>(command) && !skip) {
				skip = true;
			} else if (auto *draw = dynamic_cast<DrawCommand *>(command)) {
				float count, first, base;
				if (!skip || command != pre.items.back() || draw->type != DrawCommandType::DRAW_INDEXED ||
				    !draw->args[0].static_evaluate(&count) || !(count >= 3 && count <= 16777216) || uint32_t(count) != count ||
				    uint32_t(count) % 3 || !draw->args[1].static_evaluate(&first) || !(first >= 0 && first <= 16777216) ||
				    uint32_t(first) != first || !draw->args[2].static_evaluate(&base) || base != 0)
					return false;
				rule.index_count = uint32_t(count);
				rule.first_index = uint32_t(first);
			} else
				return false;
		}

		for (auto *command : post.items) {
			auto *copy = dynamic_cast<ResourceCopyOperation *>(command);
			if (!copy || copy->options != ResourceCopyOptions::REFERENCE || !fixed(copy->src) || !fixed(copy->dst) ||
			    copy->src.type != Target::CUSTOM_RESOURCE || copy->dst.type != Target::VERTEX_BUFFER)
				return false;
			auto it = saved.find(copy->src.StaticCustomResource());
			if (it == saved.end() || it->second != copy->dst.slot || !(slots & (1u << it->second)))
				return false;
			saved.erase(it);
		}
		if (!saved.empty() || !slots || skip != rule.indexed() || sections.size() > 4)
			return false;
		if (!rule.indexed())
			return sections.size() == 1 && pre.items.size() == 1 && post.items.empty();
		return std::ranges::all_of(sections, [&](const TextureOverride &section) {
			return section.match_index_count.matches_uint(rule.index_count) &&
				section.match_first_index.matches_uint(rule.first_index);
		});
	}

	void declare(Program &program, TextureOverride &section, uint32_t exact = 0)
	{
		const bool resize = section.override_byte_width > 0 && section.command_list.commands.empty() &&
			section.post_command_list.commands.empty();
		const auto before = G->mesh_resources.size();
		Rule rule;
		BufferAction action{&section};
		Commands pre, post;
		// A plain file swap consumes the game's draw range. Command lists that
		// issue their own draws own their binding sizes, just as for hash matches.
		const auto *copy = pre.expand(section.command_list) && pre.items.size() == 1 &&
			post.expand(section.post_command_list) && post.items.empty() ?
			dynamic_cast<ResourceCopyOperation *>(pre.items.front()) : nullptr;
		if (copy && (copy->dst.type == Target::INDEX_BUFFER || copy->dst.type == Target::VERTEX_BUFFER)) {
			if (!plain(section) || !analyse({&section, 1}, rule, pre, post)) {
				G->mesh_resources.resize(before);
				LogOverlayW(LOG_WARNING, L"Invalid static buffer replacement in [%ls]\n", section.ini_section.c_str());
				return;
			}
			action.replacement = rule.bindings.front();
		}
		if (exact && vk_mods_active && action.replacement)
			program.exact_selectors.emplace(exact, *action.replacement);
		bool accepted = false;
		for (const auto &token : *section.buffer_tokens) {
			if (resize && (!dx12_shim || vk_mods_active || section.has_draw_context_match ||
			    !section.iterations.empty() || !token.skin_input()))
				continue;
			if (const auto &binding = action.replacement; binding && (binding->slot != token.slot ||
			    binding->vertices != token.features.count || (binding->slot != UINT32_MAX && binding->stride != token.layout.stride))) {
				LogOverlayW(LOG_WARNING, L"Buffer fingerprint does not match the replacement slot, count or stride in [%ls]\n", section.ini_section.c_str());
				continue;
			}
			auto &candidates = program.declared[{token.slot, token.layout, token.features.count}];
			auto [it, inserted] = candidates.emplace(token.features.digest, uint32_t(program.selectors.size() + 1));
			if (inserted)
				program.selectors.emplace_back();
			if (!it->second)
				continue;
			auto &selector = program.selectors[it->second - 1];
			auto &group = selector.actions;
			if (std::ranges::any_of(group, [&](const BufferAction &other) { return other.section == &section; }))
				continue;
			if (action.replacement && !section.has_draw_context_match && !section.has_match_priority &&
			    std::ranges::any_of(group, [](const BufferAction &other) {
				    return other.replacement && !other.section->has_draw_context_match && !other.section->has_match_priority;
			    })) {
				it->second = 0;
				LogOverlayW(LOG_WARNING, L"Conflicting unconditional buffer replacements disabled in [%ls]\n", section.ini_section.c_str());
				continue;
			}
			if (resize)
				selector.output_bytes = (std::max)(selector.output_bytes, uint32_t(section.override_byte_width));
			else
				group.push_back(action);
			if (token.slot == UINT32_MAX)
				program.declared_index = true;
			else
				program.declared_slots |= 1u << token.slot;
			accepted = true;
		}
		// Vulkan needs a compiled file binding even for an exact hash hit.
		if (!accepted) {
			if (!exact || !vk_mods_active || !action.replacement) {
				G->mesh_resources.resize(before);
				return;
			}
			const auto &binding = *action.replacement;
			if (binding.slot == UINT32_MAX) {
				program.declared_index = true;
				program.index_counts.insert(binding.vertices);
			} else {
				program.declared_slots |= 1u << binding.slot;
				program.binding_sizes[binding.slot].insert(binding.stride * binding.vertices);
			}
		}
	}
};
}

void ResizeIndex::add(const TextureOverride &section, const std::set<BufferToken> &skin_inputs)
{
	if (section.has_draw_context_match || !section.iterations.empty())
		return;
	for (const auto &token : *section.buffer_tokens) {
		if (token.layout.role == Role::Index)
			continue;
		if (skin_inputs.contains(token)) {
			const auto original = uint64_t(token.features.count) * section.override_byte_stride;
			if (original && original < uint32_t(section.override_byte_width)) {
				auto &bytes = stream_outputs[uint32_t(original)];
				bytes = (std::max)(bytes, uint32_t(section.override_byte_width));
			}
			continue;
		}
		if (section.override_byte_stride && section.override_byte_stride != token.layout.stride)
			continue;
		auto &rules = layouts[token.features.count * token.layout.stride];
		auto it = std::ranges::find(rules, token.layout, &LayoutRules::layout);
		auto &rule = it == rules.end() ? rules.emplace_back(LayoutRules{token.layout}) : *it;
		auto &size = rule.sizes[token.features.digest];
		size.bytes = (std::max)(size.bytes, uint32_t(section.override_byte_width));
		if (section.override_num_elements > 0)
			size.elements = (std::max)(size.elements, uint32_t(section.override_num_elements));
	}
}

ResizeIndex::Size ResizeIndex::match(Bytes initial) const
{
	Size result{};
	const auto found = layouts.find(uint32_t(initial.size()));
	if (found == layouts.end())
		return result;
	for (const auto &rule : found->second) {
		const auto features = fingerprint(rule.layout, initial);
		if (!features)
			continue;
		if (auto it = rule.sizes.find(features->digest); it != rule.sizes.end()) {
			result.bytes = (std::max)(result.bytes, it->second.bytes);
			result.elements = (std::max)(result.elements, it->second.elements);
		}
	}
	return result;
}

ID3D11Buffer *Binding::prepare(ID3D11Device *device, ID3D11DeviceContext *context) const
{
	auto &source = *G->mesh_resources[resource];
	if (source.device != device)
		source.expire(device, context);
	const auto bind = slot == UINT32_MAX ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
	if (!source.substantiated)
		source.Substantiate(device, bind, D3D11_RESOURCE_MISC_FLAG(0));
	if (!source.resource || source.is_null || source.offset || (slot != UINT32_MAX && source.stride != stride))
		return nullptr;
	auto *buffer = static_cast<ID3D11Buffer *>(source.resource);
	// Static file references carry the upload size. An explicit size override
	// can make the actual descriptor differ from the length of the file.
	if (source.override_array == -1 && source.override_byte_width == -1 && source.buf_size) {
		const auto flags = source.override_bind_flags == CustomResourceBindFlags::INVALID ?
			UINT(source.bind_flags) : UINT(source.override_bind_flags);
		return (flags & bind) && source.buf_size == stride * vertices ? buffer : nullptr;
	}
	D3D11_BUFFER_DESC desc;
	buffer->GetDesc(&desc);
	return (desc.BindFlags & bind) && desc.ByteWidth == stride * vertices ? buffer : nullptr;
}

std::shared_ptr<const Program> Program::compile(Mode mode)
{
	G->mesh_resources.clear();
	if (!G->extended_rendering) {
		if (auto snapshots = LodSnapshots::active())
			snapshots->prefer({});
		return {};
	}
	auto result = std::make_shared<Program>();
	static std::atomic<uint64_t> next;
	result->generation = ++next;
	result->mode = mode;
	Compiler compiler;
	for (auto &section : G->buffer_overrides)
		compiler.declare(*result, section);
	for (auto &[hash, sections] : G->mTextureOverrideMap) {
		bool explicit_hash = false;
		for (auto &section : sections) {
			if (!section.buffer_tokens)
				continue;
			explicit_hash = true;
			if (section.buffer_tokens->empty() && !vk_mods_active)
				continue;
			compiler.declare(*result, section, sections.size() == 1 ? hash : 0);
		}
		if (mode == Mode::Disabled || explicit_hash)
			continue;
		const auto &positions = G->dx12_inferred_skin_candidates.position_resources;
		if (auto it = positions.find(hash); hash && it != positions.end() && !it->second.empty())
			result->skin_hashes.insert(hash);
		Rule rule;
		const auto before = G->mesh_resources.size();
		if (!hash || !compiler.analyse(sections, rule)) {
			G->mesh_resources.resize(before);
			continue;
		}
		if (rule.indexed())
			result->by_count.emplace(rule.index_count, hash);
		else {
			const auto &binding = rule.bindings.front();
			result->buffers.emplace(hash, BufferRule{binding, &sections.front()});
			if (binding.slot == UINT32_MAX) {
				result->index_counts.insert(binding.vertices);
				continue;
			}
			result->binding_slots |= 1u << binding.slot;
			result->binding_sizes[binding.slot].insert(binding.stride * binding.vertices);
		}
		result->rules.emplace(hash, std::move(rule));
	}
	if (auto snapshots = LodSnapshots::active()) {
		std::unordered_set<uint32_t> sizes;
		for (const auto &[shape, candidates] : result->declared) {
			if (shape.slot == UINT32_MAX) {
				sizes.insert(shape.count * 2);
				sizes.insert(shape.count * 4);
			} else {
				sizes.insert(shape.count * shape.layout.stride);
			}
		}
		snapshots->prefer(std::move(sizes));
	}
	for (auto &selector : result->selectors)
		std::ranges::sort(selector.actions, [](const BufferAction &a, const BufferAction &b) {
			return TextureOverrideLess(*a.section, *b.section);
		});
	if (mode == Mode::Disabled && result->selectors.empty() && result->exact_selectors.empty()) {
		if (G->gConfigInitialized || !G->gSkipEarlyIncludesLoad)
			LodSnapshots::activate(G->lod_program ? G->lod_program->largest : 0, capture_enabled());
		return {};
	}
	LogInfo("Mesh fingerprints: generation %llu, %zu indexed rules, %zu stream rules, slots %08x, %zu other hashes\n",
		result->generation, result->by_count.size(), result->rules.size() - result->by_count.size(),
		result->watched_slots(), G->mTextureOverrideMap.size() - result->rules.size());
	if (mode != Mode::Disabled)
		result->skin = G->dx12_inferred_skin_candidates.skin;
	std::unordered_set<uint32_t> owners;
	for (const auto &[hash, rule] : result->skin.rules)
		owners.insert(rule.owner);
	for (const auto &[hash, sections] : G->mTextureOverrideMap) {
		if (owners.empty())
			break;
		std::optional<uint32_t> owner;
		bool compatible = true;
		for (const auto &section : sections) {
			if (section.buffer_tokens) {
				compatible = false;
				break;
			}
			const auto part = result->skin.parts.find(&section);
			if (part == result->skin.parts.end()) {
				const auto &pre = section.command_list.commands;
				if (pre.size() == 1 && section.post_command_list.commands.empty() && plain(section) &&
				    dynamic_cast<SkipCommand *>(pre.front().get()))
					continue;
				compatible = false;
				break;
			}
			if (owner && *owner != part->second) {
				compatible = false;
				break;
			}
			owner = part->second;
		}
		if (compatible && owner && owners.contains(*owner))
			result->skin.part_hashes.insert(hash);
	}
	LogInfo("Buffer fingerprints: %zu standalone rules, %zu skin parts, %zu explicit selectors, %zu input layouts\n",
		result->buffers.size(), result->skin.part_hashes.size(), result->selectors.size(), result->declared.size());
	if (!result->skin_hashes.empty())
		LogInfo("Mesh skinning: %zu candidate hashes, %zu producer rules, %zu indexed parts\n",
			result->skin_hashes.size(), result->skin.rules.size(), result->skin.parts.size());
	if (!result->selectors.empty() || !result->exact_selectors.empty() || !result->rules.empty() || !result->buffers.empty() || !result->skin_hashes.empty()) {
		result->runtime = std::make_shared<Runtime>(G->SHADER_CACHE_PATH, LodSnapshots::active());
		Runtime::start(result);
	} else if (G->gConfigInitialized || !G->gSkipEarlyIncludesLoad)
		LodSnapshots::activate(G->lod_program ? G->lod_program->largest : 0, capture_enabled());
	return result;
}
}
