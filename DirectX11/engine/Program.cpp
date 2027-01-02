#include "../lock.h"
#include "../IniSections.h"
#include "../dx12/DrawPath.h"
#include "Program.h"

#include <algorithm>
#include <ranges>
#include <utility>
#include <variant>

namespace ModEngine {

struct Binding final : CommandListEvaluatable {
	ResourceCopyTarget base;
	std::array<ResourceCopyTarget, 3> variants;
	bool varies = false;

	float evaluate(CommandListState *state, HackerDevice *) override
	{
		auto &slot = variants[static_cast<unsigned>(CurrentApi()) - static_cast<unsigned>(Api::D3D11)];
		return float((slot.type == ResourceCopyTargetType::INVALID ? base : slot).ResolveSlot(state));
	}

	bool static_evaluate(float *, StaticEvaluation) override { return false; }
	bool optimise(HackerDevice *, std::shared_ptr<CommandListEvaluatable> *) override { return false; }
};

using Bindings = std::map<std::wstring, std::shared_ptr<Binding>, WStringInsensitiveLess>;
static std::map<std::wstring, Bindings, WStringInsensitiveLess> bindings;
static std::map<std::wstring, Program, WStringInsensitiveLess> programs;
using Target = std::variant<ExplicitCommandListSection*, CustomShader*>;
using Redirects = std::map<Api, Program*>;
static std::map<Target, Redirects> redirects;

void Reset()
{
	redirects.clear();
	programs.clear();
	bindings.clear();
}

static auto lookup(auto &entries, const std::wstring &name, const std::wstring *ini_namespace)
{
	std::wstring qualified;
	if (ini_namespace && !ini_namespace->empty() && get_namespaced_section_name_lower(&name, ini_namespace, &qualified)) {
		auto it = entries.find(qualified);
		if (it != entries.end())
			return it;
	}
	return entries.find(name);
}

bool DefineBindings(const std::wstring &name, const IniSection &section)
{
	// An invalid local group must still shadow a global group of the same name.
	auto &destination = bindings[name];
	const auto separator = name.find_last_of(L'\\');
	const auto group_name = std::wstring_view(name).substr(separator == std::wstring::npos ? 8 : separator + 1);
	if (section.malformed || group_name.empty() || iswdigit(group_name.front()) ||
		!_wcsnicmp(group_name.data(), L"resource", 8) || !_wcsnicmp(group_name.data(), L"pool", 4) ||
		!std::ranges::all_of(group_name, [](wchar_t c) { return iswalnum(c) || c == L'_'; }))
		return false;
	Bindings group;
	for (const auto &line : section.kv_vec) {
		auto role = line.first;
		auto value = line.second;
		std::ranges::transform(role, role.begin(), ::towlower);
		std::ranges::transform(value, value.begin(), ::towlower);
		const auto dot = role.find(L'.');
		const auto id = role.substr(0, dot);
		if (id.empty() || !std::ranges::all_of(id, [](wchar_t c) { return iswalnum(c) || c == L'_'; }))
			return false;
		auto &binding = group[id];
		if (!binding)
			binding = std::make_shared<Binding>();
		auto *target = &binding->base;
		if (dot != std::wstring::npos) {
			const auto api = FindApi(std::wstring_view(role).substr(dot + 1));
			if (!api)
				return false;
			binding->varies = true;
			target = &binding->variants[static_cast<unsigned>(*api) - static_cast<unsigned>(Api::D3D11)];
		}
		if (target->type != ResourceCopyTargetType::INVALID || value.find(L'[') != std::wstring::npos ||
			!target->ParseTarget(value.c_str(), false, &section.ini_namespace, nullptr, false) ||
			!(target->type & ResourceCopyTargetType::D3D_RESOURCE_MASK))
			return false;
	}
	for (const auto &[key, binding] : group) {
		const auto &base = binding->base;
		if (base.type == ResourceCopyTargetType::INVALID)
			return false;
		for (const auto &variant : binding->variants)
			if (variant.type != ResourceCopyTargetType::INVALID &&
				(variant.type != base.type || variant.shader_type != base.shader_type))
				return false;
	}
	if (group.empty())
		return false;
	destination = std::move(group);
	return true;
}

static std::shared_ptr<Binding> find_binding(const std::wstring &name, const std::wstring *ini_namespace)
{
	const auto separator = name.rfind(L'.');
	if (separator == std::wstring::npos)
		return {};
	const auto group = lookup(bindings, name.substr(0, separator), ini_namespace);
	if (group == bindings.end())
		return {};
	const auto role = group->second.find(name.substr(separator + 1));
	return role == group->second.end() ? nullptr : role->second;
}

bool ResolveBinding(std::wstring_view name, const std::wstring *ini_namespace, ResourceCopyTarget &target)
{
	if (bindings.empty() || name.find(L'.') == std::wstring_view::npos)
		return false;
	auto binding = find_binding(L"Bindings" + std::wstring(name), ini_namespace);
	if (!binding)
		return false;
	target.type = binding->base.type;
	target.shader_type = binding->base.shader_type;
	target.slot = binding->base.slot;
	if (binding->varies) {
		target.slot_expression = std::make_unique<CommandListExpression>();
		target.slot_expression->evaluatable = std::move(binding);
		target.max_slot = UINT_MAX;
	}
	return true;
}

std::shared_ptr<CommandListEvaluatable> PixelBinding(const std::wstring &name, const std::wstring *ini_namespace)
{
	auto binding = find_binding(name, ini_namespace);
	if (!binding)
		return {};
	const auto &base = binding->base;
	if (base.type != ResourceCopyTargetType::SHADER_RESOURCE || base.shader_type != L'p')
		return {};
	return binding;
}

void Declare(const std::wstring &name, Kind kind)
{
	auto &program = programs[name];
	program.id = static_cast<unsigned>(programs.size());
	program.kind = kind;
	program.scoped = kind == Kind::Scope;
	if (kind == Kind::Graph)
		program.graph = std::make_unique<RenderGraph>();
}

Program *Find(const std::wstring &name, const std::wstring *ini_namespace)
{
	auto it = lookup(programs, name, ini_namespace);
	return it == programs.end() ? nullptr : &it->second;
}

bool RegisterRedirect(const std::wstring &target, Api api, Program &replacement)
{
	Target key;
	if (auto it = explicitCommandListSections.find(target); it != explicitCommandListSections.end())
		key = &it->second;
	else if (auto shader = customShaders.find(target); shader != customShaders.end())
		key = &shader->second;
	else
		return false;
	auto [it, inserted] = redirects[key].emplace(api, &replacement);
	if (!inserted)
		it->second = nullptr;
	return inserted;
}

class Redirect final : public CommandListCommand {
	std::unique_ptr<CommandListCommand> original;
	const Redirects &routes;
	bool split;
public:
	Redirect(CommandListCommand *command, const Redirects &routes, bool split) :
		original(command), routes(routes), split(split)
	{
		ini_line = command->ini_line;
	}

