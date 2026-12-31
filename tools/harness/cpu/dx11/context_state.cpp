#include <d3d11_2.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <optional>
#include "../../common/lod.h"
#include <array>
#include <algorithm>
#include <chrono>
#include <memory>
#include <vector>

using Microsoft::WRL::ComPtr;

static unsigned failures;

static void require(HRESULT result, const char *operation)
{
	if (FAILED(result)) {
		std::fprintf(stderr, "%s failed: 0x%08x\n", operation, static_cast<unsigned>(result));
		std::exit(1);
	}
}

static void expect(bool result, const char *contract)
{
	std::printf("%s %s\n", result ? "PASS" : "FAIL", contract);
	if (!result)
		++failures;
}

static auto input_layout(ID3D11Device *device)
{
	constexpr char source[] = "float4 main(float4 position : POSITION) : SV_Position { return position; }";
	ComPtr<ID3DBlob> signature;
	require(D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "main", "vs_4_0",
			0, 0, signature.GetAddressOf(), nullptr), "compile input signature");

	const D3D11_INPUT_ELEMENT_DESC element =
		{ "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
	ComPtr<ID3D11InputLayout> layout;
	require(device->CreateInputLayout(&element, 1, signature->GetBufferPointer(), signature->GetBufferSize(),
			layout.GetAddressOf()), "create input layout");
	return layout;
}

static auto current_layout(ID3D11DeviceContext *context)
{
	ComPtr<ID3D11InputLayout> layout;
	context->IAGetInputLayout(layout.GetAddressOf());
	return layout;
}

static void check_resets(ID3D11Device *device, ID3D11DeviceContext *context)
{
	const auto layout = input_layout(device);

	context->IASetInputLayout(layout.Get());
	context->ClearState();
	expect(!current_layout(context), "ClearState clears the tracked input layout");

	ComPtr<ID3D11DeviceContext> deferred;
	require(device->CreateDeferredContext(0, deferred.GetAddressOf()), "create deferred context");
	deferred->IASetInputLayout(layout.Get());
	ComPtr<ID3D11CommandList> commands;
	require(deferred->FinishCommandList(FALSE, commands.GetAddressOf()), "finish command list");
	expect(!current_layout(deferred.Get()), "FinishCommandList(FALSE) clears the tracked input layout");

	context->IASetInputLayout(layout.Get());
	context->ExecuteCommandList(commands.Get(), TRUE);
	expect(current_layout(context).Get() == layout.Get(), "ExecuteCommandList(TRUE) preserves the input layout");
	context->ExecuteCommandList(commands.Get(), FALSE);
	expect(!current_layout(context), "ExecuteCommandList(FALSE) clears the tracked input layout");
}

static void check_swap(ID3D11Device *device, ID3D11DeviceContext1 *context)
{
	ComPtr<ID3D11Device1> device1;
	require(device->QueryInterface(IID_PPV_ARGS(device1.GetAddressOf())), "query device1");

	const auto first = input_layout(device);
	const auto second = input_layout(device);

	constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	ComPtr<ID3DDeviceContextState> alternate;
	require(device1->CreateDeviceContextState(0, &level, 1, D3D11_SDK_VERSION, __uuidof(ID3D11Device),
			nullptr, alternate.GetAddressOf()), "create alternate context state");

	context->IASetInputLayout(first.Get());
	ComPtr<ID3DDeviceContextState> original;
	context->SwapDeviceContextState(alternate.Get(), original.GetAddressOf());
	expect(!current_layout(context), "fresh context state has no input layout");
	if (!original)
		std::exit(1);

	context->IASetInputLayout(second.Get());
	context->SwapDeviceContextState(original.Get(), nullptr);
	expect(current_layout(context).Get() == first.Get(), "switching back restores the original layout");
	context->SwapDeviceContextState(alternate.Get(), nullptr);
	expect(current_layout(context).Get() == second.Get(), "a switch without an output pointer still saves the layout");
	context->SwapDeviceContextState(nullptr, nullptr);
	expect(current_layout(context).Get() == second.Get(), "a null context state leaves the layout bound");
}

static void check_constant_buffer_ranges(ID3D11Device *device, ID3D11DeviceContext1 *context)
{
	D3D11_BUFFER_DESC desc = {};
	desc.ByteWidth = 512;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ComPtr<ID3D11Buffer> buffer;
	require(device->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()), "create constant buffer");

	constexpr UINT first = 16, count = 16;
	auto *binding = buffer.Get();
	context->VSSetConstantBuffers1(0, 1, &binding, &first, &count);
	ComPtr<ID3D11Buffer> bound;
	UINT bound_first = 0, bound_count = 0;
	context->VSGetConstantBuffers1(0, 1, bound.GetAddressOf(), &bound_first, &bound_count);
	expect(bound.Get() == buffer.Get() && bound_first == first && bound_count == count,
			"the context wrapper forwards D3D11.1 constant buffer ranges");
}

enum class LodCase { Direct, Split, Skin, Guarded, SeparateUV, Contested, Discard, Execute, Ranges, Pressure, Descriptor, Poses, Benchmark, Bindings, Passes, Independent, Updates, Capacity };

