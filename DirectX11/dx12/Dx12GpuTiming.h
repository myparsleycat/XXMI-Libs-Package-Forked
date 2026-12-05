#pragma once

#include <memory>

#include "Dx12Common.h"

// For the spike log: how long each direct and compute queue of the game is
// busy on the GPU in a frame, and what it was idle for between submissions.
// Each submission gets a list of ours before its lists and one after them that
// write timestamps, and a signal of a fence of ours; the results are read
// without waiting a few frames later. Only while the spike log is on.

struct Dx12QueueTiming;

// Around one ExecuteCommandLists of the original queue: lists has room for a
// list before lists[0] and one after lists[count - 1]. Execute lists, count
// in place of what was given. Submissions to one queue are timed one at a
// time, so the object has to go before the next on the same thread.
class Dx12TimedExecution {
	ID3D12CommandQueue *original;
	std::shared_ptr<Dx12QueueTiming> queue;
	UINT64 fence_value = 0;
public:
	ID3D12CommandList **lists;
	UINT count;

	Dx12TimedExecution(ID3D12CommandQueue *queue, bool ours, ID3D12CommandList **lists, UINT count);
	~Dx12TimedExecution();
	Dx12TimedExecution(const Dx12TimedExecution&) = delete;
	Dx12TimedExecution& operator=(const Dx12TimedExecution&) = delete;
};

// What a queue was handed besides lists, which the GPU may sit idle behind
enum Dx12QueueEvent : unsigned {
	DX12_QUEUE_MOD_WAIT = 1,
	DX12_QUEUE_GAME_WAIT = 2,
	DX12_QUEUE_PRESENT = 4,
};
// After the queue accepted it. A wait counts only if its fence has not got
// to the value by then.
void Dx12GpuTimingEvent(ID3D12CommandQueue *queue, Dx12QueueEvent event);
void Dx12GpuTimingWaited(ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value, bool mods);

// With spike_log_command_detail, the mods' own list gets a timestamp whenever
// the ini line it is recorded for changes: the GPU time from one to the next is
// that of the line of the first. The timestamps slow the GPU down themselves.
// With the shim's lock held, after the list was opened.
void Dx12GpuTimingShimLine(ID3D12GraphicsCommandList *list);
// Before the list is closed. Its results are there once the shim's fence
// reached value.
void Dx12GpuTimingShimClose(ID3D12GraphicsCommandList *list, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value);
// With the shim's lock held: the list closed for value is not executed
void Dx12GpuTimingShimDiscarded(UINT64 value);

// The submissions since the previous Present make up the frame the spike log
// knows by G->frame_no. Call after Profiling::Spike::frame.
void Dx12GpuTimingPresent();
