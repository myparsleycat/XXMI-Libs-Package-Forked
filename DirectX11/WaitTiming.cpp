#include "WaitTiming.h"

#include <atomic>
#include <intrin.h>
#include <d3d12.h>

#include "HookSupport.h"
#include "log.h"
#include "profiling.h"

using Profiling::Spike::Category;

namespace {

enum class Kind { NONE, FENCE, LATENCY, INSIDE, OUTSIDE };

// Games keep an event per fence, and a swap chain or two: these fill up only
// with handles made anew, and then the oldest are taken over
std::atomic<HANDLE> fence_events[64];
std::atomic<unsigned> fence_events_next;
std::atomic<HANDLE> latency_objects[8];
std::atomic<unsigned> latency_objects_next;

// Set while a timed wait runs, so that the waits it makes itself (the runtime
// inside SetEventOnCompletion, SRW locks of the spike log) are not timed again
thread_local bool in_wait;

HMODULE this_module, kernelbase, kernel32, ntdll;

template <size_t N>
void add_handle(std::atomic<HANDLE> (&handles)[N], std::atomic<unsigned> &next, HANDLE handle)
{
	for (auto &slot : handles) {
		if (slot.load(std::memory_order_relaxed) == handle)
			return;
	}
	for (auto &slot : handles) {
		HANDLE empty = NULL;
		if (slot.compare_exchange_strong(empty, handle))
			return;
	}
	handles[next.fetch_add(1) % N].store(handle);
}

template <size_t N>
bool has_handle(const std::atomic<HANDLE> (&handles)[N], HANDLE handle)
{
	for (const auto &slot : handles) {
		if (slot.load(std::memory_order_relaxed) == handle)
			return true;
	}
	return false;
}

Kind classify(const HANDLE *handles, DWORD count, DWORD ms)
{
	if (in_wait || !Profiling::Spike::threshold || !ms)
		return Kind::NONE;
	for (DWORD i = 0; i < count; i++) {
		if (has_handle(fence_events, handles[i]))
			return Kind::FENCE;
		if (has_handle(latency_objects, handles[i]))
			return Kind::LATENCY;
	}
	if (!Profiling::Spike::on_render_thread())
		return Kind::NONE;
	return Profiling::Spike::top_level_scopes ? Kind::INSIDE : Kind::OUTSIDE;
}

HMODULE module_of(void *address)
{
	HMODULE module = NULL;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)address, &module);
	return module;
}

bool system_module(HMODULE module)
{
	return module == kernelbase || module == kernel32 || module == ntdll;
}

// The module whose code called the wait function, past the wrappers of the
// system (WaitForSingleObject calling WaitForSingleObjectEx)
HMODULE caller_module(void *return_address)
{
	HMODULE module = module_of(return_address);
	if (!system_module(module))
		return module;

	void *frames[16];
	USHORT count = CaptureStackBackTrace(0, ARRAYSIZE(frames), frames, NULL);
	USHORT i = 0;
	while (i < count && frames[i] != return_address)
		i++;
	for (i++; i < count; i++) {
		module = module_of(frames[i]);
		if (!system_module(module))
			return module;
	}
	return NULL;
}

class TimedWait {
	Kind kind;
	void *return_address;
	LARGE_INTEGER start;
public:
	TimedWait(Kind kind, void *return_address) : kind(kind), return_address(return_address)
	{
		if (kind == Kind::NONE)
			return;
		in_wait = true;
		QueryPerformanceCounter(&start);
	}

	~TimedWait()
	{
		static const Category categories[] = {
			Profiling::Spike::NUM_CATEGORIES,
			Profiling::Spike::WAIT_D3D12_FENCE,
			Profiling::Spike::WAIT_FRAME_LATENCY,
			Profiling::Spike::WAIT_RENDER_INSIDE,
			Profiling::Spike::WAIT_RENDER_OUTSIDE,
		};
		LARGE_INTEGER end;

		if (kind == Kind::NONE)
			return;
		QueryPerformanceCounter(&end);
		Profiling::Spike::add(categories[(int)kind], start.QuadPart, NULL, 0);
		if (kind == Kind::OUTSIDE)
			Profiling::Spike::wait_caller(caller_module(return_address), end.QuadPart - start.QuadPart);
		in_wait = false;
	}
};

