#include <windows.h>
#include <cstdio>

#include "HookSupport.h"
#include "log.h"

FILE *LogFile = stderr;
LogVerbosity gLogVerbosity = LogVerbosity::INFO;

static bool inspection_unloads()
{
	HMODULE probe = LoadLibraryExW(L"d3d11.dll", nullptr,
		LOAD_LIBRARY_SEARCH_SYSTEM32 | DONT_RESOLVE_DLL_REFERENCES);
	if (!probe)
		return false;
	HMODULE wrapper = LoadLibraryW(L"wrapper.dll");
	if (!wrapper || !FreeLibrary(wrapper) || !FreeLibrary(probe))
		return false;
	return !GetModuleHandleW(L"d3d11.dll");
}

static bool forwarders_keep_owner()
{
	const wchar_t *name = L"hook_forwarder.dll";
	HMODULE forwarder = LoadLibraryW(name);
	if (!forwarder)
		return false;
	auto pending = ResolvePinnedExport(forwarder, "ByName");
	auto missing = ResolvePinnedExport(forwarder, "Missing");
	if (!pending.declared || pending.address || missing.declared || GetModuleHandleW(L"hook_owner.dll"))
		return false;
	HMODULE probe = LoadLibraryExW(L"hook_owner.dll", nullptr, DONT_RESOLVE_DLL_REFERENCES);
	if (!probe || FindPinnedExport(name, "ByName") || !FreeLibrary(probe) || GetModuleHandleW(L"hook_owner.dll"))
		return false;
	HMODULE owner = LoadLibraryW(L"hook_owner.dll");
	if (!owner)
		return false;
	void *expected = reinterpret_cast<void*>(GetProcAddress(owner, "nvapi_QueryInterface"));
	auto by_name = ResolvePinnedExport(forwarder, "ByName");
	void *with_suffix = FindPinnedExport(name, "WithSuffix");
	return FreeLibrary(forwarder) && FreeLibrary(owner) && expected && by_name.address == expected
		&& by_name.owner == owner && with_suffix == expected
		&& GetModuleHandleW(L"hook_owner.dll") == owner;
}

static void *(__cdecl *owner_original)(unsigned);

static void* __cdecl owner_replacement(unsigned id)
{
	return static_cast<char*>(owner_original(id)) + 0x10;
}

static bool duplicate_refused()
{
	HMODULE owner = LoadLibraryW(L"hook_owner.dll");
	if (!owner)
		return false;
	auto query = reinterpret_cast<void *(__cdecl*)(unsigned)>(GetProcAddress(owner, "nvapi_QueryInterface"));
	void *other_original = nullptr;
	FunctionHook first = { "owner", reinterpret_cast<void**>(&owner_original),
		reinterpret_cast<void*>(&owner_replacement) };
	FunctionHook duplicate = { "duplicate", &other_original, first.replacement };
	bool created, rejected, staged, applied;
	{
		HookLockGuard lock;
		created = CreateFunctionHook(&first, query);
		rejected = !CreateFunctionHook(&duplicate, query);
		staged = owner_original && !owner_original(1) && !query(1);
		applied = ApplyFunctionHooks();
	}
	bool hooked = query(1) == reinterpret_cast<void*>(0x10);
	RemoveFunctionHooks();
	bool removed = !query(1);
	FreeLibrary(owner);
	return created && rejected && staged && applied && hooked && removed && !other_original;
}

static void *(__cdecl *foreign_original)(unsigned);

static void* __cdecl chained_query(unsigned id)
{
	return static_cast<char*>(foreign_original(id)) + 0x1000;
}

static bool write_code(void *at, const BYTE *code, size_t size)
{
	DWORD protection;

	if (!VirtualProtect(at, size, PAGE_EXECUTE_READWRITE, &protection))
		return false;
	memcpy(at, code, size);
	VirtualProtect(at, size, protection, &protection);
	FlushInstructionCache(GetCurrentProcess(), at, size);
	return true;
}

static void* __cdecl isolated_replacement(unsigned id)
{
	return reinterpret_cast<void*>(UINT_PTR(id) + 0x10);
}

