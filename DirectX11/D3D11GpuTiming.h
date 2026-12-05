#pragma once

#include <d3d11.h>

// Spike log, D3D11: GPU time of the frame actions before Present, from
// timestamp queries around them, read without waiting a few frames later.
// Called from Present only.
class D3D11FrameActionsGpuTiming {
	ID3D11DeviceContext *context;
	bool timed;
public:
	D3D11FrameActionsGpuTiming(ID3D11Device *device, ID3D11DeviceContext *context);
	~D3D11FrameActionsGpuTiming();
};