decltype(&WaitForSingleObject) orig_wait_for_single_object;
decltype(&WaitForSingleObjectEx) orig_wait_for_single_object_ex;
decltype(&WaitForMultipleObjects) orig_wait_for_multiple_objects;
decltype(&WaitForMultipleObjectsEx) orig_wait_for_multiple_objects_ex;
decltype(&SignalObjectAndWait) orig_signal_object_and_wait;
decltype(&Sleep) orig_sleep;
decltype(&SleepEx) orig_sleep_ex;
decltype(&SleepConditionVariableSRW) orig_sleep_condition_variable_srw;
decltype(&SleepConditionVariableCS) orig_sleep_condition_variable_cs;
decltype(&WaitOnAddress) orig_wait_on_address;

DWORD WINAPI hooked_wait_for_single_object(HANDLE handle, DWORD ms)
{
	TimedWait timed(classify(&handle, 1, ms), _ReturnAddress());
	return orig_wait_for_single_object(handle, ms);
}

DWORD WINAPI hooked_wait_for_single_object_ex(HANDLE handle, DWORD ms, BOOL alertable)
{
	TimedWait timed(classify(&handle, 1, ms), _ReturnAddress());
	return orig_wait_for_single_object_ex(handle, ms, alertable);
}

DWORD WINAPI hooked_wait_for_multiple_objects(DWORD count, const HANDLE *handles, BOOL all, DWORD ms)
{
	TimedWait timed(classify(handles, handles ? count : 0, ms), _ReturnAddress());
	return orig_wait_for_multiple_objects(count, handles, all, ms);
}

DWORD WINAPI hooked_wait_for_multiple_objects_ex(DWORD count, const HANDLE *handles, BOOL all, DWORD ms, BOOL alertable)
{
	TimedWait timed(classify(handles, handles ? count : 0, ms), _ReturnAddress());
	return orig_wait_for_multiple_objects_ex(count, handles, all, ms, alertable);
}

DWORD WINAPI hooked_signal_object_and_wait(HANDLE signal, HANDLE wait, DWORD ms, BOOL alertable)
{
	TimedWait timed(classify(&wait, 1, ms), _ReturnAddress());
	return orig_signal_object_and_wait(signal, wait, ms, alertable);
}

void WINAPI hooked_sleep(DWORD ms)
{
	TimedWait timed(classify(NULL, 0, ms), _ReturnAddress());
	orig_sleep(ms);
}

DWORD WINAPI hooked_sleep_ex(DWORD ms, BOOL alertable)
{
	TimedWait timed(classify(NULL, 0, ms), _ReturnAddress());
	return orig_sleep_ex(ms, alertable);
}

BOOL WINAPI hooked_sleep_condition_variable_srw(PCONDITION_VARIABLE variable, PSRWLOCK lock, DWORD ms, ULONG flags)
{
	TimedWait timed(classify(NULL, 0, ms), _ReturnAddress());
	return orig_sleep_condition_variable_srw(variable, lock, ms, flags);
}

BOOL WINAPI hooked_sleep_condition_variable_cs(PCONDITION_VARIABLE variable, PCRITICAL_SECTION section, DWORD ms)
{
	TimedWait timed(classify(NULL, 0, ms), _ReturnAddress());
	return orig_sleep_condition_variable_cs(variable, section, ms);
}

BOOL WINAPI hooked_wait_on_address(volatile VOID *address, PVOID compare, SIZE_T size, DWORD ms)
{
	TimedWait timed(classify(NULL, 0, ms), _ReturnAddress());
	return orig_wait_on_address(address, compare, size, ms);
}

FunctionHook wait_hooks[] = {
	{ "WaitForSingleObject", (void**)&orig_wait_for_single_object, (void*)hooked_wait_for_single_object },
	{ "WaitForSingleObjectEx", (void**)&orig_wait_for_single_object_ex, (void*)hooked_wait_for_single_object_ex },
	{ "WaitForMultipleObjects", (void**)&orig_wait_for_multiple_objects, (void*)hooked_wait_for_multiple_objects },
	{ "WaitForMultipleObjectsEx", (void**)&orig_wait_for_multiple_objects_ex, (void*)hooked_wait_for_multiple_objects_ex },
	{ "SignalObjectAndWait", (void**)&orig_signal_object_and_wait, (void*)hooked_signal_object_and_wait },
	{ "Sleep", (void**)&orig_sleep, (void*)hooked_sleep },
	{ "SleepEx", (void**)&orig_sleep_ex, (void*)hooked_sleep_ex },
	{ "SleepConditionVariableSRW", (void**)&orig_sleep_condition_variable_srw, (void*)hooked_sleep_condition_variable_srw },
	{ "SleepConditionVariableCS", (void**)&orig_sleep_condition_variable_cs, (void*)hooked_sleep_condition_variable_cs },
	{ "WaitOnAddress", (void**)&orig_wait_on_address, (void*)hooked_wait_on_address },
};
std::atomic<bool> waits_hooked;

