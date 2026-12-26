#include "RenderTrace.h"
#include "ShaderRecovery.h"
#include "globals.h"
#include <mutex>
#include <unordered_map>

namespace RenderTrace {
TRACELOGGING_DEFINE_PROVIDER(provider, "XXMI.Render",
	(0xd1bd9d26, 0x2fd1, 0x408a, 0x9e, 0xaa, 0x57, 0x0a, 0xb0, 0xe3, 0x46, 0x5c));

void attach()
{
	TraceLoggingRegister(provider);
}

void detach()
{
	TraceLoggingUnregister(provider);
}

void shader(const ShaderEvent &event)
{
	const auto generation = ShaderRecovery::generation.load();
	const auto evidence = ShaderStats::evidence_revision.load();
	if (ShaderStats::enabled.load(std::memory_order_relaxed))
		LogInfo("Shader %s frame=%llu generation=%llu evidence=%016llx source=%016llx patched=%016llx material=%016llx layout=%016llx result=%08lx attempt=%u due=%llu pending=%zu rule=%S filter=%g entry=%s\n",
			event.operation, event.frame, generation, evidence, event.source, event.patched, event.material, event.layout,
			event.result, event.attempt, event.due, event.pending, event.rule, event.filter, event.entry);
	TraceLoggingWrite(provider, "ShaderTransition", TraceLoggingLevel(WINEVENT_LEVEL_INFO),
		TraceLoggingString(event.operation, "Operation"), TraceLoggingUInt64(event.frame, "Frame"),
		TraceLoggingUInt64(generation, "Generation"), TraceLoggingUInt64(evidence, "Evidence"),
		TraceLoggingUInt64(event.source, "Source"), TraceLoggingUInt64(event.patched, "Patched"),
		TraceLoggingUInt64(event.material, "Material"), TraceLoggingUInt64(event.layout, "Layout"),
		TraceLoggingInt32(event.result, "Result"), TraceLoggingUInt32(event.attempt, "Attempt"),
		TraceLoggingUInt64(event.due, "Due"), TraceLoggingUInt64(event.pending, "Pending"),
		TraceLoggingWideString(event.rule, "Rule"), TraceLoggingFloat32(event.filter, "Filter"), TraceLoggingString(event.entry, "Entry"));
}

struct DrawHash {
	size_t operator()(const ShaderDraw &d) const { return size_t(d.pipeline ^ d.effective ^ d.bound[0] ^ d.generation); }
};
struct DrawCount { UINT64 first, last, count; };
static std::mutex draw_mutex;
static std::unordered_map<ShaderDraw, DrawCount, DrawHash> draws;

void draw(UINT64 frame, ShaderDraw draw)
{
	draw.generation = ShaderRecovery::generation.load();
	std::lock_guard lock(draw_mutex);
	auto &count = draws.try_emplace(draw, frame, frame, 0).first->second;
	count.last = frame;
	++count.count;
}

void flush_draws()
{
	std::lock_guard lock(draw_mutex);
	for (const auto &[d, count] : draws) {
		TraceLoggingWrite(provider, "ShaderDraw", TraceLoggingLevel(WINEVENT_LEVEL_INFO),
			TraceLoggingUInt64(d.generation, "Generation"),
			TraceLoggingUInt64(count.first, "FirstFrame"), TraceLoggingUInt64(count.last, "LastFrame"),
			TraceLoggingUInt64(count.count, "Count"), TraceLoggingUInt32(d.stage, "Stage"),
			TraceLoggingUInt64(d.source, "Source"), TraceLoggingUInt64(d.effective, "Effective"),
			TraceLoggingUInt64(d.pipeline, "Pipeline"), TraceLoggingUInt64(d.layout, "Layout"),
			TraceLoggingUInt64Array(d.required, 2, "RequiredSRV"), TraceLoggingUInt64Array(d.bound, 2, "BoundSRV"),
			TraceLoggingString(d.reason, "Fallback"));
	}
	draws.clear();
}

void record(LONGLONG start, const char *operation, UINT64 id, UINT64 value, const char *result)
{
	if (!start)
		return;
	LARGE_INTEGER end, frequency;
	QueryPerformanceCounter(&end);
	QueryPerformanceFrequency(&frequency);
	TraceLoggingWrite(provider, "RenderSpan",
		TraceLoggingLevel(WINEVENT_LEVEL_INFO),
		TraceLoggingString(operation, "Operation"),
		TraceLoggingUInt64(id, "Object"),
		TraceLoggingUInt64(value, "Value"),
		TraceLoggingUInt64((end.QuadPart - start) * 1000000 / frequency.QuadPart, "DurationUs"),
		TraceLoggingString(result, "Result"));
}
}
