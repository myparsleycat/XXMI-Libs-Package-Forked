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

enum class Kind { Pass, Scope, Graph };
enum class Result { Complete, NoMatch, MissingResource, MaterialUnavailable, ShaderUnavailable, Blocked, Failed };

struct RenderGraph {
	struct Node {
		Program *pass;
		Program *fallback = nullptr;
		uint64_t bit;
		uint64_t inputs = 0;
		uint64_t fallback_inputs = 0;
	};
	std::vector<Node> order;
	const wchar_t *Compile(const IniSection &section);
	Result Run(CommandListState *state) const;
};

struct Program {
	unsigned id;
	Kind kind;
	bool scoped = false;
	bool order_by_game_targets = false;
	std::shared_ptr<CommandListEvaluatable> order_depth;
	std::unique_ptr<RenderGraph> graph;
	ExplicitCommandListSection body;
	CommandListExpression match;
	CommandListExpression camera;
	std::vector<Access> resources;
	std::vector<CustomShader*> shaders;
	ExplicitCommandListSection *submit = nullptr;
	ExplicitCommandListSection *fallback_submit = nullptr;
	std::unique_ptr<MaterialBinding> material;
	bool valid = false;

	Result Run(CommandListState *state);
};

void Reset();
bool DefineBindings(const std::wstring &name, const IniSection &section);
bool ResolveBinding(std::wstring_view name, const std::wstring *ini_namespace, ResourceCopyTarget &target);
std::shared_ptr<CommandListEvaluatable> PixelBinding(const std::wstring &name, const std::wstring *ini_namespace);
std::unique_ptr<MaterialBinding> BindMaterial(const std::wstring &name, const std::wstring &ini_namespace);
void Declare(const std::wstring &name, Kind kind);
Program *Find(const std::wstring &name, const std::wstring *ini_namespace);
bool RegisterRedirect(const std::wstring &target, Api api, Program &replacement);
CommandListCommand *ApplyRedirect(CommandListCommand *command);
bool CompileProgram(Program &program, const IniSection &section);
CommandListCommand *ParseRun(const std::wstring &name, const std::wstring *ini_namespace);
void NoteCall(Program *program);
bool RunScoped(RunExplicitCommandList &call, CommandListState *state, MaterialBinding *material);
std::span<DirectX::XMFLOAT4> ShimMaterialParams();

}