static bool enable_failure_isolated()
{
	BYTE *code = static_cast<BYTE*>(VirtualAlloc(nullptr, 96, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (!code)
		return false;
	// mov rax, 1; ret. The final immediate byte is part of the hook's original code.
	const BYTE function[] = { 0x48, 0xB8, 1, 0, 0, 0, 0, 0, 0, 0, 0xC3 };
	void *originals[3] = {};
	void *replacement = reinterpret_cast<void*>(&isolated_replacement);
	FunctionHook rejected = { "rejected", &originals[0], replacement };
	FunctionHook batched = { "batched", &originals[1], replacement };
	FunctionHook installed = { "installed", &originals[2], replacement };
	bool prepared = write_code(code, function, sizeof(function))
		&& write_code(code + 32, function, sizeof(function)) && write_code(code + 64, function, sizeof(function));
	bool first_batch = false;
	if (prepared) {
		HookLockGuard lock;
		const BYTE changed = 1;
		first_batch = CreateFunctionHook(&rejected, code) && CreateFunctionHook(&batched, code + 32)
			&& write_code(code + 9, &changed, 1) && !ApplyFunctionHooks();
	}
	auto batched_call = reinterpret_cast<void *(__cdecl*)(unsigned)>(code + 32);
	auto installed_call = reinterpret_cast<void *(__cdecl*)(unsigned)>(code + 64);
	bool independent = first_batch && batched_call(1) == reinterpret_cast<void*>(0x11)
		&& InstallFunctionHook(&installed, code + 64) && installed_call(1) == reinterpret_cast<void*>(0x11);
	bool settled;
	{
		HookLockGuard lock;
		settled = ApplyFunctionHooks();
	}
	RemoveFunctionHooks();
	VirtualFree(code, 0, MEM_RELEASE);
	return independent && settled;
}

static bool write_jump(void *at, void *to)
{
	BYTE jump[14] = { 0xFF, 0x25 };

	memcpy(jump + 6, &to, sizeof(to));
	return write_code(at, jump, sizeof(jump));
}

// Makes foreign_hook.dll's TailDetour start with a jump to its Detour, as
// ReShade's CreateDXGIFactory jumps to its CreateDXGIFactory1. saved receives
// the code the jump replaces.
static bool write_tail_call(BYTE *tail, BYTE *detour, BYTE (&saved)[5])
{
	BYTE tail_call[5] = { 0xE9 };
	INT32 offset = static_cast<INT32>(detour - (tail + sizeof(tail_call)));

	memcpy(tail_call + 1, &offset, sizeof(offset));
	memcpy(saved, tail, sizeof(saved));
	return write_code(tail, tail_call, sizeof(tail_call));
}

static void *(__cdecl *tail_original)(unsigned);
static void *(__cdecl *detour_original)(unsigned);

static void* __cdecl tail_replacement(unsigned id)
{
	return static_cast<char*>(tail_original(id)) + 0x10;
}

static void* __cdecl detour_replacement(unsigned id)
{
	return static_cast<char*>(detour_original(id)) + 0x100;
}

// Another program's hook function can start with its own tail call, as
// ReShade's CreateDXGIFactory jumps to its CreateDXGIFactory1. Two exports
// hooked by it must still get a hook each, on its function they jump to.
static bool foreign_tail_call_kept_apart()
{
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!foreign)
		return false;
	BYTE *tail = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "TailDetour"));
	BYTE *detour = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "Detour"));
	BYTE saved[5], unhooked[sizeof(saved)];
	if (!tail || !detour || !write_tail_call(tail, detour, saved))
		return false;
	BYTE *exports = static_cast<BYTE*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	memcpy(unhooked, tail, sizeof(unhooked));
	FunctionHook tail_hook = { "first", reinterpret_cast<void**>(&tail_original),
		reinterpret_cast<void*>(&tail_replacement) };
	FunctionHook detour_hook = { "second", reinterpret_cast<void**>(&detour_original),
		reinterpret_cast<void*>(&detour_replacement) };
	bool called = false;
	if (exports) {
		auto first = reinterpret_cast<void *(__cdecl*)(unsigned)>(exports);
		auto second = reinterpret_cast<void *(__cdecl*)(unsigned)>(exports + 32);
		bool hooked = write_jump(exports, tail) && write_jump(exports + 32, detour)
			&& InstallFunctionHook(&tail_hook, exports) && InstallFunctionHook(&detour_hook, exports + 32);
		called = hooked && tail_hook.target == tail && first(1) == reinterpret_cast<void*>(2 + 0x100 + 0x10)
			&& second(1) == reinterpret_cast<void*>(2 + 0x100);
		RemoveFunctionHooks();
		VirtualFree(exports, 0, MEM_RELEASE);
	}
	bool kept = !memcmp(tail, unhooked, sizeof(unhooked));
	return write_code(tail, saved, sizeof(saved)) && called && kept;
}

