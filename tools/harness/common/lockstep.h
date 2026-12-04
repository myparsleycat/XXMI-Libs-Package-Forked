#pragma once

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "isolate.h"

// Bench variants (no DLL, ref, cur) run as separate processes at the same
// time, and their timed frames take turns: lockstep=<ring>:<index>:<count>
// makes this process member <index> of <count>. Every member waits until all
// have reached their timed frames, then member 0 draws block=N frames, hands
// the turn to member 1, and so on around the ring. The frame threads share
// the logical processor of isolate_frame_thread(), so a block of one variant
// and the blocks of the others next to it see the same state of the machine,
// and cur/ref can be taken block by block (lockstep.py).
//
// lockstep=<ring>:<index>:<count>:<previous ring> lets a ring start up while
// the previous one is timing: until the previous ring has drawn its last
// block, the members keep off the frame thread's core and do not start their
// timed frames.
//
// The objects of a ring go when its last process ends, so the last member
// also leaves a file <ring>.done in XH_LOCKSTEP_DIR, which a ring started
// with a previous one needs: the previous ring may have ended before it
// started.
//
// A member ends only after every member of its ring has drawn its last
// block. A missing participant has 60 s to join. A wait for a turn,
// warmup or run completion has a five minute deadline.
//
// Without lockstep= every call does nothing.
struct Lockstep {
	static const int MAX_MEMBERS = 16;

	// What the members of a ring share, in a file mapping named after it. A
	// member's pid is written after its creation time, which tells it from
	// a later process given the same pid.
	struct Shared {
		LONG arrived;
		LONG count;
		volatile LONG pids[MAX_MEMBERS];
		ULONG64 created[MAX_MEMBERS];
	};

	struct Ring {
		std::string name;
		// The file the last member makes when the ring ends, if any
		std::string marker;
		HANDLE mapping = NULL;
		Shared *shared = NULL;
		HANDLE members[MAX_MEMBERS] = {};
		ULONGLONG joined = 0;

		static ULONG64 created_at(HANDLE process)
		{
			FILETIME created = {}, exited, kernel, user;
			GetProcessTimes(process, &created, &exited, &kernel, &user);
			return filetime_ticks(created);
		}

		bool ended() const
		{
			return !marker.empty() && GetFileAttributesA(marker.c_str()) != INVALID_FILE_ATTRIBUTES;
		}

