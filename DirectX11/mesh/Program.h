#pragma once

#include "Features.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ID3D11Buffer;
struct ID3D11Device;
struct ID3D11DeviceContext;
class CustomResource;
struct TextureOverride;

namespace Mesh {
enum class Mode { Disabled, Learn, Recover };

struct Binding {
	uint32_t slot, stride, vertices;
	uint32_t resource;
	ID3D11Buffer *prepare(ID3D11Device *device, ID3D11DeviceContext *context) const;
};

struct Rule {
	std::vector<Binding> bindings;
	std::span<TextureOverride> sections;
	uint32_t index_count = 0, first_index = 0;
	bool indexed() const { return index_count != 0; }
};

struct BufferRule : Binding {
	TextureOverride *section;
};

struct BufferAction {
	TextureOverride *section;
	std::optional<Binding> replacement;
};

struct BufferSelector {
	std::vector<BufferAction> actions;
	uint32_t output_bytes = 0;
};

struct SkinRule {
	const TextureOverride *section;
	const CustomResource *position, *weights, *texcoord;
	uint32_t vertices, bones, stride, uv_stride, owner;
};

struct SkinProgram {
	std::unordered_map<uint32_t, SkinRule> rules;
	std::unordered_map<const TextureOverride *, uint32_t> parts;
	std::unordered_set<uint32_t> part_hashes;
};

struct Program {
	struct Shape {
		uint32_t slot;
		BufferLayout layout;
		uint32_t count;
		Shape(uint32_t slot, BufferLayout layout, uint32_t count)
			: slot(slot), layout(layout), count(count)
		{
			if (layout.role == Role::Index)
				this->layout.stride = 0;
		}
		bool operator==(const Shape &) const = default;
	};
	struct ShapeHash {
		size_t operator()(const Shape &shape) const noexcept
		{
			size_t key = shape.count;
			for (auto field : {shape.slot, uint32_t(shape.layout.role),
				shape.layout.stride, shape.layout.format, shape.layout.offset})
				key = (key ^ field) * 1099511628211ull;
			return key;
		}
	};
	struct DigestHash {
		size_t operator()(const Digest &digest) const noexcept
		{
			size_t key;
			std::memcpy(&key, digest.data(), sizeof(key));
			return key;
		}
	};
	using Selectors = std::unordered_map<Digest, uint32_t, DigestHash>;
	std::shared_ptr<class Runtime> runtime;
	uint64_t generation;
	Mode mode;
	std::unordered_map<uint32_t, Rule> rules;
	std::unordered_map<uint32_t, BufferRule> buffers;
	std::vector<BufferSelector> selectors;
	std::unordered_map<uint32_t, Binding> exact_selectors;
	std::unordered_map<Shape, Selectors, ShapeHash> declared;
	uint32_t declared_slots = 0;
	bool declared_index = false;
	bool declares(uint32_t slot) const
	{
		return slot == UINT32_MAX ? declared_index : slot < 32 && (declared_slots & (1u << slot));
	}
	std::unordered_set<uint32_t> skin_hashes;
	SkinProgram skin;
	std::unordered_set<uint32_t> draw_counts;
	std::array<std::unordered_set<uint32_t>, 32> binding_sizes;
	std::unordered_set<uint32_t> index_counts;
	uint32_t binding_slots = 0;
	uint32_t watched_slots() const { return binding_slots | declared_slots; }
	bool watches_index() const { return declared_index || !index_counts.empty(); }

	static std::shared_ptr<Program> compile(Mode mode, struct ResourceRequirements &requirements);
};

struct ResizeIndex {
	struct Size { uint32_t bytes, elements; };
	struct LayoutRules {
		BufferLayout layout;
		std::unordered_map<Digest, Size, Program::DigestHash> sizes;
	};
	std::unordered_map<uint32_t, std::vector<LayoutRules>> layouts;
	std::unordered_map<uint32_t, uint32_t> stream_outputs;
	void add(const TextureOverride &section, const std::set<BufferToken> &skin_inputs);
	Size match(Bytes initial) const;
};
}
