#include "../../../DirectX11/mesh/Analysis.h"
#include "../../../DirectX11/lod/Observation.h"
#include "../../../DirectX11/mesh/BufferIndex.h"
#include "../../../DirectX11/mesh/Declaration.h"
#include <d3d11.h>
#include "lod.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <utility>

template<class T>
static Mesh::Bytes bytes(const T &array)
{
	return {reinterpret_cast<const uint8_t *>(&array), sizeof(array)};
}

int main()
{
	using namespace Mesh;
	D3D11_INPUT_ELEMENT_DESC attributes[]{
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, D3D11_APPEND_ALIGNED_ELEMENT},
		{"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, D3D11_APPEND_ALIGNED_ELEMENT},
		{"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 2, D3D11_APPEND_ALIGNED_ELEMENT},
		{"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0}
	};
	const auto packed = Declaration::parse(attributes, 4);
	assert(packed && packed.buffer(2, 32).role == Role::Blend);
	assert(!packed.buffer(1, 4).valid());
	attributes[0].AlignedByteOffset = 0;
	attributes[2].InputSlot = 0;
	attributes[2].AlignedByteOffset = 16;
	const auto shared = Declaration::parse(attributes, 4);
	assert(!shared.buffer(0, 32).valid() && shared.buffer(1, 8).valid());

	D3D11_INPUT_ELEMENT_DESC skin[]{
		{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0},
		{"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12},
		{"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24},
		{"TEXCOORD", 4, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0},
		{"BLENDWEIGHTS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 0},
		{"BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT, 2, 16}
	};
	const auto producer = Declaration::parse(skin, 6);
	assert(producer.buffer(2, 32).role == Role::Blend);
	assert(producer.buffer(0, 40).role == Role::Position);
	assert(!Declaration::parse(skin, 5).buffer(2, 32).valid());
	assert(!producer.buffer(0, 24).valid());

	D3D11_INPUT_ELEMENT_DESC layered[]{
		{"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 0},
		{"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 1, 4},
		{"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 1, 8}
	};
	const auto stream = Declaration::parse(layered, 3);
	const BufferLayout channel{Role::Texcoord, 24, 4, DXGI_FORMAT_R16G16_FLOAT};
	assert(stream.buffer(1, 24) == channel && channel.valid());
	assert(!stream.buffer(1, 4).valid());
	assert(!stream.buffer(1, 8).valid());
	const BufferToken layered_token{1, channel, {{}, 7}};
	assert(BufferToken::parse(layered_token.text()) == layered_token);
	layered[1].AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
	assert(Declaration::parse(layered, 3).buffer(1, 24) == channel);
	layered[2].InputSlotClass = D3D11_INPUT_PER_INSTANCE_DATA;
	assert(!Declaration::parse(layered, 3).buffer(1, 24).valid());

	D3D11_INPUT_ELEMENT_DESC color{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0};
	const auto auxiliary = Declaration::parse(&color, 1);
	const BufferToken color_token{1, {Role::Texcoord, 24, 0, uint32_t(color.Format)}, {{}, 7}};
	assert(auxiliary.buffer(1, 24) == color_token.layout && !auxiliary.buffer(1, 12).valid());
	assert(BufferToken::parse(color_token.text()) == color_token);

	constexpr Layout layout{16, 0, 4};
	constexpr Range all{0, 6, 0};
	auto resources = Resources::configure({.verify = true});
	auto analysis = resources->analysis();
	std::atomic_uint frame{};
	uint32_t serial = 0;
	const auto upload = [&](Bytes data) {
		const auto hash = ++serial;
		const auto version = Resources::capture(hash, data.data(), data.size(), frame);
		return View{version, hash, hash, uint32_t(data.size())};
	};
	const auto capture = [&](Bytes p, Bytes uv, Bytes blend) {
		++frame;
		return std::array<View, 4>{upload(p), upload(uv), upload(blend)};
	};
	const auto decode = [&](const auto &v) {
		return analysis->vertices(*resources, capture(bytes(v.positions), bytes(v.uv), bytes(v.weights)), layout);
	};
	LodInputs<4, 4> mesh;
	const auto original = decode(mesh);
	assert(original);
	const auto surface = original->surface(bytes(mesh.indices), 2, all);
	assert(surface);
	auto changed = mesh;
	for (auto &p : changed.positions)
		p[3] = 1;
	uint32_t wide[6];
	std::copy_n(mesh.indices, 6, wide);
	const auto updated = decode(changed);
	assert(updated && updated->streams() == original->streams());
	assert(updated->surface(bytes(wide), 4, all) == surface);
	const BufferLayout position{Role::Position, 16}, blend{Role::Blend, 32}, uv_layout{Role::Texcoord, 4, 0, 41};
	assert(fingerprint(position, bytes(changed.positions)).value().digest == original->streams().positions);
	assert(fingerprint(uv_layout, bytes(mesh.uv)).value().digest == original->streams().uv);
	assert(fingerprint({Role::Index, 2}, bytes(mesh.indices)) == fingerprint({Role::Index, 4}, bytes(wide)));
	assert(fingerprint({Role::Index, 4}, bytes(wide)).value().digest == surface->indices);
	assert(!fingerprint({Role::Index, 4}, bytes(wide).first(11)));
	const BufferToken token{0, position, *fingerprint(position, bytes(mesh.positions))};
	const auto encoded = token.text();
	assert(encoded.starts_with("bf1:position:0:16:0:0:4:") && BufferToken::parse(encoded) == token);
	assert(!BufferToken::parse(encoded + ":") && !BufferToken::parse(encoded.substr(1)));
	const auto hex = encoded.substr(encoded.size() - 64);
	assert(!BufferToken::parse("bf1:dx11:position:0:16:0:0:4:" + hex));
	assert(!BufferToken::parse("bf1:position:32:16:0:0:4:" + hex));
	assert(!BufferToken::parse("bf1:blend:2:16:0:0:4:" + hex));
	assert(!BufferToken::parse("bf1:texcoord:1:4:0:16:4:" + hex));
	assert(!fingerprint({Role::Texcoord, 4, 0, DXGI_FORMAT_R32G32_FLOAT}, bytes(mesh.uv)));
	assert(!BufferToken::parse("bf1:ib:ib:4:0:0:4294967296:" + hex));
	assert(!BufferToken::parse(encoded.substr(0, encoded.size() - 1) + "g"));
	const BufferToken ib_token{UINT32_MAX, {Role::Index, 4}, *fingerprint({Role::Index, 4}, bytes(wide))};
	assert(BufferToken::parse(ib_token.text()) == ib_token);
	BufferIndex index;
	std::atomic<uint64_t> vertex_link{}, index_link{}, conflict{};
	BufferReference vertex{1, 0, 123, Mesh::Backend::Dx11, position, *fingerprint(position, bytes(mesh.positions)), 4};
	BufferReference index_reference{1, 0, 456, Mesh::Backend::Dx11, {Role::Index, 2}, *fingerprint({Role::Index, 2}, bytes(mesh.indices)), UINT32_MAX};
	index.resolve(vertex, 1, vertex_link);
	index.add(vertex, 2);
	assert(vertex_link == (2ull << 32 | 123));
	index.add(index_reference, 3);
	index_reference.layout.stride = 4;
	index.resolve(index_reference, 4, index_link);
	assert(index_link == (4ull << 32 | 456));
	vertex.hash = 789;
	index.add(vertex, 5);
	index.resolve(vertex, 6, conflict);
	assert(!vertex_link && !conflict && index_link == (4ull << 32 | 456));
	index.invalidate(4);
	assert(index_link == (4ull << 32 | 456));
	index.invalidate(UINT32_MAX);
	assert(!index_link);
	std::swap(wide[1], wide[2]);
	assert(updated->surface(bytes(wide), 4, all).value().corners != surface->corners);
	std::swap(changed.positions[1], changed.positions[2]);
	wide[4] = 1;
	const auto reordered = decode(changed);
	const auto remapped = reordered.value().surface(bytes(wide), 4, all);
	assert(remapped && remapped->corners == surface->corners && remapped->indices != surface->indices);
	assert(original->surface(bytes(mesh.indices), 2, {0, 3, 0}).value().corners !=
		original->surface(bytes(mesh.indices), 2, {3, 3, 0}).value().corners);

	changed = mesh;
	std::swap(changed.weights[1][0], changed.weights[1][1]);
	std::swap(changed.weights[1][4], changed.weights[1][5]);
	const auto permuted = decode(changed);
	assert(permuted && permuted->streams().influences == original->streams().influences);
	assert(fingerprint(blend, bytes(changed.weights)).value().digest == original->streams().influences);
	assert(permuted->streams().blend != original->streams().blend);
	const uint32_t bone = 3;
	memcpy(&changed.weights[1][5], &bone, 4);
	const auto rival = decode(changed);
	assert(rival && rival->streams().influences != original->streams().influences);
	assert(fingerprint(blend, bytes(changed.weights)) != fingerprint(blend, bytes(mesh.weights)));
	assert(rival->surface(bytes(mesh.indices), 2, all).value().corners != surface->corners);
	changed = mesh;
	changed.positions[0][0] = -0.0f;
	const auto negative = decode(changed);
	changed.positions[0][0] = 0.0f;
	assert(negative.value().streams() == decode(changed).value().streams());
	changed = mesh;
	changed.uv[2] = 1;
	assert(decode(changed).value().surface(bytes(mesh.indices), 2, all).value().corners != surface->corners);
	changed.positions[0][0] = std::numeric_limits<float>::infinity();
	assert(!fingerprint(position, bytes(changed.positions)));
	assert(!decode(changed));
	changed = mesh;
	changed.weights[2][1] = std::numeric_limits<float>::quiet_NaN();
	assert(!decode(changed));
	changed = mesh;
	changed.weights[2][1] = .2421875f;
	const auto rounded = decode(changed);
	assert(rounded && rounded->streams().blend != original->streams().blend);
	changed.weights[2][1] = .23f;
	assert(!decode(changed));
	float boundary[8]{.64f, .20f, .10f, .05f};
	const auto limit = fingerprint(blend, bytes(boundary));
	std::rotate(boundary, boundary + 2, boundary + 4);
	assert(limit && fingerprint(blend, bytes(boundary)) == limit);
	float tied[8]{.75f, .25f, -0.0f, 0.0f};
	const auto signed_zero = fingerprint(blend, bytes(tied));
	std::swap(tied[2], tied[3]);
	assert(signed_zero && fingerprint(blend, bytes(tied)) == signed_zero);
	changed = mesh;
	const uint32_t out_of_palette = 4096;
	memcpy(&changed.weights[2][4], &out_of_palette, sizeof(out_of_palette));
	assert(!decode(changed));
	assert(!analysis->vertices(*resources, capture(bytes(mesh.positions), bytes(mesh.uv), bytes(mesh.weights)), {16, 5, 4}));
	assert(!analysis->vertices(*resources, capture(bytes(mesh.positions), bytes(mesh.uv).subspan(4), bytes(mesh.weights)), layout));
	assert(!original->surface(bytes(wide), 4, {UINT32_MAX, 3, 0}));
	assert(!original->surface(bytes(wide), 4, {0, 3, -1}));
	assert(!original->surface(bytes(wide), 4, {0, 6, 1}));
	assert(!original->surface(bytes(wide), 4, {0, 5, 0}));
	const uint32_t shifted[]{1, 2, 3, 1, 3, 4};
	assert(original->surface(bytes(shifted), 4, {0, 6, -1}).value().corners == surface->corners);
	puts("PASS mesh identity, influence order, UV, winding, range and signed base vertex");

	auto views = capture(bytes(mesh.positions), bytes(mesh.uv), bytes(mesh.weights));
	views[3] = upload(bytes(mesh.indices));
	const auto weight_data = resources->resolve(views[2]);
	const auto standalone = analysis->buffer(views[2], blend, weight_data, true);
	assert(standalone.features == fingerprint(blend, bytes(mesh.weights)));
	const auto combined = analysis->mesh(*resources, views, layout, 2, all);
	assert(combined && combined->streams == original->streams() && combined->surface == surface);
	const auto original_view = views[2];
	views[2].bytes -= 32;
	assert(!analysis->mesh(*resources, views, layout, 2, all));
	views[2] = original_view;
	assert(analysis->buffer(views[0], position, {}, false).features == fingerprint(position, bytes(mesh.positions)));
	assert(analysis->buffer(views[3], {Role::Index, 2}, {}, false).features == fingerprint({Role::Index, 2}, bytes(mesh.indices)));
	assert(!analysis->buffer(views[3], {Role::Index, 4}, {}, false).features);
	const auto half = analysis->mesh(*resources, views, layout, 2, {3, 3, 0});
	assert(half && half->surface == original->surface(bytes(mesh.indices), 2, {3, 3, 0}));
	assert(!analysis->mesh(*resources, views, layout, 2, {0, 6, -1})->surface);
	const auto reloaded = Resources::configure({.verify = true, .preferred = {views[1].bytes}});
	assert(reloaded->analysis()->mesh(*reloaded, views, layout, 2, all)->surface == surface);
	const auto other = analysis->mesh(*resources, views, {16, 4, 4}, 2, all);
	const BufferLayout shifted_position{Role::Position, 16, 4};
	assert(other && other->streams.positions == fingerprint(shifted_position, bytes(mesh.positions))->digest);
	for (size_t i = 0; i < 2048; ++i)
		upload(bytes(mesh.indices));
	assert(!resources->resolve(views[3]));
	const auto retained = analysis->mesh(*resources, views, layout, 2, all);
	assert(retained && retained->surface == surface);
	auto different = mesh;
	different.weights[0][0] = std::numeric_limits<float>::quiet_NaN();
	assert(!Resources::capture(original_view.data, different.weights, sizeof(different.weights), frame));
	assert(resources->resolve(original_view) == weight_data);
	assert(!resources->find<1>({{{original_view.data, original_view.bytes}}})[0]);
	Resources::configure({});
	resources = Resources::configure({.verify = true});
	analysis = resources->analysis();
	assert(!resources->resolve(original_view));
	views[2] = upload(bytes(different.weights));
	assert(!resources->resolve(views[2])->palette());
	puts("PASS shared stream and range interpretation, reload and conflicting uploads");

	LodObservation anchor{1, 2, {3, 0, 6, 1, 2, 4}};
	auto level = anchor;
	level.index = {5, 0, 3, 1, 2, 6};
	LodBatch recording;
	for (size_t i = 0; i < LodBatch::limit; ++i)
		recording.append({&anchor, 1});
	const LodObservation secondary[]{level, anchor};
	recording.append(secondary);
	assert(!recording.truncated && recording.entries.size() == 3);
	assert(recording.entries[0] == anchor && recording.entries[1] == level && recording.entries[2] == anchor);
	for (size_t i = 0; i < LodBatch::limit; ++i)
		recording.append(secondary);
	assert(recording.truncated);

	const auto saved_weights = upload(bytes(mesh.weights));
	const auto pinned = resources->resolve(saved_weights);
	assert(analysis->buffer(saved_weights, blend, pinned, true).features == standalone.features);
	using namespace std::chrono;
	for (uint32_t count : {1024u, 32768u, 131072u}) {
		std::vector<uint8_t> positions(count * 16), uv(count * 4), weights(count * 32);
		std::vector<uint32_t> indices(count * 3);
		for (size_t i = 0; i < count; ++i) {
			memcpy(positions.data() + 16 * i, mesh.positions[i % 4], 16);
			memcpy(weights.data() + 32 * i, mesh.weights[i % 4], 32);
		}
		for (size_t i = 0; i < indices.size(); ++i)
			indices[i] = uint32_t(i % count);
		const Bytes ib{reinterpret_cast<const uint8_t *>(indices.data()), indices.size() * 4};
		std::array<double, 11> vertices, ranges;
		size_t storage = 0;
		for (size_t i = 0; i < vertices.size(); ++i) {
			const auto inputs = capture(positions, uv, weights);
			const auto start = steady_clock::now();
			const auto v = analysis->vertices(*resources, inputs, layout);
			const auto middle = steady_clock::now();
			assert(v && v->surface(ib, 4, {0, count * 3, 0}));
			const auto end = steady_clock::now();
			vertices[i] = duration<double, std::micro>(middle - start).count();
			ranges[i] = duration<double, std::micro>(end - middle).count();
			storage = v->bytes();
		}
		std::sort(vertices.begin(), vertices.end());
		std::sort(ranges.begin(), ranges.end());
		printf("%u vertices, %zu indices: median decode %.1f us, range %.1f us, retained %zu bytes\n",
			count, indices.size(), vertices[5], ranges[5], storage);
	}

	assert(analysis->buffer(saved_weights, blend, {}, false).features == standalone.features);
	const std::array<View, 4> restored{upload(bytes(mesh.positions)), upload(bytes(mesh.uv)), saved_weights};
	const auto rebuilt = analysis->vertices(*resources, restored, layout);
	assert(rebuilt && rebuilt->streams() == original->streams());
}
