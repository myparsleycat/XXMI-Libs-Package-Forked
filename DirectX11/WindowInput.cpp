#include "WindowInput.h"

#include <atomic>
#include <mutex>
#include <unordered_map>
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

std::atomic<HWND> desktop_window;
std::atomic<uint32_t> hook_generation;

struct WindowInput {
	std::vector<MouseRegion> regions;
	const PresentWindow *owner = nullptr;
	UINT raw_held = 0;
	UINT held = 0;

	bool inside(unsigned index, POINT point, const RECT &client) const;
};

std::mutex input_lock;
std::unordered_map<HWND, WindowInput> windows;
// SetCapture and GetCapture operate on the calling thread.
thread_local HWND mod_capture;

constexpr int buttons[] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2 };
constexpr UINT masks[] = { MK_LBUTTON, MK_RBUTTON, MK_MBUTTON, MK_XBUTTON1, MK_XBUTTON2 };

bool WindowInput::inside(unsigned index, POINT point, const RECT &client) const
{
	if (!owner || !PtInRect(&client, point))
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
		if (GetCapture() == hwnd)
			mod_capture = hwnd;
	}
}

void release_mouse(HWND hwnd)
{
	if (mod_capture == hwnd) {
		mod_capture = nullptr;
		if (GetCapture() == hwnd)
			ReleaseCapture();
	}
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
	auto it = windows.find(hwnd);
	if (it == windows.end())
		return false;
	auto &input = it->second;
	USHORT consumed = 0;
	UINT pressed = 0;
	for (unsigned i = 0; i < ARRAYSIZE(buttons); ++i) {
		USHORT down = RI_MOUSE_BUTTON_1_DOWN << (2 * i);
		USHORT up = RI_MOUSE_BUTTON_1_UP << (2 * i);
		if (flags & down) {
			input.raw_held &= ~masks[i];
			if (input.inside(i, point, client)) {
				pressed |= masks[i];
				consumed |= down;
			}
		}
		if ((flags & up) && ((input.raw_held | pressed) & masks[i])) {
			input.raw_held &= ~masks[i];
			pressed &= ~masks[i];
			consumed |= up;
		}
	}
	// Forward a mixed packet intact so the game never loses another button's release.
	if (consumed != flags)
		return false;
	input.raw_held |= pressed;
	return true;
}

bool mod_input(HWND hwnd, UINT msg, WPARAM &wp, LPARAM lp, LRESULT &result)
{
	if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE)
			|| (msg == WM_ACTIVATEAPP && !wp) || msg == WM_NCDESTROY) {
		{
			std::lock_guard lock(input_lock);
			if (msg == WM_NCDESTROY) {
				windows.erase(hwnd);
				if (desktop_window == hwnd) {
					desktop_window = nullptr;
					DesktopOverlayWindowDetached();
				}
			} else if (auto it = windows.find(hwnd); it != windows.end()) {
				it->second.owner = nullptr;
				it->second.held = it->second.raw_held = 0;
			}
		}
		release_mouse(hwnd);
		return false;
	}
	if (msg == WM_CAPTURECHANGED && mod_capture == hwnd)
		mod_capture = nullptr;
	if (msg == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT && raw_mouse(hwnd, lp)) {
		result = DefWindowProcW(hwnd, msg, wp, lp);
		return true;
	}
	if (msg < WM_MOUSEFIRST || msg > WM_MOUSELAST)
		return false;

	uint8_t button;
	bool down;
	bool button_message = MouseButtonMessage(msg, wp, &button, &down);
	RECT client = {};
	if (button_message && down)
		CursorBypass_GetClientRect(hwnd, &client);

	std::unique_lock lock(input_lock);
	auto it = windows.find(hwnd);
	if (it == windows.end())
		return false;
	auto &input = it->second;
	bool consume = false;
	if (button_message) {
		unsigned i = button - BUTTON_LEFT;
		UINT mask = masks[i];
		consume = down ? input.inside(i, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, client)
			: (input.held & mask) != 0;
		if (down && consume)
			input.held |= mask;
		else
			input.held &= ~mask;
	}
	// After losing capture, another window may have received the release.
	if (mod_capture != hwnd)
		input.held &= LOWORD(wp);
	wp &= ~WPARAM(input.held);
	bool finished = !input.held;
	lock.unlock();

	if (consume && down)
		capture_mouse(hwnd);
	else if (finished)
		release_mouse(hwnd);
	if (consume)
		result = button >= BUTTON_BACK ? TRUE : 0;
	return consume;
}

