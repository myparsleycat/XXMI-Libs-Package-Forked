#pragma once

#include <windows.h>
#include <stdio.h>

// A frame that never ends (a mod's lists calling each other without end, for
// one) must not hang whatever script runs the harness. The frame loop adds
// one to frames_done at the end of every frame; start_frame_watchdog() ends
// the process with exit code 3 when that has not happened for two minutes.
// While *waiting is not 0 (Lockstep::waiting: a wait for the other members
// of a lockstep ring, which watch each other) the time is not counted.
static volatile LONG frames_done;

static DWORD WINAPI frame_watchdog(void *waiting_flag)
{
	const volatile LONG *waiting = (const volatile LONG*)waiting_flag;
	LONG seen = -1;
	int quiet = 0;
	for (;;) {
		Sleep(1000);
		LONG now = frames_done;
		quiet = now == seen && !(waiting && *waiting) ? quiet + 1 : 0;
		seen = now;
		if (quiet >= 120) {
			printf("STUCK: frame %ld did not end in two minutes\n", now);
			TerminateProcess(GetCurrentProcess(), 3);
		}
	}
}

static void start_frame_watchdog(const volatile LONG *waiting)
{
	CreateThread(NULL, 0, frame_watchdog, (void*)waiting, 0, NULL);
}
