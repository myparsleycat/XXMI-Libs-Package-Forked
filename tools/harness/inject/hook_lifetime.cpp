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

static bool write_jump(void *at, void *to)
{
	BYTE jump[14] = { 0xFF, 0x25 };
	DWORD protection;

	memcpy(jump + 6, &to, sizeof(to));
	if (!VirtualProtect(at, sizeof(jump), PAGE_EXECUTE_READWRITE, &protection))
		return false;
	memcpy(at, jump, sizeof(jump));
	VirtualProtect(at, sizeof(jump), protection, &protection);
	FlushInstructionCache(GetCurrentProcess(), at, sizeof(jump));
	return true;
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
	bool foreign = foreign_hook_kept();
	printf("%s: inspection-only D3D11 unloads after wrapper detach\n", inspection ? "PASS" : "FAIL");
	printf("%s: a forwarded export uses an already-loaded owner and keeps it loaded\n", forwarders ? "PASS" : "FAIL");
	printf("%s: rejecting a duplicate leaves MinHook uninitialized after owner removal\n", duplicate ? "PASS" : "FAIL");
	printf("%s: a hook stays in the calls after another program writes its jump again\n", foreign ? "PASS" : "FAIL");
	return inspection && forwarders && duplicate && foreign ? 0 : 1;
}
