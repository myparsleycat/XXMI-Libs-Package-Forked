#include "../../../DirectX11/LodDiscovery.h"
#include <array>
#include <cassert>

using namespace LodMapping;

int main()
{
	const Part body{1, 2, 12}, coat{1, 2, 6, 12}, merged{2, 2, 9}, trim{2, 2, 3, 9};
	const Sources sources{{body, {1}}, {coat, {2}}};
	Track track;
	Observation near_group{nullptr, sources}, far_group{nullptr, {}, {merged}};
	auto again = near_group;
	assert(!track.observe(1, near_group, false));
	assert(!track.observe(2, far_group, false));
	assert(track.observe(3, again, false));
	assert(partition(track.source, track.path.front(), {})->at(merged) == Rules({1, 2}));
	Observation delayed{nullptr, sources};
	delayed.ranges[body] = {1, 0, 3};
	assert(track.observe(4, delayed, false));
	Observation distant{nullptr, {}, {merged}};
	distant.ranges[merged] = {2, 4, 7};
	assert(track.observe(5, distant, false) && !track.intersects(body, merged));
	assert(!track.observe(6, distant, false));
	Observation overlap{nullptr, sources, {merged}};
	assert(!track.observe(7, overlap, false));
	assert(track.phase == Track::Phase::Conflict);
	Track levels;
	Observation a{nullptr, sources}, b{nullptr, {}, {merged}}, c{nullptr, {}, {trim}};
	auto returning = b, close = a;
	assert(!levels.observe(1, a, false));
	assert(!levels.observe(2, b, false));
	assert(!levels.observe(3, c, false));
	assert(!levels.observe(4, returning, false));
	assert(levels.observe(5, close, false));
	assert(levels.path == std::vector<Parts>({{merged}, {trim}}));
	const Part distant_part{3, 2, 3};
	unsigned frame = 5;
	for (auto part : {merged, trim, distant_part, trim, merged}) {
		Observation sample{nullptr, {}, {part}};
		assert(!levels.observe(++frame, sample, false));
	}
	Observation returned{nullptr, sources};
	assert(levels.observe(++frame, returned, false));
	assert(levels.path == std::vector<Parts>({{merged}, {trim}, {distant_part}}));

	Parts split{merged, trim};
	assert(!partition(sources, split, {{1, merged}}));
	assert(!partition({{body, {1}}, {coat, {1}}}, {merged}, {}));
	assert(!partition({{body, {1}}}, split, {{1, merged}}));
	const std::map<unsigned, Part> separate{{1, trim}, {2, merged}};
	auto one_to_many = partition({{body, {1, 2}}}, split, separate);
	assert(one_to_many && one_to_many->at(trim) == Rules{1} && one_to_many->at(merged) == Rules{2});
	assert(partition(sources, split, separate) == one_to_many);

	struct Blend { uint8_t groups[4], weights[4]; };
	Blend vertices[] = {{{0, 1, 2, 250}, {120, 100, 35, 0}}, {{3}, {255}}};
	auto data = std::span(reinterpret_cast<uint8_t *>(vertices), sizeof(vertices));
	Palette source{{12, 11, 12, 13}}, target{{11, 12}};
	assert(!remap_blend<Blend>(data, std::array{0u, 1u}, source, target));
	assert(vertices[0].groups[0] == 0);
	assert(!remap_blend<Blend>(data, std::array{2u}, source, target));
	assert(remap_blend<Blend>(data, std::array{0u}, source, target));
	const auto &v = vertices[0];
	assert(v.groups[0] == 1 && v.groups[1] == 0 && v.groups[2] == 1);
	const float positions[] = {-2, 3};
	assert(v.weights[0] * positions[v.groups[0]] + v.weights[1] * positions[v.groups[1]] +
		v.weights[2] * positions[v.groups[2]] == 265);
	assert(!reconstruct({{12}, {{1}, {2}}}, {{12, 12}, {{1, 1}, {2, 2}}}, {0}));
	assert(!reconstruct({{12}, {{1}}}, {{13}, {{1}}}, {0}));
	assert(reconstruct({{12}, {{1}, {2}}}, {{12, 12}, {{1, 1}, {3, 2}}}, {0})->front() == 1);
	LodCapture::BlendSample from{3, {{0, {0, 1}, {30000, 35535}}, {1, {0, 1}, {12000, 53535}}}};
	LodCapture::BlendSample to{3, {{0, {1, 0}, {35535, 30000}}, {1, {0, 1}, {12000, 53535}}}};
	auto inferred = infer_rows(from, to);
	MixedBlend mixed{{0, 1}, {53000, 12535}};
	auto packed = std::span(reinterpret_cast<uint8_t *>(&mixed), sizeof(mixed));
	assert(inferred && remap_blend<MixedBlend>(packed, std::array{0u}, *inferred, {{1, 0}}));
	assert(mixed.groups[0] == 1 && mixed.groups[1] == 0);
	from.vertices.push_back({2, {0, 1, 2}, {20000, 20000, 25535}});
	to.vertices.push_back({2, {1, 0, 2}, {20000, 20000, 25535}});
	assert(infer_rows(from, to));
	to.vertices.back().bones = {1, 3, 2};
	assert(!infer_rows(from, to));
	to.vertices.back().bones = {1, 0, 2};
	to.vertices[1].bones = {1, 0};
	assert(!infer_rows(from, to));
}
