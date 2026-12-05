#pragma once

#include <Windows.h>

// Spike log: times the blocking waits of the process by what they wait for.
// Waits on an event the game gave a D3D12 fence, or on a swap chain's frame
// latency object, are timed on every thread; any other wait only on the render
// thread, split into waits within 3DMigoto's own times and the rest, which is
// listed by the module that called the wait.

// Hooks the wait functions of kernelbase.dll. Does nothing after the first call.
void WaitTimingInstall();
// D3D12: hooks ID3D12Fence::SetEventOnCompletion, through a fence of the device
void WaitTimingHookFences(struct ID3D12Device *device);
void WaitTimingAddFenceEvent(HANDLE event);
void WaitTimingAddFrameLatencyObject(HANDLE object);

// For a blocking wait the hooks above cannot see, such as a
// SetEventOnCompletion without an event. 0 while the spike log is off.
INT64 WaitTimingBeginFenceWait();
void WaitTimingEndFenceWait(INT64 start);
