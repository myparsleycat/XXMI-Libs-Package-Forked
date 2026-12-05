#include "Dx12GpuTiming.h"

#include <atomic>
#include <deque>
#include <unordered_map>
#include <vector>

#include "ResourceTracker.h"
#include "../globals.h"
#include "../profiling.h"

// Per queue. Pair p writes queries 2p before the lists and 2p + 1 after them.
const UINT PAIRS = 512;
const size_t MAX_PENDING_FRAMES = 64;
const INT64 CALIBRATION_SECONDS = 1;
const UINT LINE_QUERIES = 8192;

struct Dx12QueueTiming {
	D3D12_COMMAND_LIST_TYPE type;
	ID3D12QueryHeap *heap = NULL;
	ID3D12Resource *readback = NULL;
	const UINT64 *results = NULL;
	ID3D12Fence *fence = NULL;
	ID3D12CommandAllocator *allocator = NULL;
	// Recorded when first used. A pair is handed out again once the fence
	// passed the value of its last submission and its results were taken.
	ID3D12GraphicsCommandList *before[PAIRS] = {};
	ID3D12GraphicsCommandList *after[PAIRS] = {};
	UINT64 pair_fence[PAIRS] = {};
	std::atomic<bool> pair_pending[PAIRS] = {};
	UINT64 frequency = 0;

	// Timed submissions to the queue go one at a time, which keeps the
	// fence values in the order the queue has them
	SRWLOCK lock = SRWLOCK_INIT;
	UINT64 signalled = 0;
	UINT next_pair = 0;
	UINT64 calibration_gpu = 0;
	INT64 calibration_cpu = 0;
	std::atomic<unsigned> events{0};

	// With frames_lock held, while results are taken: where the last
	// submission ended, in timestamp ticks
	UINT64 last_end = 0;

	~Dx12QueueTiming()
	{
		for (UINT i = 0; i < PAIRS; i++) {
			if (before[i])
				before[i]->Release();
			if (after[i])
				after[i]->Release();
		}
		if (allocator)
			allocator->Release();
		if (fence)
			fence->Release();
		if (readback)
			readback->Release();
		if (heap)
			heap->Release();
	}
};

namespace {

struct Submission {
	std::shared_ptr<Dx12QueueTiming> queue;
	// The queue's address, for telling queues apart in the log
	UINT64 id;
	UINT pair;
	UINT64 fence_value;
	INT64 submitted;
	UINT64 calibration_gpu;
	INT64 calibration_cpu;
	unsigned events;
	bool ours;
};

struct Frame {
	std::vector<Submission> submissions;
	bool complete = true;
	unsigned frame_no = 0;
};

// These are never destroyed, so that no D3D12 object is released while the
// process exits

SRWLOCK queues_lock = SRWLOCK_INIT;
// A null entry for a queue that cannot be timed
auto &queues = *new std::unordered_map<ID3D12CommandQueue*, std::shared_ptr<Dx12QueueTiming>>();

SRWLOCK frames_lock = SRWLOCK_INIT;
Frame &current = *new Frame();
auto &pending = *new std::deque<Frame>();

// The timestamps of the mods' own list, see Dx12GpuTimingShimLine. Queries are
// counted on from the start; query n is n % LINE_QUERIES of the heap.
struct ShimStamps {
	ID3D12QueryHeap *heap = NULL;
	ID3D12Resource *readback = NULL;
	const UINT64 *results = NULL;
	UINT64 frequency = 0;
	bool failed = false;
	// Under the shim's lock
	UINT64 written = 0;
	UINT64 first = 0;
	const wchar_t *last_line = NULL;
	bool out_of_queries = false;
	std::vector<std::wstring> lines;
	// Under frames_lock: the queries before this one were read
	std::atomic<UINT64> taken{0};
};

struct ShimSubmission {
	std::vector<std::wstring> lines;
	UINT64 first;
	ID3D12Fence *fence;
	UINT64 value;
	// False for a list that failed to close: its timestamps were not written
	bool executed = true;
};

ShimStamps &shim_stamps = *new ShimStamps();
auto &shim_submissions = *new std::deque<ShimSubmission>();

const wchar_t *const OUTSIDE_LINES = L"(outside command lists)";
const wchar_t *const MORE_LINES = L"(lines past the timestamps there are room for)";

// {5C2E8A31-7D4B-4F06-9B1A-3E6F0C8D2B47}
const GUID queue_destroyed_guid = { 0x5c2e8a31, 0x7d4b, 0x4f06, { 0x9b, 0x1a, 0x3e, 0x6f, 0x0c, 0x8d, 0x2b, 0x47 } };

INT64 qpc_frequency()
{
	static const INT64 frequency = [] {
		LARGE_INTEGER value;
		QueryPerformanceFrequency(&value);
		return value.QuadPart;
	}();
	return frequency;
}

// A queue at the same address later may be of another type, which the lists
// of the old one cannot be executed on
void queue_destroyed(void *queue)
{
	std::shared_ptr<Dx12QueueTiming> timing;

	AcquireSRWLockExclusive(&queues_lock);
	auto found = queues.find((ID3D12CommandQueue*)queue);
	if (found != queues.end()) {
		timing = std::move(found->second);
		queues.erase(found);
	}
	ReleaseSRWLockExclusive(&queues_lock);
}

std::shared_ptr<Dx12QueueTiming> create_timing(ID3D12CommandQueue *queue)
{
	D3D12_COMMAND_QUEUE_DESC desc = queue->GetDesc();
	ID3D12Device *device;
	void *mapped;

	if (desc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT && desc.Type != D3D12_COMMAND_LIST_TYPE_COMPUTE)
		return NULL;
	if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))))
		return NULL;

	auto timing = std::make_shared<Dx12QueueTiming>();
	timing->type = desc.Type;
	D3D12_QUERY_HEAP_DESC heap_desc = { D3D12_QUERY_HEAP_TYPE_TIMESTAMP, PAIRS * 2, 0 };
	D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_READBACK };
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = PAIRS * 2 * sizeof(UINT64);
	buffer.Height = 1;
	buffer.DepthOrArraySize = 1;
	buffer.MipLevels = 1;
	buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

	bool created = SUCCEEDED(queue->GetTimestampFrequency(&timing->frequency)) && timing->frequency
		&& SUCCEEDED(device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&timing->heap)))
		&& SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
				D3D12_RESOURCE_STATE_COPY_DEST, NULL, IID_PPV_ARGS(&timing->readback)))
		&& SUCCEEDED(timing->readback->Map(0, NULL, &mapped))
		&& SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&timing->fence)))
		&& SUCCEEDED(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&timing->allocator)));
	device->Release();
	if (!created) {
		Dx12LogInfo("GPU timing for the spike log is not available on ID3D12CommandQueue %p\n", queue);
		return NULL;
	}
	timing->results = (const UINT64*)mapped;
	timing->readback->SetName(L"3DMigoto spike log timestamps");
	return timing;
}

