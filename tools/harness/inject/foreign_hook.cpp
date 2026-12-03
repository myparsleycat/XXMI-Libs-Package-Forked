// foreign_hook.dll for hook_lifetime.exe: the code another program's hook
// jumps to.

#include <windows.h>

static volatile LONG calls;

extern "C" __declspec(dllexport) void *__cdecl Detour(unsigned id)
{
	InterlockedIncrement(&calls);
	return (void *)(UINT_PTR)(id + 1);
}

// hook_lifetime.exe writes a jump to Detour at its start.
extern "C" __declspec(dllexport) void *__cdecl TailDetour(unsigned id)
{
	InterlockedAdd(&calls, 2);
	return (void *)(UINT_PTR)(id * 3 + 7);
}
