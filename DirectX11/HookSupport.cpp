// FindExport follows ReShade's hook_manager.cpp:
// Copyright (C) 2014 Patrick Mours
// SPDX-License-Identifier: BSD-3-Clause OR MIT

#include "HookSupport.h"

#include <charconv>
#include <cstring>
#include <psapi.h>
#include <string_view>
#include <winternl.h>

#include <safetyhook/inline_hook.hpp>
#include <new>

#include "log.h"

static SRWLOCK hook_lock = SRWLOCK_INIT;
static thread_local bool owns_hook_lock;

void AcquireHookLock()
{
	AcquireSRWLockExclusive(&hook_lock);
	owns_hook_lock = true;
}

bool CanWaitForInitialization()
{
	if (owns_hook_lock)
		return false;
	using WithinLoaderCallout = BOOLEAN (NTAPI *)();
	auto in_loader = reinterpret_cast<WithinLoaderCallout>(
		FindExport(GetModuleHandleW(L"ntdll.dll"), "RtlIsThreadWithinLoaderCallout"));
	return in_loader && !in_loader();
}

bool AcquireExportHookLock()
{
	if (owns_hook_lock)
		return false;
	if (!TryAcquireSRWLockExclusive(&hook_lock)) {
		// An ordinary load must wait so the caller can use its exports as soon
		// as it returns. A DLL initializer cannot wait for the hook owner.
		if (!CanWaitForInitialization())
			return false;
		AcquireHookLock();
		return true;
	}
	owns_hook_lock = true;
	return true;
}

void ReleaseHookLock()
{
	owns_hook_lock = false;
	ReleaseSRWLockExclusive(&hook_lock);
}

// Every hook that was created, for RemoveFunctionHooks. Fixed storage, as this
// is used from DllMain.
static FunctionHook *created_hooks[256];
static size_t created_count;

static bool committed(const void *address, size_t size, DWORD protections)
{
	MEMORY_BASIC_INFORMATION info;

	if (!VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT || !(info.Protect & protections)
	    || (info.Protect & PAGE_GUARD))
		return false;
	return (const BYTE*)address + size <= (const BYTE*)info.BaseAddress + info.RegionSize;
}

static const FunctionHook* hook_made_at(const void *site)
{
	for (size_t i = 0; i < created_count; i++) {
		if (created_hooks[i]->target == site)
			return created_hooks[i];
	}
	return nullptr;
}

static const DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
static const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ
	| PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;

// Where the jumps the code at target starts with lead, if that is in a module
// other than this one. A hook of another program is such a jump, and RTSS
// writes its jump again over one put on top of it, leaving ours out of the
// calls.
//
// The jumps are followed until they reach code in another module, and the
// hook goes there. A jump that code starts with is not followed: ReShade's
// CreateDXGIFactory starts with a jump to its CreateDXGIFactory1, and
// following it would put two of our hooks on one function.
//
static void* hook_site(void *target)
{
	BYTE *at = (BYTE*)target;
	HMODULE self, origin = NULL, owner;

	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)&hook_site, &self))
		return target;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		(LPCWSTR)target, &origin);
	for (int jumps = 0; jumps < 8 && committed(at, 6, executable); jumps++) {
		BYTE *next;

		if (hook_made_at(at))
			break;
		if (at != target
		    && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				(LPCWSTR)at, &owner)
		    && owner != origin)
			break;

		if (at[0] == 0xE9) {
			next = at + 5 + *(INT32*)(at + 1);
		} else if (at[0] == 0xEB) {
			next = at + 2 + *(INT8*)(at + 1);
		} else if (at[0] == 0xFF && at[1] == 0x25) {
			BYTE **slot = (BYTE**)(at + 6 + *(INT32*)(at + 2));
			if (!committed(slot, sizeof(*slot), readable))
				break;
			next = *slot;
		} else {
			break;
		}
		if (!committed(next, 1, executable))
			break;
		at = next;
	}
	if (at == target
	    || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCWSTR)at, &owner)
	    || owner == self || !PinModule(owner))
		return target;
	return at;
}

static bool prepare_inline_hook(FunctionHook *hook)
{
	const BYTE *code = (const BYTE*)hook->target;

	// SafetyHook can start a 15-byte decode 13 bytes into its 14-byte fallback jump.
	// Its patch operation restores one protection value for the whole range.
	constexpr size_t decode_span = 14 + 15 - 1;
	if (!committed(code, decode_span, readable & executable)) {
		LogInfo("Failed to hook %s: insufficient readable executable code at %p\n", hook->name, code);
		return false;
	}
	auto result = safetyhook::InlineHook::create(hook->target, hook->replacement, safetyhook::InlineHook::StartDisabled);
	if (!result) {
		LogInfo("Failed to hook %s: SafetyHook error %d\n", hook->name, int(result.error().type));
		return false;
	}
	auto handle = new (std::nothrow) safetyhook::InlineHook(std::move(*result));
	if (!handle)
		return false;
	InterlockedExchangePointer(hook->trampoline, handle->original<void*>());
	hook->inline_hook = handle;
	return true;
}

