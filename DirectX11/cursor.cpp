#include "cursor.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <vector>

#include "log.h"
#include "globals.h"
#include "HookSupport.h"

#pragma region State

static std::atomic<bool> set_cursor_hooked{ false };

static std::atomic<HCURSOR> current_cursor{ nullptr };
static std::atomic<HCURSOR> invisible_cursor{ nullptr };

static decltype(&::DefWindowProcA) trampoline_DefWindowProcA = ::DefWindowProcA;
static decltype(&::DefWindowProcW) trampoline_DefWindowProcW = ::DefWindowProcW;

static decltype(&::SetCursor) trampoline_SetCursor = ::SetCursor;
static decltype(&::GetCursor) trampoline_GetCursor = ::GetCursor;
static decltype(&::GetCursorInfo) trampoline_GetCursorInfo = ::GetCursorInfo;
static decltype(&::SetCursorPos) trampoline_SetCursorPos = ::SetCursorPos;
static decltype(&::GetCursorPos) trampoline_GetCursorPos = ::GetCursorPos;
static decltype(&::ScreenToClient) trampoline_ScreenToClient = ::ScreenToClient;
static decltype(&::GetClientRect) trampoline_GetClientRect = ::GetClientRect;

#pragma endregion

#pragma region Cursor

// Create a fully transparent cursor using the system cursor dimensions.
static HCURSOR InvisibleCursor()
{
	const int width = GetSystemMetrics(SM_CXCURSOR);
	const int height = GetSystemMetrics(SM_CYCURSOR);
	if (width <= 0 || height <= 0)
		return nullptr;

	const size_t pitch = ((width + 31) / 32) * 4;
	const size_t size = pitch * height;
	std::vector<BYTE> andMask(size, 0xFF);
	std::vector<BYTE> xorMask(size, 0x00);
	return CreateCursor(GetModuleHandleW(nullptr), 0, 0, width, height, andMask.data(), xorMask.data());
}

#pragma endregion

#pragma region Coordinate Helpers

static bool GetUpscalingClientRect(RECT* lpRect)
{
	return G->SCREEN_UPSCALING > 0 && lpRect
		&& trampoline_GetClientRect && trampoline_GetClientRect(G->hWnd, lpRect)
		&& lpRect->right && lpRect->bottom;
}

static LONG ScaleCoordinate(LONG value, LONG numerator, LONG denominator)
{
	return static_cast<LONG>(static_cast<long long>(value) * numerator / denominator);
}

#pragma endregion

#pragma region Cursor Hooks

// Track the cursor selected by the game, but keep the hardware cursor invisible.
static HCURSOR WINAPI Hooked_SetCursor(
	_In_opt_ HCURSOR hCursor)
{
	current_cursor.store(hCursor);

	if (G->hide_cursor)
	{
		HCURSOR invisible = invisible_cursor.load();

		if (invisible)
			hCursor = invisible;
	}

	return trampoline_SetCursor(hCursor);
}

static HCURSOR WINAPI Hooked_GetCursor(void)
{
	if (G->hide_cursor)
		return current_cursor.load();
	return trampoline_GetCursor();
}

// Preserve the game's logical cursor in GetCursorInfo while the hardware cursor
// is hidden. The original implementation did this whenever the cursor was showing.
static BOOL WINAPI HideCursor_GetCursorInfo(
	_Inout_ PCURSORINFO pci)
{
	if (!trampoline_GetCursorInfo)
		return FALSE;

	BOOL rc = trampoline_GetCursorInfo(pci);

	if (rc && pci && (pci->flags & CURSOR_SHOWING))
		pci->hCursor = current_cursor.load();

	return rc;
}

static BOOL WINAPI Hooked_GetCursorInfo(
	_Inout_ PCURSORINFO pci)
{
	BOOL rc = HideCursor_GetCursorInfo(pci);
	RECT client;

	if (rc && GetUpscalingClientRect(&client))
	{
		pci->ptScreenPos.x = ScaleCoordinate(pci->ptScreenPos.x, G->GAME_INTERNAL_WIDTH, client.right);
		pci->ptScreenPos.y = ScaleCoordinate(pci->ptScreenPos.y, G->GAME_INTERNAL_HEIGHT, client.bottom);
	}

	return rc;
}

BOOL WINAPI CursorUpscalingBypass_GetCursorInfo(
	_Inout_ PCURSORINFO pci)
{
	if (G->cursor_upscaling_bypass)
	{
		// Bypass coordinate upscaling, but preserve cursor-hiding behavior.
		return HideCursor_GetCursorInfo(pci);
	}
	return ::GetCursorInfo(pci);
}