std::shared_ptr<Dx12QueueTiming> queue_timing(ID3D12CommandQueue *queue)
{
	AcquireSRWLockShared(&queues_lock);
	auto found = queues.find(queue);
	bool known = found != queues.end();
	std::shared_ptr<Dx12QueueTiming> timing = known ? found->second : NULL;
	ReleaseSRWLockShared(&queues_lock);
	if (known)
		return timing;

	timing = create_timing(queue);
	AcquireSRWLockExclusive(&queues_lock);
	auto inserted = queues.emplace(queue, timing);
	timing = inserted.first->second;
	// Under the lock, so that the entry cannot be gone before it is armed
	if (inserted.second && !Dx12NotifyDestruction(queue, queue_destroyed_guid, queue_destroyed, queue)) {
		queues.erase(inserted.first);
		timing = NULL;
	}
	ReleaseSRWLockExclusive(&queues_lock);
	return timing;
}

// With the queue's lock held: the lists of a pair the GPU is done with, or
// false if it is that far behind
bool take_pair(Dx12QueueTiming *timing, UINT *pair)
{
	UINT p = timing->next_pair;
	ID3D12Device *device;
	UINT64 completed = timing->fence->GetCompletedValue();

	if (completed == UINT64_MAX || timing->pair_fence[p] > completed || timing->pair_pending[p].load())
		return false;
	if (!timing->before[p]) {
		ID3D12GraphicsCommandList *before = NULL, *after = NULL;

		if (FAILED(timing->fence->GetDevice(IID_PPV_ARGS(&device))))
			return false;
		bool recorded = SUCCEEDED(device->CreateCommandList(0, timing->type, timing->allocator, NULL, IID_PPV_ARGS(&before)))
			&& (before->EndQuery(timing->heap, D3D12_QUERY_TYPE_TIMESTAMP, p * 2), SUCCEEDED(before->Close()))
			&& SUCCEEDED(device->CreateCommandList(0, timing->type, timing->allocator, NULL, IID_PPV_ARGS(&after)))
			&& (after->EndQuery(timing->heap, D3D12_QUERY_TYPE_TIMESTAMP, p * 2 + 1),
			    after->ResolveQueryData(timing->heap, D3D12_QUERY_TYPE_TIMESTAMP, p * 2, 2, timing->readback,
					p * 2 * sizeof(UINT64)),
			    SUCCEEDED(after->Close()));
		device->Release();
		if (!recorded) {
			if (before)
				before->Release();
			if (after)
				after->Release();
			return false;
		}
		before->SetName(L"3DMigoto spike log timestamp");
		after->SetName(L"3DMigoto spike log timestamp");
		timing->before[p] = before;
		timing->after[p] = after;
	}
	timing->next_pair = (p + 1) % PAIRS;
	*pair = p;
	return true;
}

