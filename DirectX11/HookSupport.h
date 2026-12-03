#pragma once

#include <Windows.h>

#include <hook.hpp>

// MH_ApplyQueued enables every hook queued in the process, including one
// another thread has queued but whose trampoline it has not stored yet. So
// creating a hook, storing its trampoline and applying it all happen under
// this lock, for the hooks of hook_manager (QueueHook) as well.
void AcquireHookLock();
bool AcquireExportHookLock();
void ReleaseHookLock();

class HookLockGuard {
public:
	HookLockGuard() { AcquireHookLock(); }
	~HookLockGuard() { ReleaseHookLock(); }
	HookLockGuard(const HookLockGuard&) = delete;
	HookLockGuard& operator=(const HookLockGuard&) = delete;
};

// A MinHook hook of one function. Each hook has its own object rather than an
// entry in hook_manager's list, which finds hooks by the address of the
// replacement: identical replacements may be folded into one function by the
// linker.
struct FunctionHook {
	const char *name;
	// Receives the trampoline before the hook is enabled. Left as it is if the
	// hook cannot be made.
	void **trampoline;
	void *replacement;
	reshade::hook hook;
	bool enabled;
};

// With the hook lock held. Creates the hook and queues it for the next
// ApplyFunctionHooks(). Does nothing for a hook that is already installed.
bool CreateFunctionHook(FunctionHook *hook, void *target);
// With the hook lock held, before ApplyFunctionHooks(). For a target whose
// jumps lead to the code an already created hook was put on: gives hook that
// hook's trampoline and returns true. Only for functions called the same way,
// as the trampoline then runs the code both of them reach.
bool ShareFunctionHook(FunctionHook *hook, const FunctionHook *created, void *target);
// With the hook lock held
bool ApplyFunctionHooks();
// Takes the hook lock, creates the hook and applies it
bool InstallFunctionHook(FunctionHook *hook, void *target);
// With the hook lock held. Writes the hook's jump again after something
// restored the code it replaced. The trampoline stays the same.
bool ReenableFunctionHook(FunctionHook *hook);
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
