#include "../../ThirdPartyLibs/nlohmann/json.hpp"
#include "Commands.h"
#include "Analysis.h"
#include "Channel.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <format>

namespace DesktopAnalysis {
thread_local CommandBatch *commands;

bool CommandBatch::reserve(size_t bytes)
{
	if (remaining > bytes && events.size() < 100000) {
		remaining -= bytes;
		return true;
	}
	remaining = 0;
	return false;
}

void CommandBatch::begin()
{
	checkpoint = remaining;
	call_checkpoint = call_remaining;
	call_start = calls.size();
	cursor = depth = 0;
	executions.push_back({++next, uint32_t(events.size())});
}

void CommandBatch::end()
{
	auto &run = executions.back();
	if (run.draws.empty()) {
		call_remaining = call_checkpoint;
		calls.resize(call_start);
		for (auto it : pending)
			definitions.erase(it);
		remaining = checkpoint;
		events.resize(run.start);
		executions.pop_back();
	} else {
		if (!remaining && checkpoint)
			Missing("command trace limit reached");
		if (!call_remaining && call_checkpoint)
			Missing("compatibility trace limit reached");
		if (!remaining || !call_remaining)
			calls.resize(call_start);
		run.end = uint32_t(events.size());
	}
	pending.clear();
}

void CommandBatch::Link(uint32_t frame, uint32_t draw, bool mod)
{
	if (reserve(128))
		executions.back().draws.push_back({frame, draw, mod});
	else if (checkpoint && executions.back().draws.empty()) {
		Missing("command trace limit reached");
		checkpoint = 0;
	}
}

void CommandBatch::Enter(const std::wstring &line, bool post, const std::wstring *section)
{
	if (!reserve(160))
		return;
	std::wstring name;
	if (section)
		name = section->substr(0, 256);
	else if (line.starts_with(L"[")) {
		auto end = line.find(L"] ");
		if (end != std::wstring::npos)
			name = line.substr(1, (std::min)(end - 1, size_t(256)));
	}
	auto key = std::make_pair(std::move(name), line.substr(0, 1024));
	auto [it, inserted] = definitions.try_emplace(std::move(key), uint32_t(definitions.size() + 1));
	if (inserted && !reserve(80 + 3 * (it->first.first.size() + it->first.second.size()))) {
		definitions.erase(it);
		return;
	}
	if (inserted)
		pending.push_back(it);
	events.push_back({it->second, cursor, depth++, post});
	cursor = uint32_t(events.size()) - executions.back().start;
}

void CommandBatch::Legacy(const std::wstring &target, uint64_t signature, bool split)
{
	if (!remaining || !cursor || !call_remaining || target.empty() || target.size() > 256)
		return;
	const auto &run = executions.back();
	auto &event = events[run.start + cursor - 1];
	if (event.call)
		return;
	// Bound escaped UTF-16 names independently so extra evidence cannot truncate commands.jsonl.
	const size_t bytes = 224 + 6 * target.size();
	if (bytes >= call_remaining) {
		call_remaining = 0;
		return;
	}
	call_remaining -= bytes;
	calls.push_back({run.id, cursor, DesktopUtf8(target.c_str()), signature, split});
	event.call = uint32_t(calls.size());
}

void CommandBatch::Check(const char *name, bool available)
{
	if (!remaining || !call_remaining || calls.size() == call_start)
		return;
	const auto start = executions.back().start;
	for (uint32_t seq = cursor; seq;) {
		const auto &event = events[start + seq - 1];
		if (event.call) {
			auto [check, inserted] = calls[event.call - 1].checks.try_emplace(name, available);
			if (!inserted && !available)
				check->second = false;
		}
		seq = event.parent;
	}
}

void CommandBatch::Result(const char *result)
{
	if (remaining && cursor)
		events[executions.back().start + cursor - 1].result = result;
}

void CommandBatch::Assign(float value)
{
	if (remaining && cursor) {
		auto &event = events[executions.back().start + cursor - 1];
		event.value = value;
		event.assigned = true;
	}
}

void CommandBatch::Bind(std::string slot, const char *result)
{
	if (remaining && cursor) {
		auto &event = events[executions.back().start + cursor - 1];
		event.slot = std::move(slot);
		event.result = result;
	}
}

void CommandBatch::Outcome(const char *outcome)
{
	executions.back().outcome = outcome;
}

bool CommandBatch::Write(const std::wstring &path) const
{
	using nlohmann::json;
	std::ofstream file((path + L"\\commands.jsonl").c_str(), std::ios::binary);
	size_t budget = limit;
	auto emit = [&](json &&data) {
		data["version"] = 1;
		auto line = data.dump();
		if (line.size() + 1 > budget)
			return false;
		budget -= line.size() + 1;
		file << line << '\n';
		return file.good();
	};
	for (const auto &[key, id] : definitions)
		if (!emit({{"id", id}, {"section", DesktopUtf8(key.first.c_str())}, {"text", DesktopUtf8(key.second.c_str())}}))
			return false;
	for (const auto &run : executions) {
		for (auto &d : run.draws)
			if (!emit({{"execution", run.id}, {"frame", d.frame}, {"draw", d.number},
					{"mod", d.mod}, {"outcome", run.outcome}, {"count", run.end - run.start}}))
				return false;
		for (uint32_t i = run.start; i < run.end; ++i) {
			const auto &e = events[i];
			json row = {{"definition", e.definition}, {"parent", e.parent}, {"depth", e.depth}, {"post", e.post}};
			if (e.result) row["result"] = e.result;
			if (!e.slot.empty()) row["slot"] = e.slot;
			if (e.assigned) {
				char value[64];
				auto converted = std::to_chars(value, value + sizeof(value), e.value);
				row["value"] = std::string(value, converted.ptr);
			}
			if (!emit(std::move(row)))
				return false;
		}
	}
	file.close();
	if (!file.good() || calls.empty())
		return file.good();
	// Older Desktop versions reject unknown fields in commands.jsonl.
	file.open((path + L"\\compatibility.jsonl").c_str(), std::ios::binary);
	budget = limit;
	for (const auto &call : calls)
		if (!emit({{"execution", call.execution}, {"seq", call.seq}, {"target", call.target},
				{"signature", std::format("{:016x}", call.signature)}, {"split", call.split}, {"checks", call.checks}}))
			return false;
	file.close();
	return file.good();
}
}
