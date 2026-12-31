#pragma once

#include "../lod/Observation.h"
#include "Features.h"
#include "../../DxgiFormatSize.h"
#include <cstring>

namespace Mesh {
struct Declaration {
	LodSlots slots{};
	uint8_t indices_declared = 0;
	uint32_t uv_format = 0;
	uint32_t offset = 0, uv_offset = 0, position_extent = 0, uv_extent = 0;

	uint8_t streams = 0;
	bool complete = false;

	explicit operator bool() const { return complete; }

	BufferLayout buffer(uint32_t slot, uint32_t stride) const
	{
		if ((streams & 1) && slot == slots.position && stride >= position_extent)
			return {Role::Position, stride, offset};
		if ((streams & 2) && slot == slots.uv && stride >= uv_extent)
			return {Role::Texcoord, stride, uv_offset, uv_format};
		if ((streams & 4) && slot == slots.blend && indices_declared)
			return {Role::Blend, stride};
		return {Role::Unknown, 0};
	}

	template<class Element>
	static Declaration parse(const Element *inputs, uint32_t count)
	{
		if (!inputs)
			return {};
		Declaration result;
		uint32_t bone_slots = 0, seen = 0, duplicate = 0, unsupported = 0, uv_attributes = 0;
		uint32_t next[32]{}, extent[32]{}, geometry = 0;
		uint32_t color_slot = UINT32_MAX, color_offset = 0;
		bool strict = count == 3 || count == 4;
		for (uint32_t i = 0; i < count; ++i) {
			const auto &e = inputs[i];
			if (e.InputSlot >= 32 || !e.SemanticName || e.InputSlotClass || e.InstanceDataStepRate) {
				if (e.InputSlot < 32)
					unsupported |= 1u << e.InputSlot;
				strict = false;
				continue;
			}
			const auto slot = uint8_t(e.InputSlot);
			const auto bit = 1u << slot;
			const auto offset = input_element_offset(e, next[slot]);
			if (extent[slot] < next[slot])
				extent[slot] = next[slot];
			const bool texcoord = !_stricmp(e.SemanticName, "TEXCOORD");
			// Skin input layouts may alias unused packed attributes to byte zero of POSITION.
			if ((texcoord && !offset && e.Format == DXGI_FORMAT_R8G8B8A8_UNORM) ||
			    (!e.SemanticIndex && offset >= 12 &&
			     ((!_stricmp(e.SemanticName, "NORMAL") && e.Format == DXGI_FORMAT_R32G32B32_FLOAT) ||
			      (!_stricmp(e.SemanticName, "TANGENT") && e.Format == DXGI_FORMAT_R32G32B32A32_FLOAT)))) {
				geometry |= bit;
				strict = false;
				continue;
			}
			const bool color = !_stricmp(e.SemanticName, "COLOR");
			if (color && !e.SemanticIndex && e.Format == DXGI_FORMAT_R32G32B32A32_FLOAT && offset <= 240) {
				color_slot = color_slot == UINT32_MAX ? slot : 32;
				color_offset = offset;
			}
			if (color || (e.SemanticIndex && texcoord)) {
				uv_attributes |= bit;
				strict = false;
				continue;
			}
			if (e.SemanticIndex) {
				unsupported |= bit;
				strict = false;
			} else if (!_stricmp(e.SemanticName, "POSITION") && e.Format == DXGI_FORMAT_R32G32B32_FLOAT &&
			    offset <= 244) {
				result.slots.position = slot;
				result.offset = offset;
				duplicate |= seen & 1;
				seen |= 1;
			} else if (texcoord && offset <= 252 &&
			    (e.Format == DXGI_FORMAT_R32_FLOAT || e.Format == DXGI_FORMAT_R16G16_FLOAT ||
			     e.Format == DXGI_FORMAT_R32G32_FLOAT || e.Format == DXGI_FORMAT_R8G8B8A8_UINT)) {
				result.slots.uv = slot;
				result.uv_format = e.Format;
				result.uv_offset = offset;
				if (offset)
					strict = false;
				duplicate |= seen & 2;
				seen |= 2;
			} else if ((!_stricmp(e.SemanticName, "BLENDWEIGHT") || !_stricmp(e.SemanticName, "BLENDWEIGHTS")) && !offset &&
			    e.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
				result.slots.blend = slot;
				duplicate |= seen & 4;
				seen |= 4;
			} else if (!_stricmp(e.SemanticName, "BLENDINDICES") && offset == 16 &&
			    e.Format == DXGI_FORMAT_R32G32B32A32_UINT) {
				if (result.indices_declared)
					duplicate |= 4;
				bone_slots |= bit;
				result.indices_declared = 1;
			} else {
				unsupported |= 1u << slot;
				strict = false;
			}
		}
		// A depth or shadow pass can expose only COLOR0 of the auxiliary stream.
		if (!(seen & 2) && color_slot < 32) {
			result.slots.uv = uint8_t(color_slot);
			result.uv_offset = color_offset;
			result.uv_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			seen |= 2;
		}
		const auto &slots = result.slots;
		if ((seen & 3) == 3 && slots.position == slots.uv)
			duplicate |= 3;
		if ((seen & 5) == 5 && slots.position == slots.blend)
			duplicate |= 5;
		if ((seen & 6) == 6 && slots.uv == slots.blend)
			duplicate |= 6;
		if (result.indices_declared && bone_slots != (1u << slots.blend))
			duplicate |= 4;
		unsupported |= bone_slots & ~((seen & 4) ? 1u << slots.blend : 0u);
		result.position_extent = extent[slots.position];
		result.uv_extent = extent[slots.uv];
		if (((result.offset ? geometry : 0) | unsupported | uv_attributes) & (1u << slots.position))
			duplicate |= 1;
		if ((geometry | unsupported) & (1u << slots.uv))
			duplicate |= 2;
		if ((geometry | unsupported | uv_attributes) & (1u << slots.blend))
			duplicate |= 4;
		result.streams = uint8_t(seen & ~duplicate);
		result.complete = strict && result.streams == 7 && slots && (count == 3 || result.indices_declared);
		return result;
	}
};
}