bool CreateFunctionHook(FunctionHook *hook, void *target)
{
	if (hook->inline_hook)
		return !hook->enable_failed;
	if (!target) {
		LogInfo("Failed to hook %s: no address\n", hook->name);
		return false;
	}
	void *site = hook_site(target);
	if (site != target) {
		LogInfo("Hooking %s at %p, where the jumps at %p lead\n", hook->name, site, target);
		target = site;
	}
	if (const FunctionHook *made = hook_made_at(target)) {
		LogInfo("Failed to hook %s: %s is hooked at %p already\n", hook->name, made->name, target);
		return false;
	}
	if (created_count == ARRAYSIZE(created_hooks)) {
		LogInfo("Failed to hook %s: too many hooks\n", hook->name);
		return false;
	}

	hook->target = target;
	if (!prepare_inline_hook(hook)) {
		hook->target = nullptr;
		return false;
	}
	created_hooks[created_count++] = hook;
	return true;
}

bool ShareFunctionHook(FunctionHook *hook, const FunctionHook *created, void *target)
{
	if (!target || !created->inline_hook || created->enable_failed || hook_site(target) != created->target)
		return false;
	LogInfo("Hooking %s through the hook of %s, both lead to %p\n", hook->name, created->name, created->target);
	InterlockedExchangePointer(hook->trampoline, *created->trampoline);
	return true;
}

bool EnableFunctionHook(FunctionHook *hook)
{
	if (hook->enabled)
		return true;
	if (hook->enable_failed)
		return false;
	const auto &original = hook->inline_hook->original_bytes();
	if (!committed(hook->target, original.size(), readable & executable)
	    || memcmp(hook->target, original.data(), original.size())) {
		LogInfo("Failed to enable the hook of %s: the code at %p changed\n", hook->name, hook->target);
		hook->enable_failed = true;
		return false;
	}
	auto status = hook->inline_hook->enable();
	if (!status) {
		LogInfo("Failed to enable the hook of %s: SafetyHook error %d\n", hook->name, int(status.error().type));
		hook->enable_failed = true;
		return false;
	}
	hook->enabled = true;
	return true;
}

bool ApplyFunctionHooks()
{
	bool applied = true;

	for (size_t i = 0; i < created_count; i++) {
		FunctionHook *hook = created_hooks[i];
		if (!hook->enabled && !hook->enable_failed)
			applied &= EnableFunctionHook(hook);
	}
	return applied;
}

bool InstallFunctionHook(FunctionHook *hook, void *target)
{
	HookLockGuard lock;

	return CreateFunctionHook(hook, target) && EnableFunctionHook(hook);
}

HookRefresh ReenableFunctionHook(FunctionHook *hook)
{
	const auto &original = hook->inline_hook->original_bytes();
	if (!committed(hook->target, original.size(), readable & executable))
		return HookRefresh::Failed;
	if (memcmp(hook->target, original.data(), original.size()))
		return HookRefresh::Unchanged;
	auto status = hook->inline_hook->reapply();
	if (!status) {
		LogInfo("Failed to reenable the hook of %s: SafetyHook error %d\n", hook->name, int(status.error().type));
		return HookRefresh::Failed;
	}
	return HookRefresh::Restored;
}

void RemoveFunctionHooks()
{
	HookLockGuard lock;

	for (size_t i = created_count; i-- > 0;) {
		delete created_hooks[i]->inline_hook;
		created_hooks[i]->target = nullptr;
		created_hooks[i]->inline_hook = nullptr;
		created_hooks[i]->enabled = false;
		created_hooks[i]->enable_failed = false;
	}
	created_count = 0;
}

// The prefix of ntdll's LDR_DATA_TABLE_ENTRY through Flags.
struct LoaderModuleEntry {
	LIST_ENTRY load_order, memory_order, initialization_order;
	HMODULE base;
	void *entry_point;
	ULONG image_size;
	UNICODE_STRING full_name, base_name;
	ULONG flags;
};

struct ModuleAttachState {
	HMODULE module;
	bool attached;
};

static void NTAPI read_attach_state(LoaderModuleEntry *entry, void *context, BOOLEAN *stop)
{
	auto *state = static_cast<ModuleAttachState*>(context);
	if (entry->base == state->module) {
		constexpr ULONG process_attach_called = 0x00080000;
		state->attached = (entry->flags & process_attach_called) != 0;
		*stop = TRUE;
	}
}

static bool is_executable_module(HMODULE module)
{
	MODULEINFO info = {};
	if (!GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info)))
		return false;
	if (info.EntryPoint)
		return true;
	auto *base = reinterpret_cast<const BYTE*>(module);
	auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
	auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
	if (nt->OptionalHeader.AddressOfEntryPoint)
		return false;

	// Both a normally loaded /NOENTRY image and an inspection mapping have
	// a null entry point. Only the former goes through process attach.
	using EnumerateModules = NTSTATUS (NTAPI *)(ULONG, decltype(&read_attach_state), void*);
	auto enumerate = reinterpret_cast<EnumerateModules>(
		FindExport(GetModuleHandleW(L"ntdll.dll"), "LdrEnumerateLoadedModules"));
	ModuleAttachState state = { module, false };
	return enumerate && enumerate(0, read_attach_state, &state) >= 0 && state.attached;
}

