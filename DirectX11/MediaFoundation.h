#pragma once

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

// Media Foundation is missing from the N editions of Windows without the
// Media Feature Pack, so it is not imported
struct MediaFoundation {
	decltype(&MFStartup) Startup;
	decltype(&MFShutdown) Shutdown;
	decltype(&MFCreateAttributes) CreateAttributes;
	decltype(&MFCreateMediaType) CreateMediaType;
	decltype(&MFCreateDXGIDeviceManager) CreateDXGIDeviceManager;
	decltype(&MFCreateMFByteStreamOnStream) CreateMFByteStreamOnStream;
	decltype(&MFCreateSourceReaderFromByteStream) CreateSourceReaderFromByteStream;
	decltype(&MFCreateSourceReaderFromURL) CreateSourceReaderFromURL;
	bool audio_available;
	bool video_available;
};
inline MediaFoundation mf{};
inline INIT_ONCE mf_once = INIT_ONCE_STATIC_INIT;

inline BOOL CALLBACK load_media_foundation(PINIT_ONCE, PVOID, PVOID*)
{
	HMODULE plat = LoadLibraryExW(L"mfplat.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
	HMODULE readwrite = LoadLibraryExW(L"mfreadwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);

	if (!plat || !readwrite)
		return TRUE;
	mf.Startup = (decltype(mf.Startup))GetProcAddress(plat, "MFStartup");
	mf.Shutdown = (decltype(mf.Shutdown))GetProcAddress(plat, "MFShutdown");
	mf.CreateAttributes = (decltype(mf.CreateAttributes))GetProcAddress(plat, "MFCreateAttributes");
	mf.CreateMediaType = (decltype(mf.CreateMediaType))GetProcAddress(plat, "MFCreateMediaType");
	mf.CreateDXGIDeviceManager = (decltype(mf.CreateDXGIDeviceManager))GetProcAddress(plat, "MFCreateDXGIDeviceManager");
	mf.CreateMFByteStreamOnStream = (decltype(mf.CreateMFByteStreamOnStream))
		GetProcAddress(plat, "MFCreateMFByteStreamOnStream");
	mf.CreateSourceReaderFromByteStream = (decltype(mf.CreateSourceReaderFromByteStream))
		GetProcAddress(readwrite, "MFCreateSourceReaderFromByteStream");
	mf.CreateSourceReaderFromURL = (decltype(mf.CreateSourceReaderFromURL))GetProcAddress(readwrite, "MFCreateSourceReaderFromURL");
	const bool loaded = mf.Startup && mf.Shutdown && mf.CreateMediaType;
	mf.audio_available = loaded && mf.CreateSourceReaderFromURL;
	mf.video_available = loaded && mf.CreateAttributes && mf.CreateDXGIDeviceManager
		&& mf.CreateMFByteStreamOnStream && mf.CreateSourceReaderFromByteStream;
	return TRUE;
}
