#pragma once

#include <windows.h>
#include <cstdio>

// wheel.ini captures a click only for the expected delta and running total.
// Queue the next delta before any extra presents of this game frame.
static bool check_wheel(HWND window, unsigned frame)
{
	if (frame < 1 || frame > 4)
		return true;
	RECT client;
	GetClientRect(window, &client);
	POINT point = { client.right * (2 * (LONG)frame - 1) / 8, client.bottom / 2 };
	LPARAM pos = MAKELPARAM(point.x, point.y);
	// Vulkan can return before the driver's DXGI thread publishes this frame.
	ULONGLONG deadline = GetTickCount64() + 2000;
	for (;;) {
		SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, pos);
		bool captured = GetCapture() == window;
		SendMessageW(window, WM_LBUTTONUP, 0, pos);
		if (captured)
			break;
		if (GetTickCount64() >= deadline) {
			printf("wheel: incorrect delta or total at step %u\n", frame - 1);
			return false;
		}
		Sleep(1);
	}
	if (frame == 4)
		printf("wheel: 1, 0.5, 0 steps, total 1.5\n");
	if (frame <= 2) {
		ClientToScreen(window, &point);
		SendMessageW(window, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA / frame), MAKELPARAM(point.x, point.y));
	}
	return true;
}