bool PinModule(HMODULE module)
{
	HMODULE pinned;

	if (!module || !is_executable_module(module))
		return false;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
			(LPCWSTR)module, &pinned) || pinned != module) {
		LogInfo("Failed to keep the module at %p loaded, not hooking it\n", module);
		return false;
	}
	return true;
}

HMODULE PinExecutableModule(const wchar_t *name)
{
	HMODULE module;
	if (!GetModuleHandleExW(0, name, &module))
		return nullptr;

	// A DONT_RESOLVE_DLL_REFERENCES mapping is visible by name too.
	// Hold the lookup reference across the entry point check and the pin.
	bool pinned = PinModule(module);
	FreeLibrary(module);
	return pinned ? module : nullptr;
}

static void* lookup_export(HMODULE module, const char *name, std::string_view *forwarder)
{
	BYTE *base = (BYTE*)module;

	if (!base)
		return NULL;

	const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER*)base;
	if (dos->e_magic != IMAGE_DOS_SIGNATURE)
		return NULL;
	const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE)
		return NULL;
	const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
	if (!dir.VirtualAddress || !dir.Size)
		return NULL;

	const IMAGE_EXPORT_DIRECTORY *exports = (const IMAGE_EXPORT_DIRECTORY*)(base + dir.VirtualAddress);
	const DWORD *names = (const DWORD*)(base + exports->AddressOfNames);
	const WORD *ordinals = (const WORD*)(base + exports->AddressOfNameOrdinals);
	const DWORD *functions = (const DWORD*)(base + exports->AddressOfFunctions);

	DWORD index;
	if (IS_INTRESOURCE(name)) {
		index = LOWORD(reinterpret_cast<ULONG_PTR>(name)) - exports->Base;
	} else {
		DWORD low = 0, high = exports->NumberOfNames;
		while (low < high) {
			const DWORD mid = low + (high - low) / 2;
			if (strcmp((const char*)(base + names[mid]), name) < 0)
				low = mid + 1;
			else
				high = mid;
		}
		if (low == exports->NumberOfNames || strcmp((const char*)(base + names[low]), name))
			return nullptr;
		index = ordinals[low];
	}
	if (index >= exports->NumberOfFunctions || !functions[index])
		return nullptr;
	const DWORD rva = functions[index];
	if (rva < dir.VirtualAddress || rva - dir.VirtualAddress >= dir.Size)
		return base + rva;

	if (!forwarder)
		return nullptr;
	const char *forward = reinterpret_cast<const char*>(base + rva);
	const char *end = static_cast<const char*>(memchr(forward, 0, dir.Size - (rva - dir.VirtualAddress)));
	if (end)
		*forwarder = std::string_view(forward, end - forward);
	return nullptr;
}

void* FindExport(HMODULE module, const char *name)
{
	return lookup_export(module, name, nullptr);
}

static PinnedExport resolve_pinned_export(HMODULE module, const char *name, unsigned int remaining_forwards)
{
	constexpr PinnedExport unavailable = { nullptr, nullptr, true };
	std::string_view forward;
	if (void *address = lookup_export(module, name, &forward))
		return PinModule(module) ? PinnedExport{ address, module, true } : unavailable;
	if (forward.empty())
		return {};
	const size_t dot = forward.rfind('.');
	char target_name[MAX_PATH];
	if (!remaining_forwards || dot == 0 || dot >= sizeof(target_name) || dot + 1 == forward.size()
			|| !is_executable_module(module))
		return unavailable;
	forward.copy(target_name, dot);
	target_name[dot] = 0;
	const char *symbol = forward.data() + dot + 1;
	if (*symbol == '#') {
		WORD ordinal;
		const char *end = forward.data() + forward.size();
		auto parsed = std::from_chars(symbol + 1, end, ordinal);
		if (parsed.ec != std::errc{} || parsed.ptr != end)
			return unavailable;
		symbol = MAKEINTRESOURCEA(ordinal);
	}
	HMODULE target;
	if (!GetModuleHandleExA(0, target_name, &target))
		return unavailable;
	PinnedExport result = resolve_pinned_export(target, symbol, remaining_forwards - 1);
	FreeLibrary(target);
	return result.address ? result : unavailable;
}

PinnedExport ResolvePinnedExport(HMODULE module, const char *name)
{
	// Bound the traversal in case two modules forward back to each other.
	return resolve_pinned_export(module, name, 32);
}

void* FindPinnedExport(const wchar_t *module_name, const char *name)
{
	HMODULE module;
	if (!GetModuleHandleExW(0, module_name, &module))
		return nullptr;
	void *address = ResolvePinnedExport(module, name).address;
	FreeLibrary(module);
	return address;
}