		// Also when no member of the ring has made the mapping yet
		bool open(const std::string &ring_name)
		{
			name = ring_name;
			joined = GetTickCount64();
			mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Shared),
				(std::string("Local\\xh-lockstep-") + name + "-shared").c_str());
			if (mapping)
				shared = (Shared*)MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared));
			return shared != NULL;
		}

		// or_ended: the ring's marker file also ends the wait
		bool wait(HANDLE event, const char *what, bool or_ended)
		{
			const ULONGLONG deadline = GetTickCount64() + 300000;
			for (;;) {
				if (or_ended && ended())
					return true;
				HANDLE handles[MAX_MEMBERS + 1] = { event };
				int member_of[MAX_MEMBERS + 1] = {};
				DWORD n = 1;
				LONG count = shared->count;
				bool missing = count < 1;

				for (int i = 0; i < count && i < MAX_MEMBERS; i++) {
					DWORD pid = (DWORD)shared->pids[i];
					if (pid == GetCurrentProcessId())
						continue;
					if (!pid) {
						missing = true;
						continue;
					}
					if (!members[i]) {
						members[i] = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
						if (members[i] && created_at(members[i]) != shared->created[i]) {
							CloseHandle(members[i]);
							members[i] = NULL;
						}
					}
					if (!members[i]) {
						if (or_ended && ended())
							return true;
						printf("lockstep: member %d of ring %s ended before the ring did, while waiting for %s\n", i, name.c_str(), what);
						return false;
					}
					member_of[n] = i;
					handles[n++] = members[i];
				}
				// The event comes first, so a member that set it and ended
				// does not count as ended early. The marker file is made
				// before the event is set.
				DWORD result = WaitForMultipleObjects(n, handles, FALSE, 1000);
				if (result == WAIT_OBJECT_0)
					return true;
				if (result > WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + n) {
					if (or_ended && ended())
						return true;
					printf("lockstep: member %d of ring %s ended before the ring did, while waiting for %s\n",
						member_of[result - WAIT_OBJECT_0], name.c_str(), what);
					return false;
				}
				if (result != WAIT_TIMEOUT) {
					printf("lockstep: waiting for %s failed (Win32 error %lu)\n", what, GetLastError());
					return false;
				}
				const ULONGLONG now = GetTickCount64();
				if (missing && now - joined > 60000) {
					printf("lockstep: a member of ring %s did not start in 60 s, while waiting for %s\n", name.c_str(), what);
					return false;
				}
				if (now >= deadline) {
					printf("lockstep: timed out waiting for %s in ring %s\n", what, name.c_str());
					return false;
				}
			}
		}
	};

	int index = -1, count = 0;
	int block = 4;
	Ring ring, previous;
	HANDLE arrived_event = NULL, mine = NULL, next = NULL;
	HANDLE done = NULL, previous_done = NULL;
	bool waiting_for_turn = false;
	// 1 while a wait here is under way, for a watchdog of the frames
	volatile LONG waiting = 0;
	MachineLoad block_start;
	ULONG64 all = 0, idle = 0, own = 0;

	bool on() const { return count > 0; }

	bool parse(const char *text)
	{
		char ring_name[64] = {}, previous_name[64] = {};
		int fields = sscanf(text, "%63[^:]:%d:%d:%63s", ring_name, &index, &count, previous_name);
		if (fields < 3 || count < 1 || count > MAX_MEMBERS || index < 0 || index >= count) {
			printf("lockstep=%s is not <ring>:<index>:<count>[:<previous ring>] with at most %d members\n", text, MAX_MEMBERS);
			count = 0;
			return false;
		}
		const char *marker_dir = getenv("XH_LOCKSTEP_DIR");
		if (fields == 4 && !(marker_dir && *marker_dir)) {
			printf("lockstep=%s names a previous ring, which needs XH_LOCKSTEP_DIR (bench.inc.sh sets it)\n", text);
			count = 0;
			return false;
		}
		if (marker_dir && *marker_dir) {
			ring.marker = std::string(marker_dir) + "/" + ring_name + ".done";
			previous.marker = std::string(marker_dir) + "/" + previous_name + ".done";
		}
		std::string base = std::string("Local\\xh-lockstep-") + ring_name;
		bool made = ring.open(ring_name) && (fields < 4 || previous.open(previous_name));
		arrived_event = CreateEventA(NULL, TRUE, FALSE, (base + "-all").c_str());
		mine = CreateEventA(NULL, FALSE, FALSE, (base + "-turn-" + std::to_string(index)).c_str());
		next = CreateEventA(NULL, FALSE, FALSE, (base + "-turn-" + std::to_string((index + 1) % count)).c_str());
		done = CreateEventA(NULL, TRUE, FALSE, (base + "-done").c_str());
		if (fields == 4)
			previous_done = CreateEventA(NULL, TRUE, FALSE, (std::string("Local\\xh-lockstep-") + previous_name + "-done").c_str());
		if (!made || !arrived_event || !mine || !next || !done || (fields == 4 && !previous_done)) {
			printf("lockstep: cannot make the objects of ring %s (Win32 error %lu)\n", ring_name, GetLastError());
			count = 0;
			return false;
		}
		ring.shared->count = count;
		ring.shared->created[index] = Ring::created_at(GetCurrentProcess());
		InterlockedExchange(&ring.shared->pids[index], (LONG)GetCurrentProcessId());
		return true;
	}

	// Before the first frame
	void keep_off_core() const
	{
		if (on())
			isolate_frame_thread(false);
	}

	// At the first timed frame. The other members start up at their own
	// pace (the DLL loads the mods for seconds, nodll does not). Puts the
	// frame thread on its core.
	bool start()
	{
		if (!on()) {
			isolate_frame_thread();
			return true;
		}
		if (previous_done && !wait(previous, previous_done, "the previous ring to end", true))
			return false;
		if (InterlockedIncrement(&ring.shared->arrived) == count)
			SetEvent(arrived_event);
		if (!wait(ring, arrived_event, "the other members to reach their timed frames", false))
			return false;
		isolate_frame_thread();
		waiting_for_turn = index != 0;
		return true;
	}

	// Before timed frame n (0 for the first one)
	bool before(int n)
	{
		if (!on() || n % block)
			return true;
		if (waiting_for_turn && !wait(ring, mine, "the turn", false))
			return false;
		waiting_for_turn = true;
		block_start = machine_load_now();
		return true;
	}

	// After timed frame n; last is the last frame of the run. When it ends
	// this member's block, the caller waits for its GPU work to finish and
	// then calls pass_turn(last), so that the next member's block does not
	// share the GPU with it.
	bool ends_block(int n, bool last) const
	{
		return on() && (!((n + 1) % block) || last);
	}

	// After the last block, waits for the other members to draw theirs:
	// what this process does after its timed frames, such as releasing its
	// device, must not reach their blocks
	bool pass_turn(bool last)
	{
		MachineLoad end = machine_load_now();
		all += end.all - block_start.all;
		idle += end.idle - block_start.idle;
		own += end.own - block_start.own;
		if (!last) {
			SetEvent(next);
			return true;
		}
		isolate_frame_thread(false);
		bool ok = true;
		// Every member has as many blocks, so the last member draws the
		// last one of the ring
		if (index == count - 1) {
			if (!ring.marker.empty()) {
				HANDLE file = CreateFileA(ring.marker.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
				if (file == INVALID_HANDLE_VALUE) {
					printf("lockstep: cannot make %s (Win32 error %lu)\n", ring.marker.c_str(), GetLastError());
					ok = false;
				} else {
					CloseHandle(file);
				}
			}
			SetEvent(done);
		}
		SetEvent(next);
		return wait(ring, done, "the other members to draw their last blocks", false) && ok;
	}

	// The share of the processors other processes used during this member's
	// own blocks, when the other members wait for their turn.
	void print_other_processes_busy() const
	{
		if (!all)
			return;
		double busy = (double)all - (double)idle - (double)own;
		printf("other processes: %.0f%% of the logical processors busy during the timed frames\n", busy > 0 ? 100 * busy / all : 0.0);
	}

	// One line a timed frame: its block, its time in ms and, when extra is
	// given, a second number of the same frame
	bool write_times(const char *path, const std::vector<double> &ms, const std::vector<double> *extra = NULL) const
	{
		FILE *file = fopen(path, "w");
		if (!file) {
			printf("cannot write %s\n", path);
			return false;
		}
		for (size_t n = 0; n < ms.size(); n++) {
			fprintf(file, "%zu %.5f", n / block, ms[n]);
			if (extra && n < extra->size())
				fprintf(file, " %.5f", (*extra)[n]);
			fprintf(file, "\n");
		}
		fclose(file);
		return true;
	}

private:
	bool wait(Ring &of, HANDLE event, const char *what, bool or_ended)
	{
		InterlockedExchange(&waiting, 1);
		bool ok = of.wait(event, what, or_ended);
		InterlockedExchange(&waiting, 0);
		return ok;
	}
};
