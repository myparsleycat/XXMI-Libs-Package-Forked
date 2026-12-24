#pragma once

#include <Windows.h>

void AcquireHookLock();
bool AcquireExportHookLock();
bool CanWaitForInitialization();
void ReleaseHookLock();

class HookLockGuard {
public:
	HookLockGuard() { AcquireHookLock(); }
	~HookLockGuard() { ReleaseHookLock(); }
	HookLockGuard(const HookLockGuard&) = delete;
	HookLockGuard& operator=(const HookLockGuard&) = delete;
};

namespace safetyhook { class InlineHook; }

struct FunctionHook {
	const char *name;
	// Receives the trampoline before the hook is enabled. Left as it is if the
	// hook cannot be made.
	void **trampoline;
	void *replacement;
	// Where the hook's jump goes, once the hook was created
	void *target;
	safetyhook::InlineHook *inline_hook;
	bool enabled;
	bool enable_failed;
};

// With the hook lock held. Creates the hook, which the next
// ApplyFunctionHooks() enables. Does nothing for a hook that is already
// created, and refuses a function another hook was put on.
bool CreateFunctionHook(FunctionHook *hook, void *target);
// With the hook lock held, before ApplyFunctionHooks(). For a target whose
// jumps lead to the code an already created hook was put on: gives hook that
// hook's trampoline and returns true. Only for functions called the same way,
// as the trampoline then runs the code both of them reach.
bool ShareFunctionHook(FunctionHook *hook, const FunctionHook *created, void *target);
// With the hook lock held, for a created hook
bool EnableFunctionHook(FunctionHook *hook);
// With the hook lock held
bool ApplyFunctionHooks();
// Takes the hook lock, creates the hook and applies it
bool InstallFunctionHook(FunctionHook *hook, void *target);
enum class HookRefresh { Unchanged, Restored, Failed };
// With the hook lock held, for an enabled hook. Hooks the function again after
// something restored the code the hook replaced. Keeps the existing trampoline
// available to callbacks already running.
HookRefresh ReenableFunctionHook(FunctionHook *hook);
// Removes every hook, for a DLL that is unloaded while the process goes on
void RemoveFunctionHooks();

// Keeps the module loaded until the process ends, so hooks in its code stay
// valid. Returns false if that could not be done, and then nothing may be
// hooked in it.
bool PinModule(HMODULE module);
HMODULE PinExecutableModule(const wchar_t *name);
// The address of an export, read from the module's export table without the
// loader. NULL for exports forwarded to another module.
void* FindExport(HMODULE module, const char *name);
struct PinnedExport {
	void *address;
	HMODULE owner;
	bool declared;
};
// Follows forwarders through modules already loaded and pins the code owner.
PinnedExport ResolvePinnedExport(HMODULE module, const char *name);
void* FindPinnedExport(const wchar_t *module_name, const char *name);