	void run(CommandListState *state) override
	{
		auto it = routes.find(CurrentApi());
		if (state->in_redirect || it == routes.end() || !it->second || !it->second->valid) {
			original->run(state);
			return;
		}
		// A plain Legacy run has a second call after the draw. The replacement
		// has already executed both halves together at the first call.
		if (split && state->post)
			return;
		struct Guard {
			CommandListState *state;
			~Guard() { state->in_redirect = false; }
		} guard{state};
		state->in_redirect = true;
		it->second->Run(state);
	}
};

CommandListCommand *ApplyRedirect(CommandListCommand *command)
{
	if (redirects.empty())
		return command;
	Target key;
	bool split = false;
	if (auto *list = dynamic_cast<RunExplicitCommandList*>(command)) {
		key = list->command_list_section;
		split = !list->run_pre_and_post_together;
	} else if (auto *shader = dynamic_cast<RunCustomShaderCommand*>(command))
		key = shader->custom_shader;
	else
		return command;
	auto it = redirects.find(key);
	return it == redirects.end() ? command : new Redirect(command, it->second, split);
}

bool CompileProgram(Program &program, const IniSection &section)
{
	if (section.malformed || !CompileAccess(program, section))
		return false;
	if (auto order = section.kv_map.find(L"order"); order != section.kv_map.end()) {
		if (program.kind != Kind::Pass || _wcsicmp(order->second.c_str(), L"game_targets"))
			return false;
		program.order_by_game_targets = true;
	}
	if (auto depth = section.kv_map.find(L"order_depth"); depth != section.kv_map.end()) {
		program.order_depth = PixelBinding(L"Bindings" + depth->second, &section.ini_namespace);
		if (!program.order_by_game_targets || !program.order_depth)
			return false;
	}
	for (auto [key, target] : {std::pair{L"submit", &program.submit}, {L"fallback_submit", &program.fallback_submit}}) {
		if (auto it = section.kv_map.find(key); it != section.kv_map.end()) {
			*target = FindExplicitCommandListSection(it->second.c_str(), &section.ini_namespace);
			if (!*target)
				return false;
		}
	}
	if (program.fallback_submit && !program.submit)
		return false;
	if (auto it = section.kv_map.find(L"requires_shader"); it != section.kv_map.end()) {
		std::vector<std::wstring> names;
		if (!ParseNames(it->second, names))
			return false;
		for (const auto &name : names) {
			auto shader = lookup(customShaders, name, &section.ini_namespace);
			if (shader == customShaders.end())
				return false;
			program.shaders.push_back(&shader->second);
		}
	}
	if (auto material = section.kv_map.find(L"use_material"); material != section.kv_map.end()) {
		program.material = BindMaterial(material->second, section.ini_namespace);
		if (!program.material || (!program.scoped && section.kv_map.contains(L"scoped")))
			return false;
		program.scoped = true;
	}
	auto it = section.kv_map.find(L"match");
	if (it == section.kv_map.end())
		return true;
	auto expression = it->second;
	std::ranges::transform(expression, expression.begin(), ::towlower);
	CommandListScope globals(1);
	return program.match.parse(&expression, &section.ini_namespace, &globals);
}

struct Invocation {
	const Program *program;
	Invocation *parent;
	CommandListState *state;
	const Program *pass;
	bool submitting = false;
	Dx12GraphicsCommandList *ordered_list = nullptr;
	Dx12GraphicsCommandList::GameTargetOrder previous_order;
	~Invocation()
	{
		if (ordered_list)
			ordered_list->mGameTargetOrder = previous_order;
		state->active_pass = pass;
		state->invocation = parent;
	}
};

Result Program::Run(CommandListState *state)
{
	if (!valid || state->aborted || state->recursion >= MAX_COMMAND_LIST_RECURSION)
		return Result::Failed;
	for (auto *outer = state->invocation; outer; outer = outer->parent)
		if (outer->program == this)
			return Result::Failed;
	if (match.evaluatable && match.evaluate(state) == 0)
		return Result::NoMatch;
	if (std::ranges::any_of(shaders, [](const auto *shader) { return !shader->parsed; }))
		return Result::ShaderUnavailable;
	Invocation active{this, state->invocation, state, state->active_pass};
	state->invocation = &active;
	if (graph)
		return graph->Run(state);
	ResourceScope scope(state);
	if (!resources.empty() && !scope.Enter(*this))
		return Result::MissingResource;
	if (kind == Kind::Pass)
		state->active_pass = this;
	if (order_by_game_targets) {
		if (auto *list = Dx12ScopeCommandList()) {
			active.ordered_list = list;
			const UINT slot = order_depth ? UINT(order_depth->evaluate(state, nullptr)) : list->mGameTargetOrder.depth_slot;
			active.previous_order = std::exchange(list->mGameTargetOrder, {true, slot});
		}
	}
	RunExplicitCommandList call;
	call.command_list_section = &body;
	call.run_pre_and_post_together = true;
	if (scoped) {
		if (!RunScoped(call, state, material.get())) {
			scope.Finish(false);
			return state->aborted ? Result::Failed : Result::MaterialUnavailable;
		}
	} else
		call.run(state);
	return scope.Finish(!state->aborted) ? Result::Complete : Result::Failed;
}

static Invocation *submission(CommandListState *state)
{
	for (auto *frame = state->invocation; frame; frame = frame->parent)
		if (frame->program->submit)
			return frame->submitting ? nullptr : frame;
	return nullptr;
}

bool HasSubmission(CommandListState *state)
{
	return submission(state) != nullptr;
}

class Submit final : public CommandListCommand {
	bool fallback;
public:
	explicit Submit(bool fallback) : fallback(fallback) {}

	void run(CommandListState *state) override
	{
		auto *frame = submission(state);
		if (!frame)
			return;
		const auto &program = *frame->program;
		RunExplicitCommandList call;
		call.command_list_section = fallback && program.fallback_submit ? program.fallback_submit : program.submit;
		call.run_pre_and_post_together = true;
		frame->submitting = true;
		call.run(state);
		frame->submitting = false;
	}
};

class Invoke final : public CommandListCommand {
	Program &program;
public:
	explicit Invoke(Program &program) : program(program) {}
	void run(CommandListState *state) override { program.Run(state); }
};

CommandListCommand *ParseRun(const std::wstring &name, const std::wstring *ini_namespace)
{
	if (name == L"submit" || name == L"fallback_submit")
		return new Submit(name == L"fallback_submit");
	auto *program = Find(name, ini_namespace);
	if (!program)
		return nullptr;
	NoteCall(program);
	return new Invoke(*program);
}

}
