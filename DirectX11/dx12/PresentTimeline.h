#pragma once

#include <cstdint>

struct RenderFrameStamp {
	uint64_t number = 0;
	uint64_t ticks = 0;
};

enum class PresentFrame {
	Rendered,
	Repeat,
	Idle,
};

class PresentTimeline {
public:
	// boundary is the last game frame an external source (a latency marker
	// or the Vulkan present) reported, or number 0 without one.
	PresentFrame Classify(uint64_t ticks, uint64_t submitted_draws, const RenderFrameStamp &boundary)
	{
		const uint64_t draws = submitted_draws - draws_seen;
		draws_seen = submitted_draws;

		if (by_boundary != (boundary.number != 0)) {
			by_boundary = boundary.number != 0;
			last_render = {};
			last_draws = 0;
			drawn_repeats = 0;
		}

		if (by_boundary) {
			if (boundary.number == last_render.number)
				return PresentFrame::Repeat;
			last_render = boundary;
			return PresentFrame::Rendered;
		}

		// Frame generation middleware draws a few things of its own, such as
		// the UI composited over generated pictures, on the game's device:
		// up to MIN_FRAME_DRAWS, and no more than half of a frame of a game
		// that draws only a few things itself.
		const uint64_t least = last_draws / 2 < MIN_FRAME_DRAWS ? last_draws / 2 : MIN_FRAME_DRAWS;
		const uint64_t threshold = last_draws / 16 > least ? last_draws / 16 : least;
		const bool recent = last_render.number && IsRecent(ticks, last_render.ticks);
		// More presents with draws than frame generation adds to a frame are
		// the game drawing far less than before
		if (draws && (!recent || draws > threshold || drawn_repeats >= PRESENT_REPEATS_MAX)) {
			drawn_repeats = 0;
			last_draws = draws;
			last_render = {last_render.number + 1, ticks};
			return PresentFrame::Rendered;
		}
		if (draws && recent)
			drawn_repeats++;
		return recent ? PresentFrame::Repeat : PresentFrame::Idle;
	}

	static bool IsRecent(uint64_t ticks, uint64_t source_ticks)
	{
		// Allow any number of displays between renders, with an idle fallback
		// for dialogs and menus that do not submit draws.
		return ticks - source_ticks < RECENT_TICKS;
	}

	static const uint64_t RECENT_TICKS = 250'000;
	static const uint64_t MIN_FRAME_DRAWS = 8;
	// As many pictures as frame generation adds to one frame of the game
	static const unsigned PRESENT_REPEATS_MAX = 3;

private:
	RenderFrameStamp last_render;
	uint64_t draws_seen = 0;
	uint64_t last_draws = 0;
	unsigned drawn_repeats = 0;
	bool by_boundary = false;
};