static BOOL WINAPI Hooked_ScreenToClient(_In_ HWND hWnd, LPPOINT lpPoint)
{
	BOOL rc;
	RECT client;
	bool translate = lpPoint
		&& GetUpscalingClientRect(&client)
		&& G->GAME_INTERNAL_WIDTH && G->GAME_INTERNAL_HEIGHT;

	if (translate)
	{
		// Convert fake game coordinates back to the actual client coordinates.
		lpPoint->x = ScaleCoordinate(lpPoint->x, client.right, G->GAME_INTERNAL_WIDTH);
		lpPoint->y = ScaleCoordinate(lpPoint->y, client.bottom, G->GAME_INTERNAL_HEIGHT);
	}

	rc = trampoline_ScreenToClient(hWnd, lpPoint);

	if (translate)
	{
		// Convert the rc back to the game's internal resolution.
		lpPoint->x = ScaleCoordinate(lpPoint->x, G->GAME_INTERNAL_WIDTH, client.right);
		lpPoint->y = ScaleCoordinate(lpPoint->y, G->GAME_INTERNAL_HEIGHT, client.bottom);
	}

	return rc;
}

BOOL WINAPI CursorUpscalingBypass_ScreenToClient(_In_ HWND hWnd, LPPOINT lpPoint)
{
	if (G->cursor_upscaling_bypass)
		return trampoline_ScreenToClient(hWnd, lpPoint);
	return ::ScreenToClient(hWnd, lpPoint);
}

static BOOL WINAPI Hooked_GetClientRect(_In_ HWND hWnd, _Out_ LPRECT lpRect)
{
	BOOL rc = trampoline_GetClientRect(hWnd, lpRect);

	if (G->upscaling_hooks_armed && rc && G->SCREEN_UPSCALING > 0 && lpRect)
	{
		lpRect->right = G->GAME_INTERNAL_WIDTH;
		lpRect->bottom = G->GAME_INTERNAL_HEIGHT;
	}

	return rc;
}

// Mouse messages use actual client pixels even when the game sees an upscaled rectangle.
BOOL CursorBypass_GetClientRect(HWND window, LPRECT rect)
{
	return trampoline_GetClientRect(window, rect);
}

BOOL WINAPI CursorUpscalingBypass_GetClientRect(_In_ HWND hWnd, _Out_ LPRECT lpRect)
{
	if (G->cursor_upscaling_bypass)
		return trampoline_GetClientRect(hWnd, lpRect);
	return ::GetClientRect(hWnd, lpRect);
}

static BOOL WINAPI Hooked_GetCursorPos(_Out_ LPPOINT lpPoint)
{
	BOOL res = trampoline_GetCursorPos(lpPoint);
	RECT client;

	if (lpPoint && res && GetUpscalingClientRect(&client))
	{
		// Convert screen coordinates to the game's internal resolution.
		lpPoint->x = ScaleCoordinate(lpPoint->x, G->GAME_INTERNAL_WIDTH, client.right);
		lpPoint->y = ScaleCoordinate(lpPoint->y, G->GAME_INTERNAL_HEIGHT, client.bottom);
	}

	return res;
}

static BOOL WINAPI Hooked_SetCursorPos(_In_ int X, _In_ int Y)
{
	RECT client;

	if (GetUpscalingClientRect(&client) && G->GAME_INTERNAL_WIDTH && G->GAME_INTERNAL_HEIGHT)
	{
		// Convert the game's internal coordinates to screen coordinates.
		const int new_x = ScaleCoordinate(X, client.right, G->GAME_INTERNAL_WIDTH);
		const int new_y = ScaleCoordinate(Y, client.bottom, G->GAME_INTERNAL_HEIGHT);
		return trampoline_SetCursorPos(new_x, new_y);
	}

	return trampoline_SetCursorPos(X, Y);
}

#pragma endregion

#pragma region DefWindowProc Hooks

// DefWindowProc can bypass our SetCursor hook when processing WM_SETCURSOR.
// Emulate its client-area handling so the cursor is tracked by Hooked_SetCursor.
//
// Parent windows are given the opportunity to handle the message first.
// For non-client areas, defer to the original DefWindowProc implementation.
template <typename Fn>
static LRESULT Hooked_DefWindowProc(
	_In_ HWND   hWnd,
	_In_ UINT   Msg,
	_In_ WPARAM wParam,
	_In_ LPARAM lParam,
	Fn trampoline_DefWindowProc)
{
	if (Msg == WM_SETCURSOR) {
		// XXX: Should we use GetParent or GetAncestor? GetParent can
		// return an "owner" window, while GetAncestor only returns
		// parents... Not sure which the official DefWindowProc uses,
		// but I suspect the answer is GetAncestor, so go with that:
		HWND parent = GetAncestor(hWnd, GA_PARENT);

		if (parent) {
			// Pass the message to the parent window, just like the
			// real DefWindowProc does. This may call back in here
			// if the parent also doesn't handle this message, and
			// we stop processing if the parent handled it.
			LRESULT ret = SendMessage(parent, Msg, wParam, lParam);
			if (ret)
				return ret;
		}

		if (LOWORD(lParam) == HTCLIENT)
		{
			HCURSOR cursor = reinterpret_cast<HCURSOR>(GetClassLongPtr(hWnd, GCLP_HCURSOR));

			if (cursor)
				::SetCursor(cursor);

			// Allow child windows to set their own class cursor.
			return FALSE;
		}

		// Let the original implementation handle non-client areas and edge cases.
	}

	return trampoline_DefWindowProc(hWnd, Msg, wParam, lParam);
}