static void *(__cdecl *shared_original)(unsigned);
static void *(__cdecl *sharing_original)(unsigned);

static void* __cdecl shared_replacement(unsigned id)
{
	return static_cast<char*>(shared_original(id)) + 0x100;
}

// Two exports whose jumps lead to one function, as DllMain allows for the DXGI
// factories: the second export uses the first one's hook, and an export whose
// jumps lead to a function that jumps to it is refused.
static bool shared_site_uses_one_hook()
{
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!foreign)
		return false;
	BYTE *tail = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "TailDetour"));
	BYTE *detour = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "Detour"));
	BYTE saved[5];
	if (!tail || !detour || !write_tail_call(tail, detour, saved))
		return false;
	BYTE *exports = static_cast<BYTE*>(VirtualAlloc(nullptr, 96, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	FunctionHook first_hook = { "first", reinterpret_cast<void**>(&shared_original),
		reinterpret_cast<void*>(&shared_replacement) };
	FunctionHook second_hook = { "second", reinterpret_cast<void**>(&sharing_original), nullptr };
	bool called = false;
	if (exports) {
		if (write_jump(exports, detour) && write_jump(exports + 32, detour) && write_jump(exports + 64, tail)) {
			bool created, duplicate, elsewhere, shared, applied;
			{
				HookLockGuard lock;
				created = CreateFunctionHook(&first_hook, exports);
				duplicate = !CreateFunctionHook(&second_hook, exports + 32);
				elsewhere = !ShareFunctionHook(&second_hook, &first_hook, exports + 64);
				shared = ShareFunctionHook(&second_hook, &first_hook, exports + 32);
				applied = ApplyFunctionHooks();
			}
			auto second = reinterpret_cast<void *(__cdecl*)(unsigned)>(exports + 32);
			called = created && duplicate && elsewhere && shared && applied && sharing_original == shared_original
				&& second(1) == reinterpret_cast<void*>(2 + 0x100);
			RemoveFunctionHooks();
		}
		VirtualFree(exports, 0, MEM_RELEASE);
	}
	return write_code(tail, saved, sizeof(saved)) && called;
}

static void *(__cdecl *inner_original)(unsigned);
static void *(__cdecl *outer_original)(unsigned);

static void* __cdecl inner_replacement(unsigned id)
{
	return static_cast<char*>(inner_original(id)) + 0x100;
}

static void* __cdecl outer_replacement(unsigned id)
{
	return static_cast<char*>(outer_original(id)) + 0x10;
}

// A function that jumps within its module to a function hooked already, as
// ReShade's CreateDXGIFactory jumps to its CreateDXGIFactory1 when ReShade is
// loaded as dxgi.dll. Before the hooks are applied, its hook is refused and it
// uses the other function's hook, so a call through it runs that hook once.
static bool hooked_jump_target_shared()
{
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!foreign)
		return false;
	auto tail = reinterpret_cast<void *(__cdecl*)(unsigned)>(GetProcAddress(foreign, "TailDetour"));
	auto detour = reinterpret_cast<void *(__cdecl*)(unsigned)>(GetProcAddress(foreign, "Detour"));
	BYTE saved[5];
	if (!tail || !detour
	    || !write_tail_call(reinterpret_cast<BYTE*>(tail), reinterpret_cast<BYTE*>(detour), saved))
		return false;
	FunctionHook inner_hook = { "Detour", reinterpret_cast<void**>(&inner_original),
		reinterpret_cast<void*>(&inner_replacement) };
	FunctionHook outer_hook = { "TailDetour", reinterpret_cast<void**>(&outer_original),
		reinterpret_cast<void*>(&outer_replacement) };
	bool created, refused, shared, applied;
	{
		HookLockGuard lock;
		created = CreateFunctionHook(&inner_hook, reinterpret_cast<void*>(detour));
		refused = !CreateFunctionHook(&outer_hook, reinterpret_cast<void*>(tail));
		shared = ShareFunctionHook(&outer_hook, &inner_hook, reinterpret_cast<void*>(tail));
		applied = ApplyFunctionHooks();
	}
	bool called = created && refused && shared && applied && tail(1) == reinterpret_cast<void*>(2 + 0x100);
	RemoveFunctionHooks();
	return write_code(reinterpret_cast<BYTE*>(tail), saved, sizeof(saved)) && called;
}

