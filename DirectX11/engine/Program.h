#pragma once

#include "../CommandList.h"
#include <span>

struct IniSection;

namespace ModEngine {

struct Program {
	unsigned id;
	bool scoped = false;
	bool is_pass = false;
	ExplicitCommandListSection body;
	CommandListExpression match;
	bool valid = false;

	bool Matches(CommandListState *state);
	void Run(CommandListState *state);
};

void Reset();
bool DefineBindings(const std::wstring &name, const IniSection &section);
bool ResolveBinding(std::wstring_view name, const std::wstring *ini_namespace, ResourceCopyTarget &target);
void Declare(const std::wstring &name, bool is_pass);
Program *Find(const std::wstring &name, const std::wstring *ini_namespace);
bool RegisterRedirect(const std::wstring &target, Api api, Program &replacement);
CommandListCommand *ApplyRedirect(CommandListCommand *command);
bool CompileMatch(Program &program, const IniSection &section);
CommandListCommand *ParseRun(const std::wstring &name, const std::wstring *ini_namespace);
void RunScoped(RunExplicitCommandList &call, CommandListState *state);
std::span<DirectX::XMFLOAT4> ShimMaterialParams();

}