LRESULT CALLBACK input_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	WNDPROC original = (WNDPROC)GetPropW(hwnd, PROP_ORIGINAL);
	LRESULT result;
	WPARAM buttons_down = LOWORD(wp);
	if ((hwnd != desktop_window.load() || !DesktopOverlayInput(hwnd, msg, wp, lp, hook_generation.load(), &result))
			&& !mod_input(hwnd, msg, wp, lp, result))
		result = original ? CallWindowProcW(original, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);

	// The game or Desktop may release capture at the end of its own drag.
	if (msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP) {
		std::unique_lock lock(input_lock);
		auto it = windows.find(hwnd);
		if (it != windows.end() && (it->second.held & buttons_down)) {
			lock.unlock();
			capture_mouse(hwnd);
		}
	}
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

static WindowInput *hook_window(HWND window)
{
	if (auto it = windows.find(window); it != windows.end())
		return &it->second;
	if (!window || !IsWindow(window))
		return nullptr;
	// Still in the chain from an earlier capture, under a subclass made after
	// ours: installing again would make the chain call itself
	if (!GetPropW(window, PROP_HOOKED)) {
		LONG_PTR current = GetWindowLongPtrW(window, GWLP_WNDPROC);
		if (!current || !SetPropW(window, PROP_ORIGINAL, (HANDLE)current) || !SetPropW(window, PROP_HOOKED, (HANDLE)1)) {
			LogInfo("Window input: cannot subclass window %p: %lu\n", window, GetLastError());
			return nullptr;
		}
		SetLastError(0);
		LONG_PTR previous = SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)input_proc);
		if (!previous && GetLastError()) {
			LogInfo("Window input: cannot subclass window %p: %lu\n", window, GetLastError());
			RemovePropW(window, PROP_HOOKED);
			return nullptr;
		}
		if (previous != current)
			SetPropW(window, PROP_ORIGINAL, (HANDLE)previous);
	}
	return &windows.try_emplace(window).first->second;
}

static void try_unhook(HWND hwnd)
{
	auto it = windows.find(hwnd);
	if (it == windows.end())
		return;
	bool valid = IsWindow(hwnd);
	if (hwnd == desktop_window.load()) {
		if (valid && DesktopOverlayNeedsWindow())
			return;
		desktop_window = nullptr;
		DesktopOverlayWindowDetached();
	}
	const auto &input = it->second;
	if (valid && (input.owner || input.held || input.raw_held))
		return;
	windows.erase(it);
	if (!valid)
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
	return desktop_window.load();
}

std::unique_lock<std::mutex> HookDesktopInputWindow(HWND window)
{
	std::unique_lock lock(input_lock);
	HWND previous = desktop_window.load();
	if (previous && previous != window) {
		try_unhook(previous);
		if (desktop_window.load()) {
			LogInfo("Window input: window %p still restores its input, capture of %p refused\n",
				previous, window);
			return {};
		}
	}
	if (!hook_window(window))
		return {};
	if (previous != window) {
		hook_generation++;
		desktop_window = window;
	}
	return lock;
}

void TryUnhookInputWindow()
{
	std::lock_guard lock(input_lock);
	try_unhook(desktop_window.load());
}

void ClearMouseRegions()
{
	std::lock_guard lock(input_lock);
	for (auto it = windows.begin(); it != windows.end();) {
		it->second.owner = nullptr;
		try_unhook((it++)->first);
	}
}

void PresentWindow::clear() const
{
	std::lock_guard lock(input_lock);
	auto it = windows.find(hwnd);
	if (it == windows.end())
		return;
	if (it->second.owner == this)
		it->second.owner = nullptr;
	try_unhook(hwnd);
}

void PresentWindow::publish(std::vector<MouseRegion> &next) const
{
	if (next.empty() || !hwnd) {
		clear();
		return;
	}
	std::lock_guard lock(input_lock);
	if (auto input = hook_window(hwnd)) {
		input->regions.swap(next);
		input->owner = this;
	}
}
