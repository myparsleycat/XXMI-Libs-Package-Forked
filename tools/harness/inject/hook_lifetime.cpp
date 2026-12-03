#include <windows.h>
#include <cstdio>
#include <MinHook.h>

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

static void* __cdecl replacement_query(unsigned) { return nullptr; }

static bool duplicate_releases_backend()
{
	HMODULE owner = LoadLibraryW(L"hook_owner.dll");
	if (!owner)
		return false;
	void *target = reinterpret_cast<void*>(GetProcAddress(owner, "nvapi_QueryInterface"));
	void *original = nullptr, *other_original = nullptr;
	FunctionHook first = { "owner", &original, reinterpret_cast<void*>(&replacement_query) };
	FunctionHook duplicate = { "duplicate", &other_original, first.replacement };
	bool rejected;
	{
		HookLockGuard lock;
		if (!CreateFunctionHook(&first, target))
			return false;
		rejected = !CreateFunctionHook(&duplicate, target);
	}
	RemoveFunctionHooks();
	bool released = MH_ApplyQueued() == MH_ERROR_NOT_INITIALIZED;
	FreeLibrary(owner);
	return rejected && released;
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

static bool write_jump(void *at, void *to)
{
	BYTE jump[14] = { 0xFF, 0x25 };

	memcpy(jump + 6, &to, sizeof(to));
	return write_code(at, jump, sizeof(jump));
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
// Changes foreign_hook.dll's TailDetour.
static bool foreign_tail_call_kept_apart()
{
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!foreign)
		return false;
	BYTE *tail = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "TailDetour"));
	BYTE *detour = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "Detour"));
	BYTE *exports = static_cast<BYTE*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (!tail || !detour || !exports)
		return false;
	BYTE tail_call[5] = { 0xE9 };
	INT32 offset = static_cast<INT32>(detour - (tail + sizeof(tail_call)));
	memcpy(tail_call + 1, &offset, sizeof(offset));
	auto first = reinterpret_cast<void *(__cdecl*)(unsigned)>(exports);
	auto second = reinterpret_cast<void *(__cdecl*)(unsigned)>(exports + 32);
	FunctionHook tail_hook = { "first", reinterpret_cast<void**>(&tail_original),
		reinterpret_cast<void*>(&tail_replacement) };
	FunctionHook detour_hook = { "second", reinterpret_cast<void**>(&detour_original),
		reinterpret_cast<void*>(&detour_replacement) };
	if (!write_code(tail, tail_call, sizeof(tail_call)) || !write_jump(exports, tail)
	    || !write_jump(exports + 32, detour))
		return false;
	bool hooked = InstallFunctionHook(&tail_hook, exports) && InstallFunctionHook(&detour_hook, exports + 32);
	bool called = hooked && first(1) == reinterpret_cast<void*>(2 + 0x100 + 0x10)
		&& second(1) == reinterpret_cast<void*>(2 + 0x100);
	RemoveFunctionHooks();
	VirtualFree(exports, 0, MEM_RELEASE);
	return called;
}

static void *(__cdecl *shared_original)(unsigned);
static void *(__cdecl *sharing_original)(unsigned);

static void* __cdecl shared_replacement(unsigned id)
{
	return static_cast<char*>(shared_original(id)) + 0x100;
}

// Two exports whose jumps lead to one function, as DllMain allows for the DXGI
// factories: the second export uses the first one's hook, and an export whose
// jumps lead elsewhere is refused. Runs after foreign_tail_call_kept_apart,
// which leaves TailDetour jumping to Detour.
static bool shared_site_uses_one_hook()
{
	HMODULE foreign = LoadLibraryW(L"foreign_hook.dll");
	if (!foreign)
		return false;
	BYTE *tail = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "TailDetour"));
	BYTE *detour = reinterpret_cast<BYTE*>(GetProcAddress(foreign, "Detour"));
	BYTE *exports = static_cast<BYTE*>(VirtualAlloc(nullptr, 96, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (!tail || !detour || !exports || !write_jump(exports, detour) || !write_jump(exports + 32, detour)
	    || !write_jump(exports + 64, tail))
		return false;
	auto second = reinterpret_cast<void *(__cdecl*)(unsigned)>(exports + 32);
	FunctionHook first_hook = { "first", reinterpret_cast<void**>(&shared_original),
		reinterpret_cast<void*>(&shared_replacement) };
	FunctionHook second_hook = { "second", reinterpret_cast<void**>(&sharing_original), nullptr };
	bool created, duplicate, elsewhere, shared, applied;
	{
		HookLockGuard lock;
		created = CreateFunctionHook(&first_hook, exports);
		duplicate = !CreateFunctionHook(&second_hook, exports + 32);
		elsewhere = !ShareFunctionHook(&second_hook, &first_hook, exports + 64);
		shared = ShareFunctionHook(&second_hook, &first_hook, exports + 32);
		applied = ApplyFunctionHooks();
	}
	bool called = created && duplicate && elsewhere && shared && applied && sharing_original == shared_original
		&& second(1) == reinterpret_cast<void*>(2 + 0x100);
	RemoveFunctionHooks();
	VirtualFree(exports, 0, MEM_RELEASE);
	return called;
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
	if (!query || !detour || !write_jump(query, detour) || !InstallFunctionHook(&hook, query)
	    || !write_jump(query, detour))
		return false;
	bool chained = query(1) == reinterpret_cast<void*>(2 + 0x1000);
	RemoveFunctionHooks();
	return chained && query(1) == reinterpret_cast<void*>(2);
}

int main()
{
	bool inspection = inspection_unloads();
	bool forwarders = forwarders_keep_owner();
	bool duplicate = duplicate_releases_backend();
	bool tail_call = foreign_tail_call_kept_apart();
	bool shared = shared_site_uses_one_hook();
	bool foreign = foreign_hook_kept();
	printf("%s: inspection-only D3D11 unloads after wrapper detach\n", inspection ? "PASS" : "FAIL");
	printf("%s: a forwarded export uses an already-loaded owner and keeps it loaded\n", forwarders ? "PASS" : "FAIL");
	printf("%s: rejecting a duplicate leaves MinHook uninitialized after owner removal\n", duplicate ? "PASS" : "FAIL");
	printf("%s: hooks on another program's hook function stop before its tail call\n", tail_call ? "PASS" : "FAIL");
	printf("%s: two exports leading to one function share its hook\n", shared ? "PASS" : "FAIL");
	printf("%s: a hook stays in the calls after another program writes its jump again\n", foreign ? "PASS" : "FAIL");
	return inspection && forwarders && duplicate && tail_call && shared && foreign ? 0 : 1;
}
