// nvapi64.dll for harness.exe markers=1: nvapi_QueryInterface hands out only
// NvAPI_D3D_SetLatencyMarker, which checks its arguments and counts the calls
// that reach it, so that a DLL hooking it is seen to pass them on.

#include <windows.h>
#include <unknwn.h>

static const unsigned SET_LATENCY_MARKER_ID = 0xD9984C05;
static const unsigned MARKER_PARAMS_VER1 = 88 | (1 << 16);
static const int NVAPI_OK = 0;
static const int NVAPI_INVALID_ARGUMENT = -5;
static const int NVAPI_INCOMPATIBLE_STRUCT_VERSION = -9;

static volatile LONG marker_calls;
static volatile LONG64 last_frame_id = -1;

static int __cdecl set_latency_marker(IUnknown *device, void *params)
{
	if (!device || !params)
		return NVAPI_INVALID_ARGUMENT;
	if (*(const unsigned *)params != MARKER_PARAMS_VER1)
		return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
	InterlockedExchange64(&last_frame_id, *(const LONG64 *)((const char *)params + 8));
	InterlockedIncrement(&marker_calls);
	return NVAPI_OK;
}

extern "C" __declspec(dllexport) void *__cdecl nvapi_QueryInterface(unsigned id)
{
	return id == SET_LATENCY_MARKER_ID ? (void *)set_latency_marker : NULL;
}

extern "C" __declspec(dllexport) LONG __cdecl fake_nvapi_marker_calls(LONG64 *last_frame)
{
	if (last_frame)
		*last_frame = last_frame_id;
	return marker_calls;
}
