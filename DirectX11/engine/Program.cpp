#include "../lock.h"
#include "../IniSections.h"
#include "Program.h"

#include <algorithm>
#include <ranges>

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
static Bindings bindings;
static std::map<std::wstring, Program, WStringInsensitiveLess> programs;

void Reset()
{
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
		auto &binding = group[name + L"." + id];
		if (!binding)
			binding = std::make_shared<Binding>();
		auto *target = &binding->base;
		if (dot != std::wstring::npos) {
			static constexpr std::wstring_view suffixes[] = { L"d3d11", L"d3d12", L"vulkan" };
			const auto variant = std::ranges::find(suffixes, std::wstring_view(role).substr(dot + 1));
			if (variant == std::end(suffixes))
				return false;
			binding->varies = true;
			target = &binding->variants[variant - suffixes];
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
	bindings.merge(group);
	return true;
}

bool ResolveBinding(std::wstring_view name, const std::wstring *ini_namespace, ResourceCopyTarget &target)
{
	if (bindings.empty() || name.find(L'.') == std::wstring_view::npos)
		return false;
	auto it = lookup(bindings, L"Bindings" + std::wstring(name), ini_namespace);
	if (it == bindings.end())
		return false;
	auto &binding = *it->second;
	target.type = binding.base.type;
	target.shader_type = binding.base.shader_type;
	target.slot = binding.base.slot;
	if (binding.varies) {
		target.slot_expression = std::make_unique<CommandListExpression>();
		target.slot_expression->evaluatable = it->second;
		target.max_slot = UINT_MAX;
	}
	return true;
}

void Declare(const std::wstring &name, bool is_pass)
{
	auto &program = programs[name];
	program.id = static_cast<unsigned>(programs.size());
	program.is_pass = is_pass;
	program.scoped = !is_pass;
}

Program *Find(const std::wstring &name, const std::wstring *ini_namespace)
{
	auto it = lookup(programs, name, ini_namespace);
	return it == programs.end() ? nullptr : &it->second;
}

bool CompileMatch(Program &program, const IniSection &section)
{
	if (section.malformed)
		return false;
	auto it = section.kv_map.find(L"match");
	if (it == section.kv_map.end())
		return true;
	auto expression = it->second;
	std::ranges::transform(expression, expression.begin(), ::towlower);
	CommandListScope globals(1);
	return program.match.parse(&expression, &section.ini_namespace, &globals);
}

bool Program::Matches(CommandListState *state)
{
	return valid && (!match.evaluatable || match.evaluate(state) != 0);
}

void Program::Run(CommandListState *state)
{
	if (state->aborted || !Matches(state))
		return;
	struct ActivePass {
		CommandListState *state;
		const Program *previous;
		bool post;
		~ActivePass()
		{
			state->active_pass = previous;
			state->post = post;
		}
	} active{state, state->active_pass, state->post};
	if (is_pass)
		state->active_pass = this;
	RunExplicitCommandList call;
	call.command_list_section = &body;
	call.run_pre_and_post_together = true;
	if (scoped)
		RunScoped(call, state);
	else
		call.run(state);
}

class Invoke final : public CommandListCommand {
	Program &program;
public:
	explicit Invoke(Program &program) : program(program) {}
	void run(CommandListState *state) override { program.Run(state); }
};

CommandListCommand *ParseRun(const std::wstring &name, const std::wstring *ini_namespace)
{
	auto *program = Find(name, ini_namespace);
	return program ? new Invoke(*program) : nullptr;
}

}