static void *(__cdecl *restored_original)(unsigned);

static void* __cdecl restored_replacement(unsigned id)
{
	return static_cast<char*>(restored_original(id)) + 0x10;
}

static thread_local void *protected_trampoline;
static thread_local DWORD trampoline_protection;
static thread_local unsigned trampoline_faults;

static LONG CALLBACK restore_trampoline_protection(EXCEPTION_POINTERS *exception)
{
	const EXCEPTION_RECORD *record = exception->ExceptionRecord;
	if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2
	    || record->ExceptionInformation[1] != reinterpret_cast<ULONG_PTR>(protected_trampoline))
		return EXCEPTION_CONTINUE_SEARCH;
	// Recover on the second write fault so a swallowed exception cannot hang the test.
	if (record->ExceptionInformation[0] == EXCEPTION_WRITE_FAULT && ++trampoline_faults == 1)
		return EXCEPTION_CONTINUE_SEARCH;
	DWORD ignored;
	if (VirtualProtect(protected_trampoline, 1, trampoline_protection, &ignored))
		protected_trampoline = nullptr;
	return EXCEPTION_CONTINUE_SEARCH;
}

static bool trampoline_write_fault_reaches_seh(volatile BYTE *trampoline)
{
	__try {
		*trampoline = *trampoline;
	} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
		return true;
	}
	return false;
}

static bool trampoline_faults_handled(decltype(restored_original) trampoline)
{
	void *handler = AddVectoredExceptionHandler(1, restore_trampoline_protection);
	if (!handler)
		return false;
	protected_trampoline = reinterpret_cast<void*>(trampoline);
	// Deliver the same execute fault as a patch on another hook sharing this page.
	bool protected_page = VirtualProtect(protected_trampoline, 1, PAGE_READWRITE, &trampoline_protection);
	bool called = protected_page && trampoline(1) == reinterpret_cast<void*>(2) && !protected_trampoline;
	if (called) {
		protected_trampoline = reinterpret_cast<void*>(trampoline);
		trampoline_faults = 0;
		protected_page = VirtualProtect(protected_trampoline, 1, PAGE_EXECUTE_READ, &trampoline_protection);
	}
	bool write_fault_reached_seh = called && protected_page
		&& trampoline_write_fault_reaches_seh(reinterpret_cast<BYTE*>(trampoline));
	if (protected_page && protected_trampoline) {
		DWORD ignored;
		VirtualProtect(protected_trampoline, 1, trampoline_protection, &ignored);
	}
	RemoveVectoredExceptionHandler(handler);
	protected_trampoline = nullptr;
	printf("%s: a trampoline execute fault resumes the original call after a hook is reenabled\n",
		called ? "PASS" : "FAIL");
	printf("%s: a write fault on a trampoline page reaches the application's exception handler\n",
		write_fault_reached_seh ? "PASS" : "FAIL");
	return called && write_fault_reached_seh;
}

// Something that restores the code a hook changed takes the hook out of the
// calls, as happens to the Vulkan loader's exports, until it is enabled again
static bool restored_hook_reenabled(bool check_trampoline_faults)
{
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!foreign)
		return false;
	auto detour = reinterpret_cast<void *(__cdecl*)(unsigned)>(GetProcAddress(foreign, "Detour"));
	void *target = reinterpret_cast<void*>(detour);
	FunctionHook hook = { "Detour", reinterpret_cast<void**>(&restored_original),
		reinterpret_cast<void*>(&restored_replacement) };
	BYTE code[16];
	if (!detour)
		return false;
	memcpy(code, target, sizeof(code));
	if (!InstallFunctionHook(&hook, target)) {
		RemoveFunctionHooks();
		return false;
	}
	auto trampoline = restored_original;
	bool hooked = detour(1) == reinterpret_cast<void*>(2 + 0x10);
	bool undone = write_code(target, code, sizeof(code)) && detour(1) == reinterpret_cast<void*>(2);
	bool reenabled;
	{
		HookLockGuard lock;
		reenabled = ReenableFunctionHook(&hook) == HookRefresh::Restored;
	}
	bool called = reenabled && restored_original == trampoline && detour(1) == reinterpret_cast<void*>(2 + 0x10)
		&& (!check_trampoline_faults || trampoline_faults_handled(trampoline));
	RemoveFunctionHooks();
	return hooked && undone && called && detour(1) == reinterpret_cast<void*>(2);
}

