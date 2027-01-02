#pragma once

#include "../CommandList.h"

struct IniSection;

namespace ModEngine {

struct Program {
	unsigned id;
	ExplicitCommandListSection body;
	CommandListExpression match;
	bool valid = false;

	bool Matches(CommandListState *state);
	void Run(CommandListState *state);
};

void Reset();
bool DefineBindings(const std::wstring &name, const IniSection &section);
bool ResolveBinding(std::wstring_view name, const std::wstring *ini_namespace, ResourceCopyTarget &target);
Program &Declare(const std::wstring &name);
Program *Find(const std::wstring &name, const std::wstring *ini_namespace);
bool CompileMatch(Program &program, const IniSection &section);
CommandListCommand *ParseRun(const std::wstring &name, const std::wstring *ini_namespace);

}
