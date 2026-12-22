#include "WindowInput.h"

#include <atomic>
#include <mutex>
#include <windowsx.h>
#include "desktop/DesktopOverlay.h"
#include "log.h"
#include "cursor.h"

using namespace DesktopProtocol;

namespace {

// The window procedure the subclass forwards to, set on every install and
// never removed, so that a message already inside input_proc while the
// subclass is removed still reaches the game
const wchar_t PROP_ORIGINAL[] = L"NahidaOverlayOriginalProc";
// Present while input_proc is in the window's chain of procedures
const wchar_t PROP_HOOKED[] = L"NahidaOverlayHooked";

std::atomic<HWND> hooked_window;
std::atomic<uint32_t> hook_generation;

std::mutex input_lock;
std::vector<MouseRegion> regions;
const PresentWindow *region_owner;
UINT raw_held;
std::atomic<UINT> held;
bool owns_capture;

constexpr int buttons[] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2 };
constexpr UINT masks[] = { MK_LBUTTON, MK_RBUTTON, MK_MBUTTON, MK_XBUTTON1, MK_XBUTTON2 };

bool inside(HWND hwnd, unsigned index, POINT point, const RECT &client)
{
	if (!region_owner || hooked_window.load() != hwnd || !PtInRect(&client, point))
		return false;
	float x = (float)point.x / client.right;
	float y = (float)point.y / client.bottom;
	for (const auto &region : regions)
		if (buttons[index] == region.button && x >= region.left && x <= region.right
				&& y >= region.top && y <= region.bottom)
			return true;
	return false;
}

void capture_mouse(HWND hwnd)
{
	if (!GetCapture()) {
		SetCapture(hwnd);
		owns_capture = GetCapture() == hwnd;
	}
}

void release_mouse(HWND hwnd)
{
	if (owns_capture && GetCapture() == hwnd)
		ReleaseCapture();
	owns_capture = false;
}

// Legacy and raw streams can arrive in either order, or independently.
bool raw_mouse(HWND hwnd, LPARAM lp)
{
	RAWINPUT raw;
	UINT size = sizeof(raw);
	if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == (UINT)-1
			|| raw.header.dwType != RIM_TYPEMOUSE || !raw.data.mouse.usButtonFlags)
		return false;
	USHORT flags = raw.data.mouse.usButtonFlags;
	DWORD pos = GetMessagePos();
	POINT point = {GET_X_LPARAM(pos), GET_Y_LPARAM(pos)};
	MapWindowPoints(nullptr, hwnd, &point, 1);
	RECT client = {};
	CursorBypass_GetClientRect(hwnd, &client);

	std::lock_guard lock(input_lock);
	USHORT consumed = 0;
	UINT pressed = 0;
	for (unsigned i = 0; i < ARRAYSIZE(buttons); ++i) {
		USHORT down = RI_MOUSE_BUTTON_1_DOWN << (2 * i);
		USHORT up = RI_MOUSE_BUTTON_1_UP << (2 * i);
		if (flags & down) {
			raw_held &= ~masks[i];
			if (inside(hwnd, i, point, client)) {
				pressed |= masks[i];
				consumed |= down;
			}
		}
		if ((flags & up) && ((raw_held | pressed) & masks[i])) {
			raw_held &= ~masks[i];
			pressed &= ~masks[i];
			consumed |= up;
		}
	}
	// Forward a mixed packet intact so the game never loses another button's release.
	if (consumed != flags)
		return false;
	raw_held |= pressed;
	return true;
}

bool mod_input(HWND hwnd, UINT msg, WPARAM &wp, LPARAM lp, LRESULT &result)
{
	if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE)
			|| (msg == WM_ACTIVATEAPP && !wp) || msg == WM_NCDESTROY) {
		{
			std::lock_guard lock(input_lock);
			region_owner = nullptr;
			held = raw_held = 0;
		}
		release_mouse(hwnd);
		return false;
	}
	if (msg == WM_CAPTURECHANGED)
		owns_capture = false;
	if (msg == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT && raw_mouse(hwnd, lp)) {
		result = DefWindowProcW(hwnd, msg, wp, lp);
		return true;
	}
	if (msg < WM_MOUSEFIRST || msg > WM_MOUSELAST)
		return false;

	uint8_t button;
	bool down;
	if (MouseButtonMessage(msg, wp, &button, &down)) {
		unsigned i = button - BUTTON_LEFT;
		UINT mask = masks[i];
		bool consume;
		if (down) {
			RECT client = {};
			CursorBypass_GetClientRect(hwnd, &client);
			std::lock_guard lock(input_lock);
			consume = inside(hwnd, i, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, client);
			if (consume)
				held |= mask;
			else
				held &= ~mask;
		} else {
			consume = (held.fetch_and(~mask) & mask) != 0;
		}
		if (down && consume)
			capture_mouse(hwnd);
		else if (!held.load())
			release_mouse(hwnd);
		if (consume) {
			result = button >= BUTTON_BACK ? TRUE : 0;
			return true;
		}
	}
	wp &= ~WPARAM(held.load());
	return false;
}