struct QueueTotals {
	Profiling::Spike::GpuQueueFrame times;
	Dx12QueueTiming *timing;
};

double ms(const Dx12QueueTiming &timing, UINT64 ticks)
{
	return ticks * 1000.0 / timing.frequency;
}

// With frames_lock held
void drop_front()
{
	for (const Submission &submission : pending.front().submissions)
		submission.queue->pair_pending[submission.pair].store(false);
	pending.pop_front();
}

bool create_shim_stamps(ID3D12GraphicsCommandList *list)
{
	ID3D12Device *device;
	void *mapped;

	if (shim_stamps.heap)
		return true;
	if (shim_stamps.failed || FAILED(list->GetDevice(IID_PPV_ARGS(&device))))
		return false;

	D3D12_QUERY_HEAP_DESC heap_desc = { D3D12_QUERY_HEAP_TYPE_TIMESTAMP, LINE_QUERIES, 0 };
	D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_READBACK };
	D3D12_RESOURCE_DESC buffer = {};
	buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	buffer.Width = LINE_QUERIES * sizeof(UINT64);
	buffer.Height = 1;
	buffer.DepthOrArraySize = 1;
	buffer.MipLevels = 1;
	buffer.SampleDesc.Count = 1;
	buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	bool created = SUCCEEDED(device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&shim_stamps.heap)))
		&& SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
				D3D12_RESOURCE_STATE_COPY_DEST, NULL, IID_PPV_ARGS(&shim_stamps.readback)))
		&& SUCCEEDED(shim_stamps.readback->Map(0, NULL, &mapped));
	device->Release();
	if (!created) {
		Dx12LogInfo("GPU timing of the mods' own command list for the spike log is not available\n");
		shim_stamps.failed = true;
		return false;
	}
	shim_stamps.results = (const UINT64*)mapped;
	shim_stamps.readback->SetName(L"3DMigoto spike log timestamps of mod lines");
	return true;
}

void stamp(ID3D12GraphicsCommandList *list, const wchar_t *line)
{
	if (shim_stamps.lines.empty())
		shim_stamps.first = shim_stamps.written;
	list->EndQuery(shim_stamps.heap, D3D12_QUERY_TYPE_TIMESTAMP, (UINT)(shim_stamps.written % LINE_QUERIES));
	shim_stamps.written++;
	shim_stamps.lines.push_back(line);
}

// With frames_lock held: the GPU time of each ini line in the submissions of
// the mods' own list that are done
void take_shim_results()
{
	std::unordered_map<std::wstring, Profiling::Spike::GpuLine> lines;

	while (!shim_submissions.empty()) {
		ShimSubmission &submission = shim_submissions.front();
		UINT64 completed = submission.fence->GetCompletedValue();

		if (completed == UINT64_MAX) {
			shim_submissions.clear();
			break;
		}
		if (completed < submission.value)
			break;
		if (submission.executed) {
			// The last line is the stamp of the list's end
			for (size_t i = 0; i + 1 < submission.lines.size(); i++) {
				UINT64 start = shim_stamps.results[(submission.first + i) % LINE_QUERIES];
				UINT64 end = shim_stamps.results[(submission.first + i + 1) % LINE_QUERIES];
				if (end < start)
					continue;
				Profiling::Spike::GpuLine &line = lines[submission.lines[i]];
				line.ms += (end - start) * 1000.0 / shim_stamps.frequency;
				line.count++;
			}
		}
		shim_stamps.taken.store(submission.first + submission.lines.size());
		shim_submissions.pop_front();
	}

	if (lines.empty())
		return;
	std::vector<Profiling::Spike::GpuLine> taken;
	for (auto &entry : lines) {
		entry.second.line = entry.first;
		taken.push_back(std::move(entry.second));
	}
	Profiling::Spike::gpu_lines(taken.data(), taken.size());
}

