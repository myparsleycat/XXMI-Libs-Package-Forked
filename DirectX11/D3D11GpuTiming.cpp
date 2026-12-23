#include "D3D11GpuTiming.h"

#include <initializer_list>

#include "profiling.h"
#include "globals.h"

namespace {

struct Frame {
	ID3D11Query *disjoint, *begin, *end;
	bool pending;
	unsigned number;
};

// More than the frames a driver queues ahead. Plain pointers, left alone at
// process exit: released only when the game moves to another device.
Frame frames[8];
unsigned next_frame;
ID3D11Device *frames_device;

void release_queries()
{
	for (Frame &frame : frames) {
		for (ID3D11Query **query : { &frame.disjoint, &frame.begin, &frame.end }) {
			if (*query)
				(*query)->Release();
			*query = NULL;
		}
		frame.pending = false;
	}
	if (frames_device)
		frames_device->Release();
	frames_device = NULL;
}

bool make_queries(ID3D11Device *device)
{
	D3D11_QUERY_DESC disjoint = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
	D3D11_QUERY_DESC timestamp = { D3D11_QUERY_TIMESTAMP, 0 };

	release_queries();
	for (Frame &frame : frames) {
		if (FAILED(device->CreateQuery(&disjoint, &frame.disjoint))
		    || FAILED(device->CreateQuery(&timestamp, &frame.begin))
		    || FAILED(device->CreateQuery(&timestamp, &frame.end))) {
			release_queries();
			return false;
		}
	}
	device->AddRef();
	frames_device = device;
	next_frame = 0;
	return true;
}

void collect(ID3D11DeviceContext *context)
{
	for (unsigned i = 0; i < ARRAYSIZE(frames); i++) {
		Frame &frame = frames[(next_frame + i) % ARRAYSIZE(frames)];
		D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint;
		UINT64 begin, end;

		if (!frame.pending)
			continue;
		if (context->GetData(frame.disjoint, &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
		    || context->GetData(frame.begin, &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
		    || context->GetData(frame.end, &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
			return;
		frame.pending = false;
		if (!disjoint.Disjoint && disjoint.Frequency && end >= begin)
			Profiling::Spike::d3d11_frame_actions_gpu((end - begin) * 1000.0 / disjoint.Frequency, frame.number);
	}
}

}

D3D11FrameActionsGpuTiming::D3D11FrameActionsGpuTiming(ID3D11Device *device, ID3D11DeviceContext *context) :
	context(context), timed(false)
{
	if (!Profiling::Spike::threshold || !device || !context)
		return;
	if (frames_device != device && !make_queries(device))
		return;
	collect(context);
	Frame &frame = frames[next_frame];
	// Results this late are dropped rather than waited for
	if (frame.pending)
		return;
	context->Begin(frame.disjoint);
	frame.number = G->frame_no;
	context->End(frame.begin);
	timed = true;
}

D3D11FrameActionsGpuTiming::~D3D11FrameActionsGpuTiming()
{
	if (!timed)
		return;
	Frame &frame = frames[next_frame];
	context->End(frame.end);
	context->End(frame.disjoint);
	frame.pending = true;
	next_frame = (next_frame + 1) % ARRAYSIZE(frames);
}