// A function whose code ends a readable page is refused before the bytes the
// hook keeps are read past it
static bool page_end_refused()
{
	SYSTEM_INFO system;
	GetSystemInfo(&system);
	BYTE *pages = static_cast<BYTE*>(VirtualAlloc(nullptr, 2 * system.dwPageSize, MEM_COMMIT | MEM_RESERVE,
		PAGE_EXECUTE_READWRITE));
	DWORD protection;
	if (!pages)
		return false;
	if (!VirtualProtect(pages + system.dwPageSize, system.dwPageSize, PAGE_NOACCESS, &protection)) {
		VirtualFree(pages, 0, MEM_RELEASE);
		return false;
	}
	// Four NOPs followed by a mov eax, imm32 whose last byte is on the next page.
	const BYTE function[] = { 0x90, 0x90, 0x90, 0x90, 0xB8, 0, 0, 0 };
	BYTE *code = pages + system.dwPageSize - sizeof(function);
	memcpy(code, function, sizeof(function));
	void *unused = nullptr;
	FunctionHook hook = { "page end", &unused, reinterpret_cast<void*>(&owner_replacement) };
	bool refused;
	{
		HookLockGuard lock;
		refused = !CreateFunctionHook(&hook, code);
	}
	RemoveFunctionHooks();
	VirtualFree(pages, 0, MEM_RELEASE);
	return refused && !hook.inline_hook && !unused;
}

// Another program's hook is a jump at the start of the function, which it
// writes again after ours was put there, as RTSS does. Changes hook_owner.dll's
// code, so it goes last.
static bool foreign_hook_kept()
{
	HMODULE owner = LoadLibraryW(L"hook_owner.dll");
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!owner || !foreign)
		return false;
	auto query = reinterpret_cast<void *(__cdecl*)(unsigned)>(GetProcAddress(owner, "nvapi_QueryInterface"));
	void *detour = reinterpret_cast<void*>(GetProcAddress(foreign, "Detour"));
	FunctionHook hook = { "nvapi_QueryInterface", reinterpret_cast<void**>(&foreign_original),
		reinterpret_cast<void*>(&chained_query) };
	if (!query || !detour || !write_jump(query, detour))
		return false;
	bool chained = InstallFunctionHook(&hook, query) && write_jump(query, detour)
		&& query(1) == reinterpret_cast<void*>(2 + 0x1000);
	RemoveFunctionHooks();
	return chained && query(1) == reinterpret_cast<void*>(2);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "trampoline-fault"))
		return restored_hook_reenabled(true) ? 0 : 1;
	bool inspection = inspection_unloads();
	bool forwarders = forwarders_keep_owner();
	bool duplicate = duplicate_refused();
	bool isolated = enable_failure_isolated();
	bool tail_call = foreign_tail_call_kept_apart();
	bool shared = shared_site_uses_one_hook();
	bool jump_target = hooked_jump_target_shared();
	bool restored = restored_hook_reenabled(false);
	bool page_end = page_end_refused();
	bool foreign = foreign_hook_kept();
	printf("%s: inspection-only D3D11 unloads after wrapper detach\n", inspection ? "PASS" : "FAIL");
	printf("%s: a forwarded export uses an already-loaded owner and keeps it loaded\n", forwarders ? "PASS" : "FAIL");
	printf("%s: a hook stays disabled until applied, refuses a duplicate, and restores the original on removal\n", duplicate ? "PASS" : "FAIL");
	printf("%s: a failed hook leaves other hooks in its batch and later installs working\n", isolated ? "PASS" : "FAIL");
	printf("%s: hooks on another program's hook function stop before its tail call and keep the code they replace\n", tail_call ? "PASS" : "FAIL");
	printf("%s: two exports leading to one function share its hook\n", shared ? "PASS" : "FAIL");
	printf("%s: a function jumping within its module to a hooked function shares its hook\n", jump_target ? "PASS" : "FAIL");
	printf("%s: a hook whose code was restored is back in the calls once enabled again\n", restored ? "PASS" : "FAIL");
	printf("%s: a function ending a readable page is refused\n", page_end ? "PASS" : "FAIL");
	printf("%s: a hook stays in the calls after another program writes its jump again\n", foreign ? "PASS" : "FAIL");
	return inspection && forwarders && duplicate && isolated && tail_call && shared && jump_target && restored && page_end && foreign ? 0 : 1;
}
