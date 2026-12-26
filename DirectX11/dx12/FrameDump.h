#pragma once

#include "PipelineRegistry.h"

class Dx12GraphicsCommandList;

class FrameCapture;
class CaptureReadback;
std::shared_ptr<CaptureReadback> Dx12ReadLodIndices(Dx12GraphicsCommandList *list, UINT64 address, UINT bytes);
struct DrawCallInfo;
struct Dx12CaptureFence;

struct ID3D11Resource;
struct ShimResource;
bool Dx12ReadPresentImage(ShimResource *image, BYTE *pixels, size_t pitch, size_t size);
void Dx12DumpResource(FrameCapture &session, ID3D11Resource *resource, const std::wstring &name,
		DXGI_FORMAT format, UINT stride, UINT offset);
void Dx12FrameDumpDraw(Dx12GraphicsCommandList *list, const Dx12PipelineInfo *pipeline, DrawCallInfo &call);
void Dx12FrameDumpOutputs(Dx12GraphicsCommandList *list, const Dx12PipelineInfo *pipeline);
void Dx12CaptureSubmitted(ID3D12CommandQueue *queue, Dx12CaptureFence &capture);
void Dx12FlushCapture(FrameCapture &session);
void Dx12EndCaptureLog(FILE *file);
void Dx12FinishCaptureLog(bool allow_pending);