static LRESULT WINAPI Hooked_DefWindowProcA(_In_ HWND hWnd, _In_ UINT Msg, _In_ WPARAM wParam, _In_ LPARAM lParam)
{
	return Hooked_DefWindowProc(hWnd, Msg, wParam, lParam, trampoline_DefWindowProcA);
}

static LRESULT WINAPI Hooked_DefWindowProcW(_In_ HWND hWnd, _In_ UINT Msg, _In_ WPARAM wParam, _In_ LPARAM lParam)
{
	return Hooked_DefWindowProc(hWnd, Msg, wParam, lParam, trampoline_DefWindowProcW);
}

#pragma endregion

#pragma region Hooks Installation

void InstallMouseHooks(bool hide)
{
	static FunctionHook hooks[] = {
		{ "SetCursor", (void**)&trampoline_SetCursor, (void*)Hooked_SetCursor },
		{ "GetCursor", (void**)&trampoline_GetCursor, (void*)Hooked_GetCursor },
		{ "GetCursorInfo", (void**)&trampoline_GetCursorInfo, (void*)Hooked_GetCursorInfo },
		{ "DefWindowProcA", (void**)&trampoline_DefWindowProcA, (void*)Hooked_DefWindowProcA },
		{ "DefWindowProcW", (void**)&trampoline_DefWindowProcW, (void*)Hooked_DefWindowProcW },
		{ "SetCursorPos", (void**)&trampoline_SetCursorPos, (void*)Hooked_SetCursorPos },
		{ "GetCursorPos", (void**)&trampoline_GetCursorPos, (void*)Hooked_GetCursorPos },
		{ "ScreenToClient", (void**)&trampoline_ScreenToClient, (void*)Hooked_ScreenToClient },
		{ "GetClientRect", (void**)&trampoline_GetClientRect, (void*)Hooked_GetClientRect },
	};
	static std::atomic<bool> installed;
	if (installed)
		return;

	HMODULE user32 = GetModuleHandleW(L"user32.dll");
	void *targets[ARRAYSIZE(hooks)] = {};
	if (user32) {
		for (size_t i = 0; i < ARRAYSIZE(hooks); i++)
			targets[i] = (void*)GetProcAddress(user32, hooks[i].name);
	}
	HCURSOR invisible = nullptr, cursor = nullptr;
	if (!invisible_cursor.load()) {
		invisible = InvisibleCursor();
		if (!invisible) {
			LogInfo("Failed to create invisible cursor\n");
			return;
		}
		cursor = ::GetCursor();
	}

	decltype(&::SetCursor) set_invisible = nullptr;
	{
		HookLockGuard lock;
		if (!installed) {
			if (invisible && !invisible_cursor.load()) {
				current_cursor.store(cursor);
				invisible_cursor.store(invisible);
				invisible = nullptr;
				if (hide)
					set_invisible = ::SetCursor;
			}
			for (size_t i = 0; i < ARRAYSIZE(hooks); i++) {
				if (!hooks[i].inline_hook)
					CreateFunctionHook(&hooks[i], targets[i]);
			}
			ApplyFunctionHooks();
			set_cursor_hooked.store(hooks[0].enabled);
			if (set_invisible && hooks[0].enabled)
				set_invisible = trampoline_SetCursor;
			installed = std::ranges::all_of(hooks, &FunctionHook::enabled);
			LogInfo("Cursor: hook installation %s (hide_cursor=%d)\n",
				installed ? "successful" : "incomplete", hide ? 1 : 0);
		}
	}
	if (invisible)
		DestroyCursor(invisible);
	if (set_invisible)
		set_invisible(invisible_cursor.load());
}

#pragma endregion

HCURSOR CursorBypass_SetCursor(HCURSOR cursor)
{
	return trampoline_SetCursor(cursor);
}

BOOL CursorBypass_GetCursorInfo(PCURSORINFO pci)
{
	return trampoline_GetCursorInfo(pci);
}

bool CursorIsHidden(HCURSOR cursor)
{
	HCURSOR invisible = invisible_cursor.load();
	return !cursor || (invisible && cursor == invisible);
}

bool CursorRestoreGame()
{
	if (!set_cursor_hooked)
		return false;
	Hooked_SetCursor(current_cursor.load());
	return true;
}