// With frames_lock held: frames whose results are all there, in order
void take_results()
{
	std::vector<QueueTotals> totals;

	while (!pending.empty()) {
		Frame &frame = pending.front();

		for (const Submission &submission : frame.submissions) {
			UINT64 completed = submission.queue->fence->GetCompletedValue();
			// A removed device never gets there
			if (completed == UINT64_MAX) {
				while (!pending.empty())
					drop_front();
				return;
			}
			if (completed < submission.fence_value)
				return;
		}

		totals.clear();
		for (const Submission &submission : frame.submissions) {
			Dx12QueueTiming &timing = *submission.queue;
			UINT64 start = timing.results[submission.pair * 2];
			UINT64 end = timing.results[submission.pair * 2 + 1];
			QueueTotals *queue = NULL;

			for (QueueTotals &entry : totals) {
				if (entry.timing == &timing)
					queue = &entry;
			}
			if (!queue) {
				totals.push_back({});
				queue = &totals.back();
				queue->timing = &timing;
				queue->times.queue = submission.id;
				queue->times.kind = timing.type == D3D12_COMMAND_LIST_TYPE_DIRECT ? L"direct" : L"compute";
			}
			Profiling::Spike::GpuQueueFrame &times = queue->times;
			times.submissions++;
			if (end < start)
				continue;

			if (timing.last_end && start > timing.last_end) {
				UINT64 idle = start - timing.last_end;
				// Since the end of the last until the CPU handed the
				// submission over, in timestamp ticks; none known
				// without a calibration
				double waiting_for_cpu = !submission.calibration_cpu ? 0
					: (double)submission.calibration_gpu - (double)timing.last_end
					+ (double)(submission.submitted - submission.calibration_cpu) * timing.frequency / qpc_frequency();
				UINT64 cpu = waiting_for_cpu <= 0 ? 0 : waiting_for_cpu >= idle ? idle : (UINT64)waiting_for_cpu;
				double rest = ms(timing, idle - cpu);

				times.cpu_ms += ms(timing, cpu);
				if (submission.events & DX12_QUEUE_MOD_WAIT)
					times.mod_wait_ms += rest;
				else if (submission.events & DX12_QUEUE_GAME_WAIT)
					times.game_wait_ms += rest;
				else if (submission.events & DX12_QUEUE_PRESENT)
					times.present_ms += rest;
				else
					times.other_ms += rest;
			}
			// Submissions to a queue may overlap on the GPU: it was
			// busy for their union
			UINT64 from = start > timing.last_end ? start : timing.last_end;
			if (end > from) {
				times.busy_ms += ms(timing, end - from);
				if (submission.ours)
					times.ours_ms += ms(timing, end - from);
				timing.last_end = end;
			}
		}

		std::vector<Profiling::Spike::GpuQueueFrame> frame_times;
		for (const QueueTotals &queue : totals)
			frame_times.push_back(queue.times);
		Profiling::Spike::gpu_queues(Profiling::Spike::GPU_D3D12, frame.frame_no, frame_times.data(), frame_times.size(), frame.complete);
		drop_front();
	}
}

}

Dx12TimedExecution::Dx12TimedExecution(ID3D12CommandQueue *original, bool ours, ID3D12CommandList **lists, UINT count) :
	original(original),
	lists(lists),
	count(count)
{
	Submission submission;

	if (!Profiling::Spike::threshold || !count || !(queue = queue_timing(original)))
		return;

	AcquireSRWLockExclusive(&queue->lock);
	if (!take_pair(queue.get(), &submission.pair)) {
		ReleaseSRWLockExclusive(&queue->lock);
		queue = NULL;
		AcquireSRWLockExclusive(&frames_lock);
		current.complete = false;
		ReleaseSRWLockExclusive(&frames_lock);
		return;
	}

	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	submission.submitted = now.QuadPart;
	if (!queue->calibration_cpu || submission.submitted - queue->calibration_cpu >= CALIBRATION_SECONDS * qpc_frequency()) {
		static std::atomic<bool> failure_logged;
		UINT64 gpu, cpu;
		HRESULT hr = original->GetClockCalibration(&gpu, &cpu);
		if (SUCCEEDED(hr)) {
			queue->calibration_gpu = gpu;
			queue->calibration_cpu = (INT64)cpu;
		} else if (!failure_logged.exchange(true)) {
			Dx12LogInfo("GetClockCalibration failed (0x%x) on ID3D12CommandQueue %p: the spike log has no time "
				"a D3D12 queue waited for the CPU\n", hr, original);
		}
	}
	fence_value = ++queue->signalled;
	queue->pair_fence[submission.pair] = fence_value;
	queue->pair_pending[submission.pair].store(true);
	submission.queue = queue;
	submission.id = (UINT64)(uintptr_t)original;
	submission.fence_value = fence_value;
	submission.calibration_gpu = queue->calibration_gpu;
	submission.calibration_cpu = queue->calibration_cpu;
	submission.events = queue->events.exchange(0);
	submission.ours = ours;

	lists[-1] = queue->before[submission.pair];
	lists[count] = queue->after[submission.pair];
	this->lists = lists - 1;
	this->count = count + 2;

	AcquireSRWLockExclusive(&frames_lock);
	current.submissions.push_back(std::move(submission));
	ReleaseSRWLockExclusive(&frames_lock);
}