template<unsigned Count = 4, unsigned PositionWidth = 3, class Index = uint16_t>
static void check_lod(ID3D11Device *device, ID3D11DeviceContext *context, IDXGISwapChain *swap, UINT base, LodCase mode = LodCase::Direct)
{
	const bool separate_uv = mode == LodCase::SeparateUV;
	const bool skin = mode == LodCase::Skin || mode == LodCase::Guarded || separate_uv;
	const bool split = mode == LodCase::Split;
	const bool updates = mode == LodCase::Updates;
	const bool capacity = mode == LodCase::Capacity;
	const uint16_t unrelated_indices[]{0, 1, 2, 0, 2, 3};
	const auto buffer = [&](const auto &values, UINT bind) {
		D3D11_BUFFER_DESC desc{sizeof(values), skin || updates || capacity ? D3D11_USAGE_DEFAULT : D3D11_USAGE_IMMUTABLE, bind};
		D3D11_SUBRESOURCE_DATA data{&values};
		ComPtr<ID3D11Buffer> result;
		require(device->CreateBuffer(&desc, &data, &result), "create LOD input");
		return result;
	};
	constexpr char source[] = "float4 main(float3 p:POSITION,float4 w:BLENDWEIGHT,uint4 b:BLENDINDICES):SV_Position"
		"{return float4(w.xy,b.xy);}";
	constexpr char skin_source[] = "cbuffer Pose:register(b7){float shift;};"
		"float4 main(float3 p:POSITION,float4 w:BLENDWEIGHT,uint4 b:BLENDINDICES):SV_Position"
		"{return float4(w.x+shift,w.y,b.x,p.x);}";
	constexpr char bindings_source[] = "float4 main(float3 p:POSITION,float4 w:BLENDWEIGHT,uint4 b:BLENDINDICES):SV_Position"
		"{return float4(w.x,p.x,b.xy);}";
	ComPtr<ID3DBlob> code;
	constexpr char independent[] = "float4 main(float3 p:POSITION,float t:TEXCOORD,float4 w:BLENDWEIGHT,uint id:SV_VertexID):SV_Position"
		"{return float4(p.x,t,w.x,id);}";
	const char *program = skin ? skin_source : mode == LodCase::Bindings ? bindings_source :
		mode == LodCase::Independent || updates || capacity ? independent : source;
	require(D3DCompile(program, strlen(program),
		nullptr, nullptr, nullptr, "main", "vs_4_0", 0, 0, &code, nullptr), "compile LOD shader");
	ComPtr<ID3D11VertexShader> shader;
	require(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader), "create LOD shader");
	D3D11_INPUT_ELEMENT_DESC elements[] = {
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, base},
		{"BLENDWEIGHT", 0, split ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R32G32B32A32_FLOAT, base + 2},
		{"BLENDINDICES", 0, split ? DXGI_FORMAT_R32G32_UINT : DXGI_FORMAT_R32G32B32A32_UINT, split ? 1u : base + 2, split ? 0u : 16u},
		{"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, base + 1}
	};
	if (separate_uv)
		elements[1].InputSlot = elements[2].InputSlot = 1;
	ComPtr<ID3D11InputLayout> layout;
	require(device->CreateInputLayout(elements, PositionWidth == 4 && Count == 4 ? 4 : 3,
		code->GetBufferPointer(), code->GetBufferSize(), &layout), "create LOD layout");
	D3D11_SO_DECLARATION_ENTRY output{0, "SV_Position", 0, 0, 4, 0};
	ComPtr<ID3D11GeometryShader> capture;
	const UINT output_stride = 16;
	require(device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(), code->GetBufferSize(),
		&output, 1, &output_stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &capture), "capture LOD vertex output");
	context->GSSetShader(capture.Get(), nullptr, 0);
	const UINT bytes = (split ? 42 : 6) * output_stride;
	D3D11_BUFFER_DESC desc{bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT};
	ComPtr<ID3D11Buffer> stream, readback;
	require(device->CreateBuffer(&desc, nullptr, &stream), "create LOD output");
	desc = {bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
	require(device->CreateBuffer(&desc, nullptr, &readback), "create LOD readback");
	context->IASetInputLayout(layout.Get());
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(shader.Get(), nullptr, 0);
	if (skin) {
		struct {
			float positions[40][4];
			UINT uv[40];
			float weights[40][8];
			uint16_t indices[6];
		} mesh;
		std::ifstream file("Mods/streams.buf", std::ios::binary);
		if (!file.read(reinterpret_cast<char *>(&mesh), sizeof(mesh)))
			std::exit(1);
		const auto positions = buffer(mesh.positions, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
		struct PackedUV {
			float uv;
			uint16_t indices[4];
			float weights[4];
		};
		const PackedUV original_uv[40]{{.75f, {2, 3}, {.625f}}};
		const auto uv = separate_uv ? buffer(original_uv, D3D11_BIND_VERTEX_BUFFER) : buffer(mesh.uv, D3D11_BIND_VERTEX_BUFFER);
		ComPtr<ID3D11InputLayout> draw_layout, history_layout, extended_layout, packed_layout;
		ComPtr<ID3D11VertexShader> draw_shader, history_shader, extended_shader, packed_shader;
		if (separate_uv) {
			D3D11_INPUT_ELEMENT_DESC inputs[4] = {
				{"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0},
				{"TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 1},
				{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 2}
			};
			const auto compile_draw = [&](const auto &source, UINT count, ComPtr<ID3D11VertexShader> &vs, ComPtr<ID3D11InputLayout> &input) {
				ComPtr<ID3DBlob> blob;
				require(D3DCompile(source, sizeof(source)-1, nullptr, nullptr, nullptr, "main", "vs_4_0", 0, 0,
					&blob, nullptr), "compile indexed shader");
				require(device->CreateVertexShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &vs), "create indexed shader");
				require(device->CreateInputLayout(inputs, count, blob->GetBufferPointer(), blob->GetBufferSize(), &input), "create indexed layout");
			};
			compile_draw("float4 main(float4 p:POSITION,float uv:TEXCOORD):SV_Position{return float4(uv,0,0,p.x);}",
				2, draw_shader, draw_layout);
			compile_draw("float4 main(float4 p:POSITION,float uv:TEXCOORD,float3 old:NORMAL):SV_Position{return float4(uv,old.x,0,p.x);}",
				3, history_shader, history_layout);
			inputs[2] = {"TEXCOORD", 1, DXGI_FORMAT_R16G16_UINT, 1, D3D11_APPEND_ALIGNED_ELEMENT};
			compile_draw("float4 main(float4 p:POSITION,float uv:TEXCOORD,uint2 extra:TEXCOORD1):SV_Position{return float4(uv,extra.x,0,p.x);}",
				3, extended_shader, extended_layout);
			inputs[2] = {"TEXCOORD", 1, DXGI_FORMAT_R16G16B16A16_UINT, 1, 4};
			inputs[3] = {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, D3D11_APPEND_ALIGNED_ELEMENT};
			compile_draw("float4 main(float4 p:POSITION,float uv:TEXCOORD,uint4 b:TEXCOORD1,float4 w:TEXCOORD2):SV_Position"
				"{return float4(uv,w.x+b.y,0,p.x);}", 4, packed_shader, packed_layout);
		}
		const auto weights = buffer(mesh.weights, D3D11_BIND_VERTEX_BUFFER);
		const auto indices = buffer(mesh.indices, D3D11_BIND_INDEX_BUFFER);
		ID3D11Buffer *streams[]{positions.Get(), uv.Get(), weights.Get()};
		const UINT strides[]{16, separate_uv ? UINT(sizeof(PackedUV)) : 4u, 32}, offsets[3]{};
		ComPtr<ID3D11Buffer> skinned;
		desc = {sizeof(mesh.positions), D3D11_USAGE_DEFAULT, D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER};
		require(device->CreateBuffer(&desc, nullptr, &skinned), "create skin buffer");
		const auto skin_mesh = [&] {
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
			context->VSSetShader(shader.Get(), nullptr, 0);
			context->IASetInputLayout(layout.Get());
			if (separate_uv) {
				context->IASetVertexBuffers(0, 1, streams, strides, offsets);
				context->IASetVertexBuffers(1, 1, streams + 2, strides + 2, offsets);
			} else {
				context->IASetVertexBuffers(0, 3, streams, strides, offsets);
			}
			context->SOSetTargets(1, skinned.GetAddressOf(), offsets);
			context->Draw(40, 0);
			context->SOSetTargets(0, nullptr, nullptr);
			context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			context->IASetVertexBuffers(0, 1, skinned.GetAddressOf(), strides, offsets);
			if (separate_uv) {
				context->VSSetShader(draw_shader.Get(), nullptr, 0);
				context->IASetInputLayout(draw_layout.Get());
				context->IASetVertexBuffers(1, 1, streams + 1, strides + 1, offsets);
			}
			context->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R16_UINT, 0);
		};
		const auto check_draw = [&](UINT count, float attribute, float position, const char *contract,
			std::optional<float> second = {}) {
			context->SOSetTargets(1, stream.GetAddressOf(), offsets);
			context->DrawIndexed(count, 0, 0);
			context->SOSetTargets(0, nullptr, nullptr);
			context->CopyResource(readback.Get(), stream.Get());
			D3D11_MAPPED_SUBRESOURCE mapped;
			require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read skinned LOD");
			const auto *vertex = static_cast<const float *>(mapped.pData);
			expect(vertex[0] == attribute && vertex[3] == position && (!second || vertex[1] == *second), contract);
			context->Unmap(readback.Get(), 0);
		};
		skin_mesh();
		const auto unrelated = buffer(unrelated_indices, D3D11_BIND_INDEX_BUFFER);
		context->IASetIndexBuffer(unrelated.Get(), DXGI_FORMAT_R16_UINT, 0);
		check_draw(6, .75f, .75f, "unused skin vertices do not identify a draw");
		context->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R16_UINT, 0);
		check_draw(6, .25f, .25f, separate_uv ? "indexed draw reads replacement skin and separate UVs" : "first draw reads replacement skin and weights");
		if (mode == LodCase::Guarded)
			check_draw(6, .75f, .75f, "aborting the UV list restores the original streams");
		if (mode == LodCase::Skin) {
			ComPtr<ID3D11DeviceContext2> proxy;
			require(context->QueryInterface(IID_PPV_ARGS(&proxy)), "query context2");
			context->IASetVertexBuffers(0, 1, streams, strides, offsets);
			proxy->SOSetTargets(1, skinned.GetAddressOf(), offsets);
			proxy->SOSetTargets(0, nullptr, nullptr);
			context->IASetVertexBuffers(0, 1, skinned.GetAddressOf(), strides, offsets);
			check_draw(6, .75f, .75f, "a context2 stream-output binding invalidates the saved pose");
			skin_mesh();
		}
		if (separate_uv) {
			context->VSSetShader(extended_shader.Get(), nullptr, 0);
			context->IASetInputLayout(extended_layout.Get());
			check_draw(6, .75f, .75f, "an appended UV outside the replacement stride keeps the original streams", 2.f);

			context->VSSetShader(packed_shader.Get(), nullptr, 0);
			context->IASetInputLayout(packed_layout.Get());
			check_draw(6, .25f, .25f, "packed indices and weights come from the replacement blend stream", 1.25f);
			check_draw(3, .75f, .75f, "a partial draw reads the original packed layout", 3.625f);

			context->IASetVertexBuffers(2, 1, streams, strides, offsets);
			skin_mesh();
			check_draw(6, .25f, .25f, "unused vb2 does not affect two-stream skinning");
			skin_mesh();
			const PackedUV other_uv[40]{{.5f}};
			const auto other = buffer(other_uv, D3D11_BIND_VERTEX_BUFFER);
			context->IASetVertexBuffers(1, 1, other.GetAddressOf(), strides + 1, offsets);
			context->VSSetShader(history_shader.Get(), nullptr, 0);
			context->IASetInputLayout(history_layout.Get());
			check_draw(6, .5f, .75f, "missing history keeps the original streams", -.5f);
			context->IASetVertexBuffers(1, 1, uv.GetAddressOf(), strides + 1, offsets);
			context->VSSetShader(draw_shader.Get(), nullptr, 0);
			context->IASetInputLayout(draw_layout.Get());
			check_draw(6, .25f, .25f, "a rejected history pass does not lock the UVs of a two-stream draw");
		}
		check_draw(3, .75f, .75f, "partial draw still reads the original vertex streams");
		if (separate_uv) {
			skin_mesh();
			context->VSSetShader(history_shader.Get(), nullptr, 0);
			context->IASetInputLayout(history_layout.Get());
			check_draw(6, .75f, .75f, "a history-only pass starts on the original pose", -.5f);
			ComPtr<ID3D11Buffer> previous = std::move(skinned);
			require(device->CreateBuffer(&desc, nullptr, &skinned), "create second skin output");
			require(swap->Present(0, 0), "advance skin frame");
			const float shift[4]{.25f};
			const auto pose = buffer(shift, D3D11_BIND_CONSTANT_BUFFER);
			context->VSSetConstantBuffers(7, 1, pose.GetAddressOf());
			skin_mesh();
			ID3D11Buffer *empty = nullptr;
			context->VSSetConstantBuffers(7, 1, &empty);

			context->VSSetShader(history_shader.Get(), nullptr, 0);
			context->IASetInputLayout(history_layout.Get());
			context->IASetVertexBuffers(2, 1, previous.GetAddressOf(), strides, offsets);
			check_draw(6, .25f, .5f, "vb2 reads the replacement from the previous pose", .25f);
			context->UpdateSubresource(previous.Get(), 0, nullptr, mesh.positions, 0, 0);
			check_draw(6, .75f, 1.f, "overwriting history keeps all original streams", -.5f);
			context->VSSetShader(draw_shader.Get(), nullptr, 0);
			context->IASetInputLayout(draw_layout.Get());
		}
		for (auto &position : mesh.positions)
			position[0] = .5f;
		context->UpdateSubresource(skinned.Get(), 0, nullptr, mesh.positions, 0, 0);
		check_draw(6, .75f, .5f, "a later write supersedes the skin output");
		context->UpdateSubresource(positions.Get(), 0, nullptr, mesh.positions, 0, 0);
		skin_mesh();
		check_draw(6, .75f, .75f, "a rewritten input cannot reuse its creation hash");
		return;
	}
	if (split) {
		std::ifstream file("Mods/streams.buf", std::ios::binary);
		const auto draw = [&](const auto &mesh, std::optional<float> expected = {}) {
			const auto positions = buffer(mesh.positions, D3D11_BIND_VERTEX_BUFFER);
			const auto uv = buffer(mesh.uv, D3D11_BIND_VERTEX_BUFFER);
			const auto weights = buffer(mesh.weights, D3D11_BIND_VERTEX_BUFFER);
			const auto indices = buffer(mesh.indices, D3D11_BIND_INDEX_BUFFER);
			ID3D11Buffer *streams[]{positions.Get(), uv.Get(), weights.Get()};
			const UINT strides[]{16, sizeof(mesh.uv[0]), 12}, offsets[3]{};
			context->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R16_UINT, 0);
			context->IASetVertexBuffers(0, 3, streams, strides, offsets);
			context->SOSetTargets(1, stream.GetAddressOf(), offsets);
			context->DrawIndexed(42, 0, 0);
			context->SOSetTargets(0, nullptr, nullptr);
			if (!expected)
				return;
			context->CopyResource(readback.Get(), stream.Get());
			D3D11_MAPPED_SUBRESOURCE mapped;
			require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read split LOD");
			expect(*static_cast<const float *>(mapped.pData) == *expected, "split LOD selects weights by geometry");
			context->Unmap(readback.Get(), 0);
		};
		draw(SplitLodInputs<3>(file), .75f);
		SplitLodInputs<2> far_mesh(file);
		auto unrelated = far_mesh;
		for (auto &uv : unrelated.uv)
			uv[0] = 1;
		draw(unrelated, .75f);
		// Vary two streams independently to fill the miss cache without exhausting snapshots.
		for (unsigned i = 0; i < 4096; ++i) {
			unrelated.uv[0][0] = float(2 + i / 64);
			unrelated.indices[0] = 4 + i % 8;
			unrelated.indices[1] = 12 + (i / 8) % 8;
			draw(unrelated);
		}
		draw(far_mesh, .25f);
		draw(far_mesh, .75f);
		return;
	}
	LodInputs<Count, PositionWidth, Index> mesh;
	const auto evict_snapshots = [&] {
		for (UINT i = 0; i < 2048; ++i) {
			const UINT other[]{i, 12345};
			buffer(other, D3D11_BIND_VERTEX_BUFFER);
		}
	};
	const auto benchmark = [&](const char *name, auto draw) {
		using namespace std::chrono;
		constexpr unsigned repeats = 128;
		std::array<double, 100> batches, frames;
		for (size_t frame = 0; frame < frames.size(); ++frame) {
			const auto start = steady_clock::now();
			for (unsigned i = 0; i < repeats; ++i)
				draw(i);
			const auto end = steady_clock::now();
			require(swap->Present(0, 0), "present mesh benchmark");
			frames[frame] = duration<double, std::micro>(steady_clock::now() - start).count();
			batches[frame] = duration<double, std::nano>(end - start).count() / repeats;
		}
		std::sort(batches.begin(), batches.end());
		std::sort(frames.begin(), frames.end());
		printf("%s benchmark p50/p95/p99: %.0f %.0f %.0f ns/draw, %.1f %.1f %.1f us/frame\n",
			name, batches[49], batches[94], batches[98], frames[49], frames[94], frames[98]);
	};
	if (capacity) {
		const UINT flags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE;
		const auto positions = buffer(mesh.positions, flags);
		const auto weights = buffer(mesh.weights, D3D11_BIND_VERTEX_BUFFER);
		D3D11_BUFFER_DESC target{sizeof(mesh.positions), D3D11_USAGE_DEFAULT, flags};
		ComPtr<ID3D11Buffer> unrelated, output;
		require(device->CreateBuffer(&target, nullptr, &unrelated), "create same-size vertex buffer");
		target.BindFlags |= D3D11_BIND_STREAM_OUTPUT;
		require(device->CreateBuffer(&target, nullptr, &output), "create skin output");
		unrelated->GetDesc(&desc);
		expect(desc.ByteWidth == sizeof(mesh.positions), "same-size non-output keeps its size");
		weights->GetDesc(&desc);
		expect(desc.ByteWidth == sizeof(mesh.weights), "producer input retains its original size");
		positions->GetDesc(&desc);
		expect(desc.ByteWidth == sizeof(mesh.positions), "position input retains its original size");
		output->GetDesc(&desc);
		expect(desc.ByteWidth == 10 * output_stride, "reserve space for replacement stream output");
		if (desc.ByteWidth != 10 * output_stride)
			return;
		desc = {desc.ByteWidth, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
		const float empty[10][4]{};
		D3D11_SUBRESOURCE_DATA initial{empty};
		require(device->CreateBuffer(&desc, &initial, readback.ReleaseAndGetAddressOf()), "read expanded SO");
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
		mesh.weights[0][0] = mesh.weights[0][1] = .5f;
		const auto rival = buffer(mesh.weights, D3D11_BIND_VERTEX_BUFFER);
		const UINT strides[]{16, 4, 32}, offsets[3]{};
		for (unsigned frame = 0; frame < 16; ++frame) {
			const bool other = frame % 2;
			ID3D11Buffer *slots[]{positions.Get(), nullptr, other ? rival.Get() : weights.Get()};
			context->IASetVertexBuffers(0, 3, slots, strides, offsets);
			context->SOSetTargets(1, output.GetAddressOf(), offsets);
			context->Draw(4, 0);
			context->SOSetTargets(0, nullptr, nullptr);
			if (frame >= 14) {
				context->CopyResource(readback.Get(), output.Get());
				D3D11_MAPPED_SUBRESOURCE mapped{};
				require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read skin output");
				const auto *rows = static_cast<const float *>(mapped.pData);
				if (other)
					expect(rows[0] == -.5f && rows[2] == .5f, "an unrelated producer sharing the output draws normally");
				else
					expect(rows[0] == .125f && rows[36] == .125f && rows[38] == .25f,
						"a full copy includes the last replacement vertex");
				context->Unmap(readback.Get(), 0);
			}
			require(swap->Present(0, 0), "advance skin output");
		}
		return;
	}
	if (mode == LodCase::Independent || updates) {
		const UINT bind = D3D11_BIND_VERTEX_BUFFER | (sizeof(Index) == 4 ? D3D11_BIND_SHADER_RESOURCE : 0);
		ComPtr<ID3D11Buffer> inputs[]{buffer(mesh.positions, bind), buffer(mesh.uv, bind), buffer(mesh.weights, bind),
			buffer(mesh.indices, D3D11_BIND_INDEX_BUFFER)};
		if (std::getenv("MESH_EVICT"))
			evict_snapshots();
		D3D11_BUFFER_DESC position_desc{};
		inputs[0]->GetDesc(&position_desc);
		printf("position bytes: %u\n", position_desc.ByteWidth);
		if (position_desc.ByteWidth > sizeof(mesh.positions)) {
			ComPtr<ID3D11DeviceContext1> context1;
			require(context->QueryInterface(IID_PPV_ARGS(&context1)), "query copy context");
			for (unsigned method = 0; method < 3; ++method) {
				const UINT bytes = method ? position_desc.ByteWidth : sizeof(mesh.positions);
				D3D11_BUFFER_DESC desc{bytes, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
				std::vector<uint8_t> expected(bytes, 0xff);
				D3D11_SUBRESOURCE_DATA data{expected.data()};
				ComPtr<ID3D11Buffer> copy;
				require(device->CreateBuffer(&desc, &data, &copy), "create readback");
				if (!method)
					context->CopyResource(copy.Get(), inputs[0].Get());
				else if (method == 1)
					context->CopySubresourceRegion(copy.Get(), 0, 0, 0, 0, inputs[0].Get(), 0, nullptr);
				else
					context1->CopySubresourceRegion1(copy.Get(), 0, 0, 0, 0, inputs[0].Get(), 0, nullptr, 0);
				D3D11_MAPPED_SUBRESOURCE mapped{};
				require(context->Map(copy.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read copy");
				memcpy(expected.data(), mesh.positions, sizeof(mesh.positions));
				expect(!memcmp(mapped.pData, expected.data(), bytes), "unboxed copy preserves the original buffer range");
				context->Unmap(copy.Get(), 0);
			}
		}
		const UINT strides[]{16, 4, 32}, zero = 0;
		const auto draw = [&](UINT i) {
			ID3D11Buffer *slots[3]{};
			const UINT offsets[3]{};
			if (i < 3)
				slots[i] = inputs[i].Get();
			context->IASetVertexBuffers(0, 3, slots, strides, offsets);
			context->IASetIndexBuffer(i == 3 ? inputs[i].Get() : nullptr, sizeof(Index) == 4 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
			if (i < 3)
				context->Draw(3, 0);
			else
				context->DrawIndexed(6, 0, 0);
		};
		for (UINT frame = 0; frame < 16; ++frame) {
			if (updates && frame == 12) {
				float uv[Count]{.625f};
				context->UpdateSubresource(inputs[1].Get(), 0, nullptr, uv, 0, 0);
				ComPtr<ID3D11DeviceContext> deferred;
				require(device->CreateDeferredContext(0, &deferred), "create deferred context");
				mesh.weights[0][0] = .875f;
				deferred->UpdateSubresource(inputs[2].Get(), 0, nullptr, mesh.weights, 0, 0);
				ComPtr<ID3D11CommandList> list;
				require(deferred->FinishCommandList(FALSE, &list), "record blend update");
				context->ExecuteCommandList(list.Get(), TRUE);
				mesh.indices[0] = 1;
				const auto changed = buffer(mesh.indices, D3D11_BIND_INDEX_BUFFER);
				context->CopyResource(inputs[3].Get(), changed.Get());
			}
			float result[4]{};
			for (UINT i = 0; i < 4; ++i) {
				context->SOSetTargets(1, stream.GetAddressOf(), &zero);
				draw(i);
				context->SOSetTargets(0, nullptr, nullptr);
				context->CopyResource(readback.Get(), stream.Get());
				D3D11_MAPPED_SUBRESOURCE mapped;
				require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read independent buffer");
				result[i] = static_cast<const float *>(mapped.pData)[i];
				context->Unmap(readback.Get(), 0);
			}
			printf("independent: %.3f %.3f %.3f %.0f\n", result[0], result[1], result[2], result[3]);
			if (updates && frame == 11)
				expect(result[0] == .125f && result[1] == .375f && result[2] == .25f && result[3] == 2,
					"unchanged default buffers use the original upload");
			if (updates && frame >= 12)
				expect(result[0] == .125f && result[1] == .625f && result[2] == .875f && result[3] == 1,
					"updates invalidate only the buffers written");
			require(swap->Present(0, 0), "advance isolated buffers");
		}
		if (const auto *enabled = std::getenv("MESH_BENCH"); enabled && *enabled == '1') {
			benchmark("buffer", [&](unsigned i) { draw(i % 4); });
			ID3D11Buffer *slots[]{inputs[0].Get(), inputs[1].Get(), inputs[2].Get()};
			const UINT offsets[3]{};
			benchmark("combined buffer", [&](unsigned) {
				context->IASetVertexBuffers(0, 3, slots, strides, offsets);
				context->IASetIndexBuffer(inputs[3].Get(), sizeof(Index) == 4 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
				context->DrawIndexed(6, 0, 0);
			});
		}
		return;
	}
	const auto positions = buffer(mesh.positions, D3D11_BIND_VERTEX_BUFFER);
	const auto uv = buffer(mesh.uv, D3D11_BIND_VERTEX_BUFFER);
	const auto weights = buffer(mesh.weights, D3D11_BIND_VERTEX_BUFFER |
		(mode == LodCase::Descriptor || (mode == LodCase::Bindings && sizeof(Index) == 4) ? D3D11_BIND_SHADER_RESOURCE : 0));
	const auto indices = buffer(mesh.indices, D3D11_BIND_INDEX_BUFFER);
	context->IASetIndexBuffer(indices.Get(), sizeof(Index) == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT, 0);
	ID3D11Buffer *streams[]{positions.Get(), uv.Get(), weights.Get()};
	const UINT strides[]{sizeof(mesh.positions[0]), 4, 32}, offsets[]{0, 0, 0};
	context->IASetVertexBuffers(base, 3, streams, strides, offsets);
	const auto check_weights = [&](UINT count, float weight, const char *contract) {
		context->SOSetTargets(1, stream.GetAddressOf(), offsets);
		context->DrawIndexed(count, 0, 0);
		context->SOSetTargets(0, nullptr, nullptr);
		ComPtr<ID3D11Buffer> actual;
		context->IAGetVertexBuffers(base + 2, 1, &actual, nullptr, nullptr);
		if (mode != LodCase::Bindings || sizeof(Index) == 4)
			expect(actual.Get() == weights.Get(), "LOD restores original weights");
		if (mode == LodCase::Bindings && sizeof(Index) == 4) {
			context->IAGetVertexBuffers(base, 1, actual.ReleaseAndGetAddressOf(), nullptr, nullptr);
			expect(actual.Get() == positions.Get(), "a recovered position stream is scoped to its draw");
		}
		context->CopyResource(readback.Get(), stream.Get());
		D3D11_MAPPED_SUBRESOURCE mapped;
		require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read LOD vertex output");
		const auto *vertex = static_cast<const float *>(mapped.pData);
		if (contract)
			expect(vertex[0] == weight && vertex[1] == 1 - weight && vertex[2] == 0 && vertex[3] == 1, contract);
		else if (mode == LodCase::Bindings)
			printf("mesh bindings: %.3f %.3f\n", vertex[0], vertex[1]);
		else
			printf("mesh weights: %.2f %.2f\n", vertex[0], vertex[1]);
		context->Unmap(readback.Get(), 0);
	};
	if constexpr (PositionWidth == 4) {
		if (mode == LodCase::Passes) {
			check_weights(6, .75f, "the first pass has no published recovery");
			for (unsigned i = 0; i < 256; ++i)
				context->DrawIndexed(6, 0, 0);
			check_weights(6, .75f, "later passes in the first frame keep the original mesh");
			require(swap->Present(0, 0), "finish the first mesh frame");
		}
		if (mode == LodCase::Poses) {
			ComPtr<ID3D11Buffer> poses[2];
			D3D11_BUFFER_DESC pose{sizeof(mesh.positions), D3D11_USAGE_DEFAULT,
				D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER};
			for (auto &output : poses)
				require(device->CreateBuffer(&pose, nullptr, &output), "create mesh pose");
			for (unsigned frame = 0; frame < 12; ++frame) {
				const auto &current = poses[frame % 2];
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
				context->IASetVertexBuffers(0, 1, positions.GetAddressOf(), strides, offsets);
				context->SOSetTargets(1, current.GetAddressOf(), offsets);
				context->Draw(4, 0);
				const bool appended = frame == 6 && sizeof(Index) == 4;
				if (appended)
					context->Draw(4, 0);
				context->SOSetTargets(0, nullptr, nullptr);
				context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				if (frame && sizeof(Index) == 4) {
					context->IASetVertexBuffers(0, 1, poses[1 - frame % 2].GetAddressOf(), strides, offsets);
					check_weights(6, .75f, "previous pose does not inherit the current match");
				}
				context->IASetVertexBuffers(0, 1, current.GetAddressOf(), strides, offsets);
				check_weights(6, 0, nullptr);
				if (appended)
					check_weights(6, .75f, "an appended stream is no longer a complete producer");
				else if (frame >= 8 && sizeof(Index) == 2)
					check_weights(6, .25f, "a second consumer uses the same current pose");
				if (sizeof(Index) == 4) {
					context->IASetVertexBuffers(0, 1, positions.GetAddressOf(), strides, offsets);
					context->UpdateSubresource(current.Get(), 0, nullptr, mesh.positions, 0, 0);
					context->IASetVertexBuffers(0, 1, current.GetAddressOf(), strides, offsets);
					check_weights(6, .75f, "overwritten pose cannot use the earlier producer");
				}
				require(swap->Present(0, 0), "advance mesh pose");
			}
			return;
		}
		if (mode == LodCase::Pressure) {
			auto large_positions = std::make_unique<std::array<float, 65536 * 4>>();
			auto large_uv = std::make_unique<std::array<UINT, 65536>>();
			auto large_weights = std::make_unique<std::array<float, 65536 * 8>>();
			for (unsigned i = 0; i < large_weights->size(); i += 8)
				(*large_weights)[i] = 1;
			const auto p = buffer(*large_positions, D3D11_BIND_VERTEX_BUFFER);
			const auto t = buffer(*large_uv, D3D11_BIND_VERTEX_BUFFER);
			const auto w = buffer(*large_weights, D3D11_BIND_VERTEX_BUFFER);
			ID3D11Buffer *large[]{p.Get(), t.Get(), w.Get()};
			ComPtr<ID3D11CommandList> lists[3];
			UINT serial = 0;
			for (auto &list : lists) {
				ComPtr<ID3D11DeviceContext> deferred;
				require(device->CreateDeferredContext(0, &deferred), "create mesh queue context");
				deferred->IASetInputLayout(layout.Get());
				deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				deferred->IASetVertexBuffers(0, 3, large, strides, offsets);
				deferred->VSSetShader(shader.Get(), nullptr, 0);
				deferred->GSSetShader(capture.Get(), nullptr, 0);
				for (unsigned i = 0; i < 80; ++i) {
					UINT triangle[]{0, 1, 2, 0, 2, 3, ++serial};
					auto ib = buffer(triangle, D3D11_BIND_INDEX_BUFFER);
					deferred->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R32_UINT, 0);
					deferred->SOSetTargets(1, stream.GetAddressOf(), offsets);
					deferred->DrawIndexed(6, 0, 0);
				}
				require(deferred->FinishCommandList(FALSE, &list), "finish mesh queue list");
			}
			for (auto &list : lists)
				context->ExecuteCommandList(list.Get(), TRUE);
			D3D11_BUFFER_DESC desc{sizeof(mesh.positions), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER};
			D3D11_SUBRESOURCE_DATA data{mesh.positions};
			ComPtr<ID3D11Buffer> changed;
			require(device->CreateBuffer(&desc, &data, &changed), "create writable positions");
			context->IASetVertexBuffers(0, 1, changed.GetAddressOf(), strides, offsets);
			const D3D11_BOX region{0, 0, 0, 4, 1, 1};
			const float value = .25f;
			context->UpdateSubresource(changed.Get(), 0, &region, &value, 0, 0);
			for (unsigned i = 0; i < 24; ++i) {
				check_weights(6, .75f, "partial write keeps the original mesh");
				require(swap->Present(0, 0), "advance mesh pressure");
			}
			return;
		}
		if (mode == LodCase::Ranges) {
			Index parts[12];
			memcpy(parts, mesh.indices, sizeof(mesh.indices));
			memcpy(parts + 6, mesh.indices, sizeof(mesh.indices));
			const auto combined = buffer(parts, D3D11_BIND_INDEX_BUFFER);
			context->IASetIndexBuffer(combined.Get(), DXGI_FORMAT_R32_UINT, 0);
			for (unsigned frame = 0; frame < 12; ++frame) {
				context->SOSetTargets(1, stream.GetAddressOf(), offsets);
				context->DrawIndexed(6, 0, 0);
				context->SOSetTargets(1, stream.GetAddressOf(), offsets);
				context->DrawIndexed(6, 6, 0);
				context->SOSetTargets(0, nullptr, nullptr);
				require(swap->Present(0, 0), "advance mesh ranges");
			}
			return;
		}
		if (mode == LodCase::Discard || mode == LodCase::Execute) {
			ComPtr<ID3D11DeviceContext> deferred;
			require(device->CreateDeferredContext(0, &deferred), "create deferred mesh context");
			deferred->IASetInputLayout(layout.Get());
			deferred->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
			deferred->VSSetShader(shader.Get(), nullptr, 0);
			deferred->GSSetShader(capture.Get(), nullptr, 0);
			deferred->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R16_UINT, 0);
			deferred->IASetVertexBuffers(base, 3, streams, strides, offsets);
			deferred->SOSetTargets(1, stream.GetAddressOf(), offsets);
			deferred->DrawIndexed(6, 0, 0);
			ComPtr<ID3D11CommandList> commands;
			require(deferred->FinishCommandList(FALSE, &commands), "finish mesh command list");
			if (mode == LodCase::Execute)
				context->ExecuteCommandList(commands.Get(), TRUE);
			for (unsigned frame = 0; frame < 12; ++frame)
				require(swap->Present(0, 0), "advance deferred mesh frame");
			return;
		}
		for (unsigned frame = 0; frame < 12; ++frame) {
			if (mode == LodCase::Bindings && sizeof(Index) == 2)
				context->IASetVertexBuffers(base, 3, streams, strides, offsets);
			check_weights(6, 0, nullptr);
			require(swap->Present(0, 0), "advance mesh frame");
		}
		if (mode == LodCase::Benchmark) {
			benchmark("mesh", [&](unsigned) { context->DrawIndexed(6, 0, 0); });
			check_weights(6, 0, nullptr);
		}
		return;
	}
	if constexpr (Count != 40)
		context->DrawIndexed(3, 0, 0);
	check_weights(6, .75f, "an incomplete observation keeps the original weights");
	if (mode == LodCase::Contested) {
		check_weights(6, .75f, "shared landmarks cannot qualify a competing mesh");
		return;
	}
	check_weights(6, .25f, "LOD applies the replacement weights to the matching draw");
	check_weights(3, .75f, "a partial draw keeps the original weights");
	if constexpr (Count == 40) {
		const uint32_t short_uv[4]{};
		const auto partial = buffer(short_uv, D3D11_BIND_VERTEX_BUFFER);
		context->IASetVertexBuffers(1, 1, partial.GetAddressOf(), strides + 1, offsets);
		check_weights(6, .75f, "a cached mesh still requires a full UV stream");
		context->IASetVertexBuffers(1, 1, uv.GetAddressOf(), strides + 1, offsets);
		const auto unrelated = buffer(unrelated_indices, D3D11_BIND_INDEX_BUFFER);
		context->IASetIndexBuffer(unrelated.Get(), DXGI_FORMAT_R16_UINT, 0);
		check_weights(6, .75f, "a cached mesh does not replace an unrelated index buffer");
		context->IASetIndexBuffer(indices.Get(), DXGI_FORMAT_R16_UINT, 0);
		check_weights(6, .25f, "a rejected index buffer does not invalidate a matching draw");
		const uint16_t alternate[]{0, 6, 5, 0, 5, 4};
		const auto evicted = buffer(alternate, D3D11_BIND_INDEX_BUFFER);
		evict_snapshots();
		context->IASetIndexBuffer(evicted.Get(), DXGI_FORMAT_R16_UINT, 0);
		check_weights(6, .75f, "missing index data keeps the original draw");
		require(swap->Present(0, 0), "advance index readback frame");
		check_weights(6, .25f, "a matching index buffer recovers after snapshot eviction");
		return;
	}
	if constexpr (Count == 4) {
		// The previous position buffer is still bound, but the layout reads another slot.
		elements[0].InputSlot = base + 3;
		ComPtr<ID3D11InputLayout> other;
		require(device->CreateInputLayout(elements, 3, code->GetBufferPointer(), code->GetBufferSize(), &other),
			"create alternate position layout");
		context->IASetVertexBuffers(base + 3, 1, streams, strides, offsets);
		context->IASetInputLayout(other.Get());
		check_weights(6, .75f, "LOD ignores slots missing from the input layout");
		context->IASetInputLayout(layout.Get());
		if (base) {
			for (unsigned i = 0; i < 601; ++i)
				require(swap->Present(0, 0), "expire LOD history");
		} else {
			evict_snapshots();
		}
	}
	const auto compact = [&](const auto &values) {
		char data[(Count == 6 ? 4 : 3) * sizeof(values[0])]{};
		compact_lod(data, values);
		return buffer(data, D3D11_BIND_VERTEX_BUFFER);
	};
	const auto p = compact(mesh.positions), t = compact(mesh.uv), w = compact(mesh.weights);
	const uint16_t triangle[]{0, 1, 2};
	const auto ib = buffer(triangle, D3D11_BIND_INDEX_BUFFER);
	ID3D11Buffer *reduced[]{p.Get(), t.Get(), w.Get()};
	const auto deadline = GetTickCount64() + 5000;
	for (unsigned frame = 0;; ++frame) {
		require(swap->Present(0, 0), "advance LOD frame");
		if (Count == 4 && !base && frame == 16) {
			// The first two trips had no source bytes. Upload identical data without rebinding.
			buffer(mesh.positions, D3D11_BIND_VERTEX_BUFFER);
			buffer(mesh.uv, D3D11_BIND_VERTEX_BUFFER);
			buffer(mesh.weights, D3D11_BIND_VERTEX_BUFFER);
			buffer(mesh.indices, D3D11_BIND_INDEX_BUFFER);
		}
		const bool use_compact = (frame / 2) % 2;
		context->IASetIndexBuffer(use_compact ? ib.Get() : indices.Get(), DXGI_FORMAT_R16_UINT, 0);
		context->IASetVertexBuffers(base, 3, use_compact ? reduced : streams, strides, offsets);
		context->SOSetTargets(1, stream.GetAddressOf(), offsets);
		context->DrawIndexed(use_compact ? 3 : 6, 0, 0);
		context->SOSetTargets(0, nullptr, nullptr);
		if (frame < 63 || frame % 4 != 3)
			continue;
		context->CopyResource(readback.Get(), stream.Get());
		D3D11_MAPPED_SUBRESOURCE mapped;
		require(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "read compact LOD");
		const auto *v = static_cast<const float *>(mapped.pData);
		const bool original = v[0] == .75f && v[1] == .25f && v[2] == 0 && v[3] == 1 && v[4] == .75f && v[8] == .75f;
		const bool translated = v[0] == .5f && v[1] == .5f && v[2] == 0 && v[3] == 1 && v[4] == .25f && v[8] == .25f;
		context->Unmap(readback.Get(), 0);
		if (!original || GetTickCount64() >= deadline) {
			expect(translated, "compact LOD reorders translated weights by original vertex");
			break;
		}
		Sleep(1);
	}
}

static uint64_t reference_bytes(bool separate)
{
	WIN32_FIND_DATAW file;
	auto search = FindFirstFileW(separate ? L"ShaderCache\\Shaders\\v2\\Observations\\Buffers\\*.bin" :
		L"ShaderCache\\Shaders\\v2\\Observations\\Mesh\\*.bin", &file);
	if (search == INVALID_HANDLE_VALUE)
		return 0;
	uint64_t bytes = 0;
	unsigned count = 0;
	do {
		bytes += file.nFileSizeLow;
		++count;
	} while (FindNextFileW(search, &file));
	FindClose(search);
	return separate && count < 4 ? 0 : bytes;
}

int wmain(int argc, wchar_t **argv)
{
	const bool wait_for_reference = argc == 4 && !wcscmp(argv[3], L"--wait-for-reference");
	if (wait_for_reference)
		--argc;
	if ((argc != 2 && argc != 3) || !SetCurrentDirectoryW(argv[1]))
		return 1;
	const bool separate = wait_for_reference && !wcscmp(argv[2], L"independent");
	const auto before = wait_for_reference ? reference_bytes(separate) : 0;
	const HMODULE module = LoadLibraryW(L".\\d3d11.dll");
	if (!module)
		return 1;
	const auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(GetProcAddress(module, "D3D11CreateDeviceAndSwapChain"));
	if (!create)
		return 1;

	D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<IDXGISwapChain> swap;
	DXGI_SWAP_CHAIN_DESC desc{};
	desc.OutputWindow = CreateWindowW(L"STATIC", L"LOD", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
	desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	desc.BufferCount = desc.SampleDesc.Count = 1;
	desc.Windowed = TRUE;
	require(create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
			&desc, &swap, &device, nullptr, &context), "create WARP device");

	ComPtr<ID3D11DeviceContext1> context1;
	require(context->QueryInterface(IID_PPV_ARGS(context1.GetAddressOf())), "query context1");
	check_resets(device.Get(), context.Get());
	check_constant_buffer_ranges(device.Get(), context1.Get());
	check_swap(device.Get(), context1.Get());
	if (argc == 3 && !wcscmp(argv[2], L"independent"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Independent);
	else if (argc == 3 && !wcscmp(argv[2], L"capacity"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Capacity);
	else if (argc == 3 && !wcscmp(argv[2], L"updates32"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Updates);
	else if (argc == 3 && !wcscmp(argv[2], L"independent32"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Independent);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-discard"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Discard);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-execute"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Execute);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh32"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-bindings"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Bindings);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-bindings32"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Bindings);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-bench"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Benchmark);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-passes"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Passes);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-ranges"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Ranges);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-pressure"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Pressure);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-descriptor"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Descriptor);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-so"))
		check_lod<4, 4>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Poses);
	else if (argc == 3 && !wcscmp(argv[2], L"mesh-so32"))
		check_lod<4, 4, uint32_t>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Poses);
	else if (argc == 3 && !wcscmp(argv[2], L"skin"))
		check_lod(device.Get(), context.Get(), swap.Get(), 0, LodCase::Skin);
	else if (argc == 3 && !wcscmp(argv[2], L"guarded"))
		check_lod(device.Get(), context.Get(), swap.Get(), 0, LodCase::Guarded);
	else if (argc == 3 && !wcscmp(argv[2], L"separate-uv"))
		check_lod(device.Get(), context.Get(), swap.Get(), 0, LodCase::SeparateUV);
	else if (argc == 3 && !wcscmp(argv[2], L"split"))
		check_lod(device.Get(), context.Get(), swap.Get(), 0, LodCase::Split);
	else if (argc == 3 && !wcscmp(argv[2], L"automatic"))
		check_lod<40>(device.Get(), context.Get(), swap.Get(), 0);
	else if (argc == 3 && !wcscmp(argv[2], L"contested"))
		check_lod<40>(device.Get(), context.Get(), swap.Get(), 0, LodCase::Contested);
	else if (argc == 3 && !wcscmp(argv[2], L"padded"))
		check_lod<6>(device.Get(), context.Get(), swap.Get(), 0);
	else
		check_lod(device.Get(), context.Get(), swap.Get(), argc == 3 ? 3 : 0);
	if (wait_for_reference) {
		// A new pose can extend a shard that existed before the worker started.
		const auto deadline = GetTickCount64() + 5000;
		while (reference_bytes(separate) <= before) {
			if (GetTickCount64() >= deadline) {
				expect(false, "the learning process saves its references before shutdown");
				break;
			}
			Sleep(1);
		}
	}
	swap.Reset();
	DestroyWindow(desc.OutputWindow);
	return failures ? 2 : 0;
}