typedef HRESULT (STDMETHODCALLTYPE *SetEventOnCompletionFn)(ID3D12Fence *fence, UINT64 value, HANDLE event);
SetEventOnCompletionFn orig_set_event_on_completion;

HRESULT STDMETHODCALLTYPE hooked_set_event_on_completion(ID3D12Fence *fence, UINT64 value, HANDLE event)
{
	// 3DMigoto's own waits for the GPU have a category of their own
	if (!Profiling::Spike::threshold || module_of(_ReturnAddress()) == this_module)
		return orig_set_event_on_completion(fence, value, event);
	if (event) {
		WaitTimingAddFenceEvent(event);
		return orig_set_event_on_completion(fence, value, event);
	}
	INT64 start = WaitTimingBeginFenceWait();
	HRESULT hr = orig_set_event_on_completion(fence, value, event);
	WaitTimingEndFenceWait(start);
	return hr;
}

FunctionHook set_event_on_completion_hook = {
	"ID3D12Fence::SetEventOnCompletion", (void**)&orig_set_event_on_completion, (void*)hooked_set_event_on_completion
};
std::atomic<bool> fences_hooked;

}

extern "C" LPVOID lpvtbl_SetEventOnCompletion(ID3D12Fence *fence);

void WaitTimingInstall()
{
	if (waits_hooked.exchange(true))
		return;

	this_module = module_of((void*)&WaitTimingInstall);
	kernel32 = GetModuleHandleW(L"kernel32.dll");
	ntdll = GetModuleHandleW(L"ntdll.dll");
	kernelbase = GetModuleHandleW(L"kernelbase.dll");
	if (!kernelbase || !PinModule(kernelbase)) {
		LogInfo("Spike log: kernelbase.dll not found, waits are not timed\n");
		return;
	}

	HookLockGuard lock;
	for (FunctionHook &hook : wait_hooks) {
		void *target = FindExport(kernelbase, hook.name);
		if (!target || !CreateFunctionHook(&hook, target))
			LogInfo("Spike log: could not hook %s, its waits are not timed\n", hook.name);
	}
	if (!ApplyFunctionHooks())
		LogInfo("Spike log: could not enable the hooks of the wait functions\n");
}

void WaitTimingHookFences(ID3D12Device *device)
{
	ID3D12Fence *fence = NULL;

	if (!Profiling::Spike::threshold || fences_hooked.load())
		return;
	if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
		return;
	void *target = lpvtbl_SetEventOnCompletion(fence);
	// The function stays in D3D12Core.dll, which the device keeps loaded
	HMODULE owner = module_of(target);
	fence->Release();
	if (!owner || !PinModule(owner) || fences_hooked.exchange(true))
		return;
	if (!InstallFunctionHook(&set_event_on_completion_hook, target)) {
		LogInfo("Spike log: could not hook ID3D12Fence::SetEventOnCompletion\n");
		fences_hooked = false;
	}
}

void WaitTimingAddFenceEvent(HANDLE event)
{
	if (event && Profiling::Spike::threshold)
		add_handle(fence_events, fence_events_next, event);
}

void WaitTimingAddFrameLatencyObject(HANDLE object)
{
	if (object && Profiling::Spike::threshold)
		add_handle(latency_objects, latency_objects_next, object);
}

INT64 WaitTimingBeginFenceWait()
{
	LARGE_INTEGER start;

	if (!Profiling::Spike::threshold || in_wait)
		return 0;
	in_wait = true;
	QueryPerformanceCounter(&start);
	return start.QuadPart;
}

void WaitTimingEndFenceWait(INT64 start)
{
	if (!start)
		return;
	Profiling::Spike::add(Profiling::Spike::WAIT_D3D12_FENCE, start, NULL, 0);
	in_wait = false;
}