Dx12TimedExecution::~Dx12TimedExecution()
{
	if (!queue)
		return;
	// A frame whose signal failed is never complete, and is dropped once
	// it is MAX_PENDING_FRAMES old
	original->Signal(queue->fence, fence_value);
	ReleaseSRWLockExclusive(&queue->lock);
}

void Dx12GpuTimingEvent(ID3D12CommandQueue *queue, Dx12QueueEvent event)
{
	if (!Profiling::Spike::threshold)
		return;
	AcquireSRWLockShared(&queues_lock);
	auto found = queues.find(queue);
	if (found != queues.end() && found->second)
		found->second->events.fetch_or(event);
	ReleaseSRWLockShared(&queues_lock);
}

void Dx12GpuTimingWaited(ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value, bool mods)
{
	if (!Profiling::Spike::threshold || !fence || fence->GetCompletedValue() >= value)
		return;
	Dx12GpuTimingEvent(queue, mods ? DX12_QUEUE_MOD_WAIT : DX12_QUEUE_GAME_WAIT);
}

void Dx12GpuTimingPresent()
{
	if (!Profiling::Spike::threshold)
		return;

	AcquireSRWLockExclusive(&frames_lock);
	if (!current.submissions.empty()) {
		current.frame_no = G->frame_no.load(std::memory_order_relaxed);
		pending.push_back(std::move(current));
	}
	current = Frame();
	// Results that never come, from a signal that failed, would hold back
	// all the frames after them
	while (pending.size() > MAX_PENDING_FRAMES)
		drop_front();
	take_results();
	take_shim_results();
	ReleaseSRWLockExclusive(&frames_lock);
}

void Dx12GpuTimingShimLine(ID3D12GraphicsCommandList *list)
{
	if (!Profiling::Spike::threshold || !Profiling::Spike::command_detail)
		return;
	const wchar_t *line = Profiling::Spike::command_line;
	if (!line)
		line = OUTSIDE_LINES;
	if ((!shim_stamps.lines.empty() && line == shim_stamps.last_line) || shim_stamps.out_of_queries
	    || shim_stamps.failed || !create_shim_stamps(list))
		return;
	UINT64 used = shim_stamps.written - shim_stamps.taken.load();
	// A list needs room for a line and its end
	if (shim_stamps.lines.empty() && used + 2 > LINE_QUERIES)
		return;
	shim_stamps.last_line = line;
	// The last two go to a line that says why lines ended, and the end
	if (used + 2 >= LINE_QUERIES) {
		shim_stamps.out_of_queries = true;
		line = MORE_LINES;
	}
	stamp(list, line);
}

void Dx12GpuTimingShimClose(ID3D12GraphicsCommandList *list, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 value)
{
	if (shim_stamps.lines.empty())
		return;
	stamp(list, L"");

	ShimSubmission submission = { std::move(shim_stamps.lines), shim_stamps.first, fence, value };
	shim_stamps.lines.clear();
	shim_stamps.out_of_queries = false;
	UINT64 from = submission.first;
	while (from < shim_stamps.written) {
		UINT slot = (UINT)(from % LINE_QUERIES);
		UINT count = (UINT)min(shim_stamps.written - from, (UINT64)(LINE_QUERIES - slot));
		list->ResolveQueryData(shim_stamps.heap, D3D12_QUERY_TYPE_TIMESTAMP, slot, count, shim_stamps.readback,
				slot * sizeof(UINT64));
		from += count;
	}
	if (!shim_stamps.frequency && FAILED(queue->GetTimestampFrequency(&shim_stamps.frequency))) {
		shim_stamps.frequency = 0;
		shim_stamps.failed = true;
		return;
	}

	AcquireSRWLockExclusive(&frames_lock);
	shim_submissions.push_back(std::move(submission));
	ReleaseSRWLockExclusive(&frames_lock);
}

void Dx12GpuTimingShimDiscarded(UINT64 value)
{
	AcquireSRWLockExclusive(&frames_lock);
	if (!shim_submissions.empty() && shim_submissions.back().value == value)
		shim_submissions.back().executed = false;
	ReleaseSRWLockExclusive(&frames_lock);
}
