#pragma once

#include <windows.h>
#include <winmeta.h>
#include <TraceLoggingProvider.h>
#include "ShaderStats.h"

namespace RenderTrace {
TRACELOGGING_DECLARE_PROVIDER(provider);

void attach();
void detach();

inline bool enabled()
{
	return TraceLoggingProviderEnabled(provider, WINEVENT_LEVEL_INFO, 0);
}

inline std::atomic<UINT64> regex_hits;

inline void regex_memory_hit()
{
	ShaderStats::memory_hits.add();
	if (enabled())
		regex_hits.fetch_add(1, std::memory_order_relaxed);
}

inline LONGLONG now()
{
	if (!enabled())
		return 0;
	LARGE_INTEGER time;
	QueryPerformanceCounter(&time);
	return time.QuadPart;
}

void record(LONGLONG start, const char *operation, UINT64 id, UINT64 value = 0, const char *result = "");

struct ShaderEvent {
	const char *operation;
	UINT64 frame, source, patched, layout;
	LONG result;
	unsigned attempt;
	UINT64 due;
	size_t pending;
	UINT64 material = 0;
	const wchar_t *rule = L"";
	float filter = 0;
	const char *entry = "";
};
void shader(const ShaderEvent &event);

struct ShaderDraw {
	UINT64 source, effective, pipeline, layout;
	UINT64 required[2], bound[2];
	const char *reason;
	unsigned stage;
	UINT64 generation;
	bool operator==(const ShaderDraw &) const = default;
};
void draw(UINT64 frame, ShaderDraw draw);
void flush_draws();

class Span {
	const LONGLONG start = now();
	const char *operation;

public:
	UINT64 id;
	UINT64 value;
	const char *result = "";

	Span(const char *operation, UINT64 id = 0, UINT64 value = 0)
		: operation(operation), id(id), value(value) {}
	~Span()
	{
		if (start)
			record(start, operation, id, value, result);
	}
};
}
