#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>

using std::max;
using std::min;
using INT64 = long long;
constexpr INT64 TICKS_PER_SECOND = 10000000;
using VideoClockTime = std::chrono::steady_clock;

struct {
	std::atomic<unsigned> frame_no = 0;
} globals;
auto *G = &globals;

constexpr auto D3D11_DEVICE_CONTEXT_IMMEDIATE = 0;
struct ID3D11DeviceContext {
	int GetType() const { return D3D11_DEVICE_CONTEXT_IMMEDIATE; }
};

namespace Profiling::Spike {
enum Category { MOD_VIDEO_WAIT };
struct Scope {
	Scope(Category, const wchar_t*) {}
};
}

struct VideoStream {
	bool time = false, shim = true, pending = false, reopen = false, stop = false, has_shown_frame = true;
	struct {
		bool sync = false;
		double speed = 1.0;
	} settings;
	enum class Status { OPEN, FAILED } status = Status::OPEN;
	struct {
		INT64 position, valid_until;
	} slots[1] = {};
	INT64 shown = -1, shown_until = -1;
	unsigned refreshed_frame = 0;
	unsigned first_frame_number = 0;
	double frame_clock = 0;
	INT64 target = 0;
	unsigned last_used = 0;
	std::wstring path;
	std::mutex mutex;
	std::condition_variable cv;

	bool uses_time() const { return time; }
};

void reclaim(VideoStream*) {}
INT64 playback_target(VideoStream *s) { return s->target; }
int ready_slot(VideoStream*, INT64) { return -1; }
bool show(VideoStream*, std::unique_lock<std::mutex>&, ID3D11DeviceContext*) { return true; }
void list_deferred(VideoStream*) {}
void unlist_deferred(VideoStream*) {}

#include "bin/state.inc"

static unsigned failures;
static void expect(const char *message, bool passed)
{
	printf("%s %s\n", passed ? "PASS" : "FAIL", message);
	failures += !passed;
}

int main()
{
	for (bool time : { false, true }) {
		VideoStream stream;
		stream.time = time;
		stream.refreshed_frame = stream.first_frame_number = 20;
		stream.target = time ? TICKS_PER_SECOND : 0;
		use(&stream, nullptr, 0.9f, 19);
		expect(time ? "time ignores a present older than the first draw"
		            : "frame_number ignores a present older than the first draw",
			stream.target == (time ? TICKS_PER_SECOND : 0));

		const INT64 next_target = time ? 2 * TICKS_PER_SECOND : 1;
		use(&stream, nullptr, 2, 21);
		use(&stream, nullptr, 1, 20);
		const bool kept_after_late_present = stream.target == next_target;
		use(&stream, nullptr, 3, 21);
		expect(time ? "time keeps the newest draw across late and repeated presents"
		            : "frame_number keeps the newest draw across late and repeated presents",
			kept_after_late_present && stream.target == next_target);

		use(&stream, nullptr, 1.5f, 22);
		expect("the next draw advances the frame clock and never decreases the time clock",
			stream.target == (time ? 2 * TICKS_PER_SECOND : 2));
	}
	{
		VideoStream stream;
		stream.refreshed_frame = stream.first_frame_number = UINT_MAX;
		use(&stream, nullptr, 0, 0);
		use(&stream, nullptr, 0, UINT_MAX);
		expect("frame_number accepts wrap and rejects the previous frame", stream.target == 1);
	}
	{
		using namespace std::chrono;
		VideoStream stream;
		std::unique_lock lock(stream.mutex);
		const auto start = VideoClockTime::now();
#if LEGACY_WAIT
		const int frame = wait_for_frame(&stream, lock, true);
#else
		const int frame = wait_for_frame(&stream, lock, true, start + milliseconds(40));
#endif
		const auto elapsed = VideoClockTime::now() - start;
		expect("first-frame wait uses the remaining opening budget", frame == -1
			&& elapsed >= milliseconds(40) && elapsed < seconds(1));
	}
	return failures ? 2 : 0;
}
