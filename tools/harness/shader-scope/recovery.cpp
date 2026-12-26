#include "DirectX11/ShaderRecovery.h"
#include <cassert>

using namespace ShaderRecovery;

int main()
{
	auto device = std::make_shared<Queue>();
	device->frame = UINT32_MAX;
	Ticket pso(device);
	for (auto delay : {1, 2, 4, 8, 16, 32, 60, 60}) {
		pso.fail(Failure::Transient);
		for (int frame = 0; frame < delay; ++frame) {
			generation++;
			explicit_reload++;
			assert(!pso.claim());
			device->frame++;
		}
		assert(pso.claim());
	}
	Ticket unknown(device);
	unknown.fail(Failure::Unknown);
	device->frame++;
	assert(unknown.claim());
	unknown.fail(Failure::Unknown);
	device->frame++;
	assert(!unknown.claim());
	explicit_reload++;
	assert(unknown.claim());

	std::vector<int> order;
	std::vector<std::unique_ptr<Ticket>> work;
	for (int i = 0; i < 64; ++i) {
		work.push_back(std::make_unique<Ticket>(device));
		work.back()->fail(Failure::Transient, [&, i] { order.push_back(i); });
	}
	for (int i = 0; i < 64; i += 3)
		work[i].reset();
	for (int i = 0; i < 64; ++i) {
		if (!work[i])
			continue;
		device->frame++;
		device->run();
		device->run();
		assert(order.back() == i);
	}
	assert(order.size() == 42 && !device->pending());

	Ticket inactive(device), active(device), compiler(device);
	inactive.fail(Failure::Transient);
	active.fail(Failure::Transient);
	compiler.fail(Failure::Transient, [&] { order.push_back(64); });
	device->frame++;
	assert(!active.claim());
	device->frame++;
	assert(active.claim());
	device->run();
	assert(order.back() == 62);
	device->frame++;
	device->run();
	assert(order.back() == 64);
	device->frame++;
	assert(inactive.claim());
	active.fail(Failure::DeviceLost);
	inactive.fail(Failure::Transient);
	device->frame += 60;
	assert(!inactive.claim());
}
