#pragma once

#include <windows.h>
#include "../../../DirectX11/desktop/Protocol.h"

namespace HarnessDesktop {
using namespace DesktopProtocol;

static HANDLE open_pipe(DWORD *error)
{
	wchar_t name[64];
	_snwprintf_s(name, _TRUNCATE, L"\\\\.\\pipe\\nahida-migoto-%lu", GetCurrentProcessId());
	HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	*error = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
	return h;
}

static bool write_all(HANDLE h, const std::vector<uint8_t> &data)
{
	DWORD n;
	return WriteFile(h, data.data(), (DWORD)data.size(), &n, NULL) && n == data.size();
}

template <class M> static bool send(HANDLE h, MessageType type, uint32_t id, M m)
{
	std::vector<uint8_t> frame;
	return EncodeFrame(type, id, m, &frame) && write_all(h, frame);
}

static bool read_exact(HANDLE h, void *out, DWORD size)
{
	uint8_t *p = (uint8_t*)out;
	while (size) {
		DWORD n = 0;
		if (!ReadFile(h, p, size, &n, NULL) || !n)
			return false;
		p += n;
		size -= n;
	}
	return true;
}

struct Received {
	FrameHeader header;
	std::vector<uint8_t> payload;
};

static bool receive(HANDLE h, Received *r)
{
	uint8_t header[HEADER_SIZE];
	if (!read_exact(h, header, HEADER_SIZE) || !ParseHeader(header, &r->header))
		return false;
	r->payload.resize(r->header.payload_size);
	return !r->header.payload_size || read_exact(h, r->payload.data(), r->header.payload_size);
}

// What the server sends on its own, between any two replies
static bool unsolicited(const Received &r)
{
	return r.header.request_id == 0 && (r.header.type == (uint16_t)MessageType::Event
		|| r.header.type == (uint16_t)MessageType::OverlaySurface || r.header.type == (uint16_t)MessageType::OverlayInput);
}

template <class M> static bool receive_as(HANDLE h, MessageType type, uint32_t id, M *m)
{
	Received r;
	do {
		if (!receive(h, &r))
			return false;
	} while (unsolicited(r));
	return r.header.type == (uint16_t)type && r.header.request_id == id && DecodePayload(r.payload.data(), r.payload.size(), m);
}
}
