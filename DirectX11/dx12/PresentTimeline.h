#pragma once

#include <cstdint>

struct RenderFrameStamp {
	uint64_t number = 0;
	uint64_t ticks = 0;
};

struct SubmittedDraws {
	uint32_t count = 0;
	uint32_t first_thread = 0;

	void Add(uint64_t draws, uint32_t submitter)
	{
		// A present layer can append its own submission after the game's.
		if (!count)
			first_thread = submitter;
		count = draws > UINT32_MAX - count ? UINT32_MAX : count + uint32_t(draws);
	}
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
	PresentFrame Classify(uint64_t ticks, SubmittedDraws submitted, uint32_t present_thread, const RenderFrameStamp &boundary)
	{
		if (by_boundary != (boundary.number != 0)) {
			by_boundary = boundary.number != 0;
			last_render = {};
			last_draws = {};
			last_present_thread = 0;
			drawn_repeats = 0;
		}

		if (by_boundary) {
			if (boundary.number == last_render.number)
				return PresentFrame::Repeat;
			last_render = boundary;
			return PresentFrame::Rendered;
		}

		// A lighter scene can have as few draws as the UI on a generated
		// picture. Only use the size heuristic for a different submitter
		// or presenter, such as a frame generation worker.
		const bool same_threads = submitted.first_thread == last_draws.first_thread && present_thread == last_present_thread;
		const uint32_t least = last_draws.count / 2 < MIN_FRAME_DRAWS ? last_draws.count / 2 : MIN_FRAME_DRAWS;
		const uint32_t threshold = last_draws.count / 16 > least ? last_draws.count / 16 : least;
		const bool recent = last_render.number && IsRecent(ticks, last_render.ticks);
		if (submitted.count && (!recent || same_threads || submitted.count > threshold || drawn_repeats >= PRESENT_REPEATS_MAX)) {
			drawn_repeats = 0;
			last_draws = submitted;
			last_present_thread = present_thread;
			last_render = {last_render.number + 1, ticks};
			return PresentFrame::Rendered;
		}
		if (submitted.count && recent)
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
	static const uint32_t MIN_FRAME_DRAWS = 8;
	// As many pictures as frame generation adds to one frame of the game
	static const unsigned PRESENT_REPEATS_MAX = 3;

private:
	RenderFrameStamp last_render;
	SubmittedDraws last_draws;
	uint32_t last_present_thread = 0;
	unsigned drawn_repeats = 0;
	bool by_boundary = false;
};