LRESULT CALLBACK input_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	WNDPROC original = (WNDPROC)GetPropW(hwnd, PROP_ORIGINAL);
	LRESULT result;
	bool active = hwnd == hooked_window.load();
	if (!active || (!DesktopOverlayInput(hwnd, msg, wp, lp, hook_generation.load(), &result)
			&& !mod_input(hwnd, msg, wp, lp, result)))
		result = original ? CallWindowProcW(original, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);

	// The game or Desktop may release capture at the end of its own drag.
	if (active && (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP)
			&& held.load() && hwnd == hooked_window.load())
		capture_mouse(hwnd);
	return result;
}

} // namespace

bool MouseButtonMessage(UINT msg, WPARAM wp, uint8_t *button, bool *down)
{
	switch (msg) {
	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: *button = BUTTON_LEFT; *down = true; return true;
	case WM_LBUTTONUP: *button = BUTTON_LEFT; *down = false; return true;
	case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: *button = BUTTON_RIGHT; *down = true; return true;
	case WM_RBUTTONUP: *button = BUTTON_RIGHT; *down = false; return true;
	case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: *button = BUTTON_MIDDLE; *down = true; return true;
	case WM_MBUTTONUP: *button = BUTTON_MIDDLE; *down = false; return true;
	case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: case WM_XBUTTONUP:
		*button = GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? BUTTON_BACK : BUTTON_FORWARD;
		*down = msg != WM_XBUTTONUP;
		return true;
	}
	return false;
}

static void try_unhook();

static bool hook_window(HWND window)
{
	if (!window || !IsWindow(window))
		return false;
	HWND previous_window = hooked_window.load();
	if (previous_window == window)
		return true;
	// The cursor, the mouse capture and the held keys are recorded for one
	// window's thread only: the previous window has to give them back first
	if (previous_window) {
		try_unhook();
		if (hooked_window.load()) {
			LogInfo("Window input: window %p still restores its input, capture of %p refused\n",
				previous_window, window);
			return false;
		}
	}
	// Still in the chain from an earlier capture, under a subclass made after
	// ours: installing again would make the chain call itself
	if (!GetPropW(window, PROP_HOOKED)) {
		LONG_PTR current = GetWindowLongPtrW(window, GWLP_WNDPROC);
		if (!current || !SetPropW(window, PROP_ORIGINAL, (HANDLE)current) || !SetPropW(window, PROP_HOOKED, (HANDLE)1)) {
			LogInfo("Window input: cannot subclass window %p: %lu\n", window, GetLastError());
			return false;
		}
		SetLastError(0);
		LONG_PTR previous = SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)input_proc);
		if (!previous && GetLastError()) {
			LogInfo("Window input: cannot subclass window %p: %lu\n", window, GetLastError());
			RemovePropW(window, PROP_HOOKED);
			return false;
		}
		if (previous != current)
			SetPropW(window, PROP_ORIGINAL, (HANDLE)previous);
	}
	// Before hooked_window, which the window's thread reads first
	hook_generation++;
	hooked_window = window;
	return true;
}

std::unique_lock<std::mutex> HookDesktopInputWindow(HWND window)
{
	std::unique_lock lock(input_lock);
	if (!hook_window(window))
		return {};
	return lock;
}

static void unhook_window()
{
	HWND hwnd = hooked_window.load();
	hooked_window = NULL;
	DesktopOverlayWindowDetached();
	if (!hwnd || !IsWindow(hwnd))
		return;
	// Under a subclass made after ours, input_proc stays in the chain and
	// passes everything on
	if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) != (LONG_PTR)input_proc)
		return;
	if (SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)GetPropW(hwnd, PROP_ORIGINAL)))
		RemovePropW(hwnd, PROP_HOOKED);
}

HWND InputWindow()
{
	return hooked_window.load();
}

static void try_unhook()
{
	HWND hwnd = hooked_window.load();
	if (!hwnd)
		return;
	if (IsWindow(hwnd)) {
		if (DesktopOverlayNeedsWindow() || region_owner || held.load() || raw_held)
			return;
	} else {
		held = raw_held = 0;
		region_owner = nullptr;
	}
	unhook_window();
}

void TryUnhookInputWindow()
{
	std::lock_guard lock(input_lock);
	try_unhook();
}

void ClearMouseRegions()
{
	std::lock_guard lock(input_lock);
	region_owner = nullptr;
	try_unhook();
}

void PresentWindow::clear() const
{
	if (!InputWindow())
		return;
	std::lock_guard lock(input_lock);
	if (region_owner == this)
		region_owner = nullptr;
	try_unhook();
}

void PresentWindow::publish(std::vector<MouseRegion> &next) const
{
	if (next.empty() || !hwnd) {
		clear();
		return;
	}
	std::lock_guard lock(input_lock);
	if (hwnd != InputWindow()) {
		region_owner = nullptr;
		if (!hook_window(hwnd))
			return;
	}
	regions.swap(next);
	region_owner = this;
}
