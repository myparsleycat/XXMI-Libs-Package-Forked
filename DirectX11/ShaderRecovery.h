#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace ShaderRecovery {
enum class Failure { None, Unsupported, Transient, Dependency, Unknown, DeviceLost };
inline std::atomic<uint64_t> generation{}, explicit_reload{};

class Queue;

// Owned by the failed operation. The queue indexes the ticket only while
// scheduled. A demand-only ticket never retains a pipeline or a draw scope.
class Ticket {
	friend class Queue;
	std::shared_ptr<Queue> queue;
	size_t index = SIZE_MAX;
	uint64_t sequence{}, last_demand{}, reload{};
	unsigned delay{};
	bool clean_retry{};
	std::function<void()> work;

public:
	Failure failure{};
	uint64_t due{};
	unsigned attempts{};

	explicit Ticket(std::shared_ptr<Queue> queue) : queue(std::move(queue)) {}
	Ticket(const Ticket &) = delete;
	~Ticket();
	void fail(Failure reason, std::function<void()> resume = {});
	bool claim();
};

class Queue {
	friend class Ticket;
	std::mutex mutex;
	std::vector<Ticket*> heap;
	uint64_t sequence{}, admitted = UINT64_MAX;

	static bool before(const Ticket *a, const Ticket *b)
	{
		return a->due != b->due ? a->due < b->due : a->sequence < b->sequence;
	}

	void place(size_t i, Ticket *ticket)
	{
		heap[i] = ticket;
		ticket->index = i;
	}

	void adjust(size_t i, Ticket *ticket)
	{
		while (i && before(ticket, heap[(i - 1) / 2])) {
			place(i, heap[(i - 1) / 2]);
			i = (i - 1) / 2;
		}
		while (2 * i + 1 < heap.size()) {
			size_t child = 2 * i + 1;
			if (child + 1 < heap.size() && before(heap[child + 1], heap[child]))
				++child;
			if (!before(heap[child], ticket))
				break;
			place(i, heap[child]);
			i = child;
		}
		place(i, ticket);
	}

	void insert(Ticket &ticket)
	{
		ticket.sequence = sequence++;
		heap.push_back(&ticket);
		adjust(heap.size() - 1, &ticket);
	}

	void remove(Ticket &ticket)
	{
		if (ticket.index == SIZE_MAX)
			return;
		auto last = heap.back();
		heap.pop_back();
		if (ticket.index < heap.size())
			adjust(ticket.index, last);
		ticket.index = SIZE_MAX;
	}

	Ticket *next(uint64_t now)
	{
		if (lost || admitted == now)
			return nullptr;
		while (!heap.empty() && heap.front()->due <= now) {
			auto ticket = heap.front();
			if (ticket->work || now - ticket->last_demand <= 1)
				return ticket;
			remove(*ticket);
		}
		return nullptr;
	}

public:
	std::atomic<uint64_t> frame{};
	std::atomic<bool> lost{};

	size_t pending()
	{
		std::lock_guard lock(mutex);
		return heap.size();
	}

	void run()
	{
		std::function<void()> work;
		{
			std::lock_guard lock(mutex);
			const auto now = frame.load();
			auto ticket = next(now);
			if (!ticket || !ticket->work)
				return;
			admitted = now;
			remove(*ticket);
			work = std::move(ticket->work);
		}
		work();
	}
};

inline Ticket::~Ticket()
{
	std::lock_guard lock(queue->mutex);
	queue->remove(*this);
}

inline void Ticket::fail(Failure reason, std::function<void()> resume)
{
	std::lock_guard lock(queue->mutex);
	queue->remove(*this);
	failure = reason;
	work = std::move(resume);
	++attempts;
	reload = explicit_reload.load();
	last_demand = queue->frame.load();
	due = UINT64_MAX;
	if (reason == Failure::DeviceLost)
		queue->lost = true;
	if (queue->lost || (reason != Failure::Transient && (reason != Failure::Unknown || clean_retry)))
		return;
	clean_retry = reason == Failure::Unknown;
	delay = clean_retry ? 1 : delay >= 32 ? 60 : delay ? delay * 2 : 1;
	due = last_demand + delay;
	queue->insert(*this);
}

inline bool Ticket::claim()
{
	std::lock_guard lock(queue->mutex);
	if (queue->lost)
		return false;
	if (due == UINT64_MAX) {
		if ((failure != Failure::Dependency && failure != Failure::Unknown) || reload == explicit_reload.load())
			return false;
		clean_retry = false;
		due = queue->frame.load();
	}
	last_demand = queue->frame.load();
	if (due > last_demand)
		return false;
	if (index == SIZE_MAX)
		queue->insert(*this);
	if (queue->next(last_demand) != this)
		return false;
	queue->remove(*this);
	queue->admitted = last_demand;
	return true;
}
}
