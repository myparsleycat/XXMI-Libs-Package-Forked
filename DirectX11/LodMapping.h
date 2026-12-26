#pragma once

#include "LodCapture.h"

class TextureOverrideMatches;
class CustomResource;
class CommandListState;

namespace LodMapping {
using LodCapture::Draw;
using LodCapture::Recording;
using LodCapture::Skin;

inline std::atomic<unsigned> mode;
inline bool enabled() { return mode.load(std::memory_order_relaxed) != 0; }
inline uint64_t idle_session() { return enabled() ? UINT64_MAX : 0; }

struct Event;
inline thread_local Event *current;
struct DrawScope {
	Event *parent = current;
	DrawScope() { current = nullptr; }
	~DrawScope() { current = parent; }
};

void configure();
void present();
void index_upload(uint64_t serial, uint64_t offset, std::span<const uint8_t> bytes);
bool request(Draw &draw);
void record(Recording &list, Draw &&draw);
void record(Recording &list, const Skin &skin);
void processed(bool skipped, bool mod_draw);
void execute(Recording &parent, const Recording &child);
void submit(const Recording &list, bool vulkan, const void *queue);
bool mapped();
void capacity(unsigned slot, uint64_t bytes);
void supplement(TextureOverrideMatches &matches, CommandListState *state);
CustomResource *replacement(CommandListState *state, const CustomResource *source);
void matched(TextureOverrideMatches &matches);
}
