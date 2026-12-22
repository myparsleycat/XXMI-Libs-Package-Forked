#pragma once

#include <windows.h>
#include <cstdint>
#include <vector>

struct MouseRegion {
	int button;
	float left, top, right, bottom;
};

struct PresentWindow {
	HWND hwnd = nullptr;
	void publish(std::vector<MouseRegion> &regions) const;
	void clear() const;
};

void ClearMouseRegions();
