#pragma once

#include "Storage.h"
#include <span>

struct IniSection;

namespace ModEngine {

class MaterialBinding : public CommandListCommand {
public:
	virtual bool Bind(CommandListState *state) = 0;
	void run(CommandListState *state) final { Bind(state); }
};

struct Program {
	unsigned id;
	bool scoped = false;
	bool is_pass = false;
	ExplicitCommandListSection body;
	CommandListExpression match;
	CommandListExpression camera;
	std::vector<Access> resources;
	std::unique_ptr<MaterialBinding> material;
	bool valid = false;

	bool Matches(CommandListState *state);
	bool Run(CommandListState *state);
};

void Reset();
bool DefineBindings(const std::wstring &name, const IniSection &section);
bool ResolveBinding(std::wstring_view name, const std::wstring *ini_namespace, ResourceCopyTarget &target);
std::shared_ptr<CommandListEvaluatable> PixelBinding(const std::wstring &name, const std::wstring *ini_namespace);
std::unique_ptr<MaterialBinding> BindMaterial(const std::wstring &name, const std::wstring &ini_namespace);
void Declare(const std::wstring &name, bool is_pass);
Program *Find(const std::wstring &name, const std::wstring *ini_namespace);
bool RegisterRedirect(const std::wstring &target, Api api, Program &replacement);
CommandListCommand *ApplyRedirect(CommandListCommand *command);
bool CompileProgram(Program &program, const IniSection &section);
CommandListCommand *ParseRun(const std::wstring &name, const std::wstring *ini_namespace);
bool RunScoped(RunExplicitCommandList &call, CommandListState *state, MaterialBinding *material);
std::span<DirectX::XMFLOAT4> ShimMaterialParams();

}
