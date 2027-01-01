#pragma once

#include <algorithm>
#include <vector>
#include <d3d12.h>

// A pipeline state stream is a sequence of these, each aligned like a pointer
template <class T>
struct alignas(void*) StreamSubobject {
	D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
	T value;
};

template <class T>
static void append_stream_subobject(std::vector<BYTE> *stream, D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const T &value)
{
	StreamSubobject<T> subobject = {};
	subobject.type = type;
	subobject.value = value;
	const BYTE *bytes = (const BYTE*)&subobject;
	stream->insert(stream->end(), bytes, bytes + sizeof(subobject));
}

// Where the value is in the subobjects that have a pointer in them. Values
// aligned to less than a pointer come right after the type (stream_value).
const size_t STREAM_VALUE = offsetof(StreamSubobject<void*>, value);

template <class T>
static T* stream_value(BYTE *subobject)
{
	return &reinterpret_cast<StreamSubobject<T>*>(subobject)->value;
}

template <class T>
static const T* stream_value(const BYTE *subobject)
{
	return &reinterpret_cast<const StreamSubobject<T>*>(subobject)->value;
}

// Only pointer-free state can cross the capture boundary.
template <class F>
static size_t visit_pipeline_state(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, F visit)
{
#define SUBOBJECT(T) return visit.template operator()<T>();
	switch (type) {
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: SUBOBJECT(D3D12_BLEND_DESC)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: SUBOBJECT(UINT)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: SUBOBJECT(D3D12_RASTERIZER_DESC)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1: SUBOBJECT(D3D12_RASTERIZER_DESC1)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2: SUBOBJECT(D3D12_RASTERIZER_DESC2)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: SUBOBJECT(D3D12_DEPTH_STENCIL_DESC)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: SUBOBJECT(D3D12_DEPTH_STENCIL_DESC1)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2: SUBOBJECT(D3D12_DEPTH_STENCIL_DESC2)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE: SUBOBJECT(D3D12_INDEX_BUFFER_STRIP_CUT_VALUE)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY: SUBOBJECT(D3D12_PRIMITIVE_TOPOLOGY_TYPE)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: SUBOBJECT(D3D12_RT_FORMAT_ARRAY)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: SUBOBJECT(DXGI_FORMAT)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: SUBOBJECT(DXGI_SAMPLE_DESC)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: SUBOBJECT(UINT)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: SUBOBJECT(D3D12_PIPELINE_STATE_FLAGS)
	}
#undef SUBOBJECT
	return 0;
}

// 0 for a subobject this code does not know
static size_t subobject_size(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, BYTE *cache_key = nullptr)
{
	// Streams are pointer-aligned. The producer need not initialize the
	// padding before or after each value, even for identical pipelines.
	auto size = [cache_key]<typename T>() {
		using Part = StreamSubobject<T>;
		if (cache_key) {
			constexpr auto offset = offsetof(Part, value);
			std::fill(cache_key + sizeof(Part::type), cache_key + offset, BYTE{});
			std::fill(cache_key + offset + sizeof(T), cache_key + sizeof(Part), BYTE{});
		}
		return sizeof(Part);
	};
#define SUBOBJECT(T) return size.operator()<T>();
	switch (type) {
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS: SUBOBJECT(D3D12_SHADER_BYTECODE)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: SUBOBJECT(D3D12_INPUT_LAYOUT_DESC)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE: SUBOBJECT(ID3D12RootSignature*)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: SUBOBJECT(D3D12_STREAM_OUTPUT_DESC)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO: SUBOBJECT(D3D12_CACHED_PIPELINE_STATE)
		case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: SUBOBJECT(D3D12_VIEW_INSTANCING_DESC)
	}
#undef SUBOBJECT
	return visit_pipeline_state(type, size);
}
