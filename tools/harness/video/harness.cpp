// Checks type = Video resources of d3d11.dll on D3D11 without a game. Loads
// the d3d11.dll in the run folder given, makes a device and swap chain through
// it, binds a buffer at cs-u0 and presents, which runs [Present] of
// case/d3dx.ini: a compute shader writes a texel of each video texture there.
// On the frame_number clock with sync, each frame of the harness shows the
// next frame of the videos (see make_videos.sh for their colours), from 0 at
// the first use: the configuration is loaded again at the second present,
// which starts the clock over.
//
// A compute shader of the harness is also dispatched on a deferred context,
// where [ShaderOverrideDeferredProbe] (its hash is written into d3dx.ini of the
// run folder) samples a video texture into a second buffer.
//
// bframes checks first use and loop seeks with the MP4 composition delay.
// retry checks that a missing video plays after the file appears and times
// presents while waiting for the retry.
//
//   harness.exe <run folder> [frames | opening | reload-opening | bframes | retry | speed]
//
// Exits with 2 when a check fails, 1 when the DLL or D3D11 fails.

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <winioctl.h>
#include "../common/window.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <wrl/client.h>
#include <array>
#include <string>
#include <atomic>
#include <thread>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "d3dcompiler.lib")

static const char probe_shader[] =
	"RWBuffer<float4> output : register(u0);\n"
	"[numthreads(1, 1, 1)] void main() { output[1] = float4(1, 1, 1, 1); }\n";

typedef HRESULT (WINAPI *CreateFn)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
		const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);

#define CHECK(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) { printf("FAILED %s = 0x%08x\n", #call, (unsigned)hr_); exit(1); } } while (0)

static int failures;

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	return DefWindowProcW(hwnd, msg, wp, lp);
}

static void expect(const char *what, bool ok)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

static float srgb_to_linear(float c)
{
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

// The hash 3DMigoto gives shader bytecode (fnv_64_buf of util.h)
static unsigned long long shader_hash(const void *data, size_t size)
{
	unsigned long long hash = 0;
	for (size_t i = 0; i < size; i++) {
		hash *= 0x100000001b3ull;
		hash ^= ((const unsigned char*)data)[i];
	}
	return hash;
}

static bool write_probe_hash(const char *folder, unsigned long long hash)
{
	char path[MAX_PATH], value[17];
	std::string text;
	char chunk[4096];
	size_t got;

	_snprintf(path, MAX_PATH, "%s\\d3dx.ini", folder);
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0)
		text.append(chunk, got);
	fclose(f);
	size_t at = text.find("HARNESS_PROBE_HASH");
	if (at == std::string::npos)
		return false;
	_snprintf(value, sizeof(value), "%016llx", hash);
	text.replace(at, strlen("HARNESS_PROBE_HASH"), value);
	f = fopen(path, "wb");
	if (!f)
		return false;
	fwrite(text.data(), 1, text.size(), f);
	fclose(f);
	return true;
}

// The video frame a texel shows, from its red
static int video_frame(const float *texel)
{
	return (int)floorf((texel[0] * 255 - 4) / 8 + 0.5f);
}

static bool frame_colour(const float *texel, int n);

static bool colour(const float *got, float r, float g, float b, float a, float tolerance = 3.0f / 255)
{
	const float want[4] = { r, g, b, a };
	for (int i = 0; i < 4; i++)
		if (fabsf(got[i] - want[i]) > tolerance)
			return false;
	return true;
}

// Frame n of frames.mp4 (see make_videos.sh)
static bool frame_colour(const float *texel, int n)
{
	return n >= 0 && n < 30 && colour(texel, (8 * n + 4) / 255.0f, (251 - 8 * n) / 255.0f, 128 / 255.0f, 1);
}

static void check_device_transfer(HMODULE lib, D3D_FEATURE_LEVEL level, ID3D11Device *first,
		ID3D11DeviceContext *first_deferred, ID3D11ComputeShader *first_probe, ID3DBlob *probe_code)
{
	using Microsoft::WRL::ComPtr;
	auto create = reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(lib, "D3D11CreateDevice"));
	if (!create) {
		expect("the DLL exports D3D11CreateDevice", false);
		return;
	}

	ComPtr<ID3D11Device> second;
	ComPtr<ID3D11DeviceContext> second_immediate, second_deferred;
	ComPtr<ID3D11ComputeShader> second_probe;
	CHECK(create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION,
			&second, nullptr, &second_immediate));
	CHECK(second->CreateDeferredContext(0, &second_deferred));
	CHECK(second->CreateComputeShader(probe_code->GetBufferPointer(), probe_code->GetBufferSize(), nullptr, &second_probe));

	auto make_marker = [](ID3D11Device *device) {
		D3D11_TEXTURE2D_DESC desc = {};
		desc.Width = 32;
		desc.Height = 16;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		ComPtr<ID3D11Texture2D> texture;
		ComPtr<ID3D11ShaderResourceView> view;
		CHECK(device->CreateTexture2D(&desc, nullptr, &texture));
		CHECK(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
		return view;
	};
	auto first_marker = make_marker(first);
	auto second_marker = make_marker(second.Get());

	auto read_widths = [](ID3D11DeviceContext *context, ID3D11ComputeShader *shader, ID3D11ShaderResourceView *marker) {
		context->CSSetShaderResources(4, 1, &marker);
		context->CSSetShader(shader, nullptr, 0);
		context->Dispatch(1, 1, 1);
		std::array<UINT, 3> widths = {};
		for (UINT i = 0; i < widths.size(); i++) {
			ComPtr<ID3D11ShaderResourceView> view;
			context->CSGetShaderResources(13 + i, 1, &view);
			if (!view)
				continue;
			ComPtr<ID3D11Resource> resource;
			ComPtr<ID3D11Texture2D> texture;
			view->GetResource(&resource);
			CHECK(resource.As(&texture));
			D3D11_TEXTURE2D_DESC desc;
			texture->GetDesc(&desc);
			widths[i] = desc.Width;
		}
		ComPtr<ID3D11CommandList> list;
		CHECK(context->FinishCommandList(FALSE, &list));
		return widths;
	};

	const auto initial = read_widths(first_deferred, first_probe, first_marker.Get());
	expect("the three videos start on the first device", initial == std::array<UINT, 3>{128, 128, 128});

	ID3D11ShaderResourceView *source = second_marker.Get();
	second_deferred->CSSetShaderResources(3, 1, &source);
	second_deferred->CSSetShader(second_probe.Get(), nullptr, 0);
	second_deferred->Dispatch(1, 1, 1);
	ComPtr<ID3D11CommandList> list;
	CHECK(second_deferred->FinishCommandList(FALSE, &list));
	second_immediate->ExecuteCommandList(list.Get(), FALSE);

	const auto second_widths = read_widths(second_deferred.Get(), second_probe.Get(), source);
	expect("the second device sees the assigned textures and the playing video",
			second_widths == std::array<UINT, 3>{32, 32, 128});
	const auto returned = read_widths(first_deferred, first_probe, first_marker.Get());
	expect("a copy replacing a video survives a change of device", returned[0] == 32);
	expect("a reference replacing a video survives a change of device", returned[1] == 32);
	expect("the playing video is still available after changing devices twice", returned[2] == 128);
}

static int check_opening(const char *folder, IDXGISwapChain *swap, ID3D11DeviceContext *ctx,
		ID3D11UnorderedAccessView *uav, ID3D11Buffer *buf, ID3D11Buffer *staging, bool reload)
{
	struct Sample {
		ULONGLONG milliseconds;
		float time;
		float width;
		float alpha;
	};
	auto present = [&] {
		const UINT clear[4] = { 0xbf800000, 0xbf800000, 0xbf800000, 0xbf800000 };
		ctx->ClearUnorderedAccessViewUint(uav, clear);
		ctx->CSSetUnorderedAccessViews(0, 1, &uav, NULL);
		const ULONGLONG start = GetTickCount64();
		CHECK(swap->Present(0, 0));
		const ULONGLONG duration = GetTickCount64() - start;
		ID3D11UnorderedAccessView *none = nullptr;
		ctx->CSSetUnorderedAccessViews(0, 1, &none, NULL);
		ctx->CopyResource(staging, buf);
		D3D11_MAPPED_SUBRESOURCE map;
		CHECK(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map));
		const auto *data = static_cast<const float*>(map.pData);
		const Sample sample = { duration, data[15 * 4], data[17 * 4], data[17 * 4 + 1] };
		ctx->Unmap(staging, 0);
		return sample;
	};

	present();
	present();

	std::string path = std::string(folder) + "\\frames.mp4";
	HANDLE file = CreateFileA(path.c_str(), GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
			FILE_FLAG_OVERLAPPED, NULL);
	OVERLAPPED oplock = {};
	oplock.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
	HANDLE release = CreateEventW(NULL, TRUE, FALSE, NULL);
	DWORD bytes;
	if (file == INVALID_HANDLE_VALUE || !oplock.hEvent || !release
	    || DeviceIoControl(file, FSCTL_REQUEST_OPLOCK_LEVEL_1, NULL, 0, NULL, 0, &bytes, &oplock)
	    || GetLastError() != ERROR_IO_PENDING) {
		printf("could not set the file oplock: %lu\n", GetLastError());
		return 1;
	}

	// The pending read only completes when the test releases the oplock.
	std::thread unlock([&] {
		WaitForSingleObject(release, reload ? 12000 : 6000);
		CloseHandle(file);
	});
	const auto first = present();
	const auto again = present();
	const bool opening = WaitForSingleObject(oplock.hEvent, 0) == WAIT_OBJECT_0;
	printf("opening presents: %llu ms / %llu ms, widths %.0f / %.0f\n",
			first.milliseconds, again.milliseconds, first.width, again.width);
	expect("first use returns a null binding within the decoder wait budget",
		opening && first.milliseconds < 4500 && first.width == 0);
	expect("another use while opening returns immediately with a null binding",
		again.milliseconds < 1000 && again.width == 0);

	if (reload) {
		const std::string ini = std::string(folder) + "\\d3dx.ini";
		const int reload_delay = GetPrivateProfileIntA("System", "config_initialization_delay", 0, ini.c_str());
		expect("the replacement filename is saved before the configuration reload",
			first.time < reload_delay
			&& WritePrivateProfileStringA("ResourceSlow", "filename", "concurrent.mp4", ini.c_str()));
		const double delay_ms = (reload_delay - again.time) * 1000.0 - again.milliseconds;
		Sleep((DWORD)max(0.0, delay_ms) + 100);
		const auto reloaded = present();
		expect("configuration reload returns while the old file is still blocked",
			reloaded.milliseconds < 1500 && reloaded.width == 0);
	}

	SetEvent(release);
	unlock.join();
	CloseHandle(oplock.hEvent);
	CloseHandle(release);

	bool decoded = false;
	const ULONGLONG deadline = GetTickCount64() + 10000;
	do {
		const auto frame = present();
		decoded = frame.width == (reload ? 3840 : 128) && frame.alpha == 1;
		if (!decoded)
			Sleep(30);
	} while (!decoded && GetTickCount64() < deadline);
	expect(reload ? "the reloaded configuration binds the replacement video"
	              : "the pending open resumes with a decoded frame after the oplock is released", decoded);
	return failures ? 2 : 0;
}

struct VideoSample {
	float data[18][4];
	double milliseconds;
};

static VideoSample sample_videos(IDXGISwapChain *swap, ID3D11DeviceContext *ctx,
		ID3D11UnorderedAccessView *uav, ID3D11Buffer *buf, ID3D11Buffer *staging)
{
	const UINT clear[4] = { 0xbf800000, 0xbf800000, 0xbf800000, 0xbf800000 };
	ctx->ClearUnorderedAccessViewUint(uav, clear);
	ctx->CSSetUnorderedAccessViews(0, 1, &uav, NULL);
	LARGE_INTEGER frequency, start, end;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&start);
	CHECK(swap->Present(0, 0));
	QueryPerformanceCounter(&end);
	ID3D11UnorderedAccessView *none = nullptr;
	ctx->CSSetUnorderedAccessViews(0, 1, &none, NULL);
	ctx->CopyResource(staging, buf);
	D3D11_MAPPED_SUBRESOURCE map;
	CHECK(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map));
	VideoSample sample;
	memcpy(sample.data, map.pData, sizeof(sample.data));
	sample.milliseconds = (end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
	ctx->Unmap(staging, 0);
	return sample;
}

static bool read_video_failure(const std::string &log, const char *file, const char *operation, std::string &failure)
{
	FILE *f = fopen(log.c_str(), "r");
	if (!f)
		return false;
	char line[4096];
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, operation) && strstr(line, "failed for") && strstr(line, file)) {
			failure = line;
			break;
		}
	}
	fclose(f);
	return true;
}

static int check_bframes(const std::string &folder, IDXGISwapChain *swap, ID3D11DeviceContext *ctx,
		ID3D11UnorderedAccessView *uav, ID3D11Buffer *buf, ID3D11Buffer *staging)
{
	constexpr std::array starts = {0.10f, 0.40f, 0.70f, 1.00f, 1.30f, 1.60f, 1.90f, 2.20f};
	std::array<bool, starts.size()> decoded = {};
	const ULONGLONG deadline = GetTickCount64() + 8000;
	ULONGLONG loop_probe = 0;
	while (GetTickCount64() < deadline) {
		const auto sample = sample_videos(swap, ctx, uav, buf, staging);
		const float time = sample.data[16][0], elapsed = sample.data[16][1];
		for (size_t i = 0; i < starts.size(); i++) {
			if (elapsed < starts[i] || elapsed > starts[i] + 0.9f)
				continue;
			for (int n = 0; n < 4; n++)
				decoded[i] |= colour(sample.data[i], (64 * n + 4) / 255.0f, (251 - 64 * n) / 255.0f, 128 / 255.0f, 1);
		}
		if (loop_probe && GetTickCount64() >= loop_probe + 700)
			break;
		if (!loop_probe && elapsed >= 3.15f) {
			// Skip to the second half of a later cycle so active decoders seek across a loop.
			Sleep((DWORD)((floorf(time) + 1.75f - time) * 1000));
			loop_probe = GetTickCount64();
		} else {
			Sleep(20);
		}
	}
	for (size_t i = 0; i < starts.size(); i++) {
		const auto name = "B-frame video " + std::to_string(i) + " binds and shows a frame colour within 900 ms";
		expect(name.c_str(), decoded[i]);
	}
	std::string failure;
	const bool logged = read_video_failure(folder + "\\d3d11_log.txt", "bframes.mp4", "seeking", failure);
	if (!failure.empty())
		printf("%s", failure.c_str());
	expect("B-frame playback crosses the skipped loop without a seek failure", loop_probe && logged && failure.empty());
	return failures ? 2 : 0;
}

static int check_retry(const std::string &folder, IDXGISwapChain *swap, ID3D11DeviceContext *ctx,
		ID3D11UnorderedAccessView *uav, ID3D11Buffer *buf, ID3D11Buffer *staging)
{
	const std::string log = folder + "\\d3d11_log.txt";
	const std::string late = folder + "\\late.mp4";
	const ULONGLONG first_deadline = GetTickCount64() + 5000;
	std::string failure;
	VideoSample first;
	do {
		first = sample_videos(swap, ctx, uav, buf, staging);
		read_video_failure(log, "late.mp4", "opening the file", failure);
	} while (failure.empty() && GetTickCount64() < first_deadline);

	const bool failed = !failure.empty() && first.data[17][0] == 0;
	expect("first use of the missing video fails and returns a null binding", failed);
	if (!failed)
		return 2;
	if (!CopyFileA((folder + "\\frames.mp4").c_str(), late.c_str(), TRUE)) {
		printf("could not copy the retry video: %lu\n", GetLastError());
		return 1;
	}

	const ULONGLONG copied = GetTickCount64();
	bool decoded = false;
	bool bound_early = false;
	double longest = 0;
	constexpr ULONGLONG earliest = 900;
	do {
		const auto sample = sample_videos(swap, ctx, uav, buf, staging);
		longest = max(longest, sample.milliseconds);
		bound_early |= GetTickCount64() - copied < earliest && sample.data[17][0] != 0;
		decoded = sample.data[17][0] == 128 && frame_colour(sample.data[0], video_frame(sample.data[0]));
		if (!decoded)
			Sleep(20);
	} while (!decoded && GetTickCount64() < copied + 3000);
	const auto elapsed = GetTickCount64() - copied;
	printf("retry: %llu ms since the file was copied, longest present %.1f ms\n", elapsed, longest);
	expect("the binding stays null before the first retry is due", !bound_early);
	expect("the first retry binds the new file and shows a frame colour", decoded && elapsed >= earliest && elapsed <= 3000);
	expect("no present takes longer than 100 ms while waiting for the retry", longest <= 100);
	return failures ? 2 : 0;
}

static int check_speed(const std::string &folder, IDXGISwapChain *swap, ID3D11DeviceContext *ctx,
		ID3D11UnorderedAccessView *uav, ID3D11Buffer *buf, ID3D11Buffer *staging)
{
	constexpr int presents = 60, fast_warmup = 5;
	constexpr std::array min_step = {0, 1, 2}, max_step = {1, 2, 2};
	std::array<int, 3> previous = {};
	std::array<int, 3> next_step = {};
	std::array<bool, 3> cadence = {true, true, true};
	bool valid_colours = true, time_ok = true;
	int fast_previous = -1, fast_advances = 0;
	for (int frame = 0; frame < presents; frame++) {
		if (frame)
			Sleep(25);
		const auto sample = sample_videos(swap, ctx, uav, buf, staging);
		if (frame < 2)
			continue;

		for (size_t i = 0; i < previous.size(); i++) {
			const int shown = video_frame(sample.data[i]);
			valid_colours &= frame_colour(sample.data[i], shown);
			if (frame > 2) {
				const int step = (shown - previous[i] + 30) % 30;
				if (frame == 3)
					cadence[i] &= step >= min_step[i] && step <= max_step[i];
				else
					cadence[i] &= step == next_step[i];
				next_step[i] = min_step[i] + max_step[i] - step;
			}
			previous[i] = shown;
		}

		const float time = sample.data[16][0];
		const int time_frame = (int)floorf(fmodf(time * 2, 1.0f) * 30);
		time_ok &= frame_colour(sample.data[3], time_frame)
				|| frame_colour(sample.data[3], (time_frame + 29) % 30)
				|| frame_colour(sample.data[3], (time_frame + 1) % 30);

		const int fast_shown = video_frame(sample.data[4]);
		if (frame >= fast_warmup && fast_shown != fast_previous && frame_colour(sample.data[4], fast_shown))
			fast_advances++;
		fast_previous = fast_shown;
	}
	expect("frame_number clock with speed = 0.5 shows each sample for two frames", cadence[0]);
	expect("frame_number clock with speed = 1.5 alternates advancing by one and two samples", cadence[1]);
	expect("frame_number clock with speed = 2 advances by two samples per frame", cadence[2]);
	expect("all frame_number speed samples have valid frame colours", valid_colours);
	expect("time clock with speed = 2 follows twice the game time, looping", time_ok);
	constexpr int counted_presents = presents - fast_warmup;
	printf("speed = 25: %d/%d presents advanced\n", fast_advances, counted_presents);
	expect("frame_number clock with speed = 25 and sync = 0 keeps advancing", fast_advances * 5 >= counted_presents * 4);

	bool warned_zero = false, warned_limit = false;
	if (FILE *log = fopen((folder + "\\d3d11_log.txt").c_str(), "r")) {
		char line[4096];
		while (fgets(line, sizeof(line), log)) {
			warned_zero |= strstr(line, "speed must be greater than 0, using 1") != nullptr;
			warned_limit |= strstr(line, "speed is at most 100, using 100") != nullptr;
		}
		fclose(log);
	}
	expect("speed = 0 logs a warning and uses 1", warned_zero);
	expect("speed = 1000 logs a warning and uses 100", warned_limit);
	return failures ? 2 : 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		printf("harness.exe <run folder> [frames | opening | reload-opening | bframes | retry | speed]\n");
		return 1;
	}
	const bool reload_opening = argc > 2 && !strcmp(argv[2], "reload-opening");
	const bool opening = reload_opening || (argc > 2 && !strcmp(argv[2], "opening"));
	const bool bframes = argc > 2 && !strcmp(argv[2], "bframes");
	const bool retry = argc > 2 && !strcmp(argv[2], "retry");
	const bool speed = argc > 2 && !strcmp(argv[2], "speed");
	int frames = argc > 2 ? atoi(argv[2]) : 40;
	setvbuf(stdout, NULL, _IONBF, 0);

	ID3DBlob *probe_code;
	CHECK(D3DCompile(probe_shader, sizeof(probe_shader) - 1, "probe", NULL, NULL, "main", "cs_5_0", 0, 0, &probe_code, NULL));
	if (!opening && !bframes && !retry && !speed && !write_probe_hash(argv[1], shader_hash(probe_code->GetBufferPointer(), probe_code->GetBufferSize()))) {
		printf("cannot write the probe shader's hash into %s\\d3dx.ini\n", argv[1]);
		return 1;
	}

	char dll[MAX_PATH];
	_snprintf(dll, MAX_PATH, "%s\\d3d11.dll", argv[1]);
	HMODULE lib = LoadLibraryA(dll);
	if (!lib) {
		printf("cannot load %s: %lu\n", dll, GetLastError());
		return 1;
	}
	CreateFn create = (CreateFn)GetProcAddress(lib, "D3D11CreateDeviceAndSwapChain");
	if (!create) {
		printf("%s does not export D3D11CreateDeviceAndSwapChain\n", dll);
		return 1;
	}

	WNDCLASSW wc = {};
	wc.lpfnWndProc = window_proc;
	wc.hInstance = GetModuleHandleW(NULL);
	wc.lpszClassName = L"video-harness";
	RegisterClassW(&wc);
	HWND window = CreateWindowW(wc.lpszClassName, L"video-harness", WS_OVERLAPPEDWINDOW, 40, 40, 320, 120, NULL, NULL, wc.hInstance, NULL);
	show_harness_window(window);

	DXGI_SWAP_CHAIN_DESC scd = {};
	scd.BufferDesc.Width = 64;
	scd.BufferDesc.Height = 16;
	scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	scd.SampleDesc.Count = 1;
	scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	scd.BufferCount = 2;
	scd.OutputWindow = window;
	scd.Windowed = TRUE;
	scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
	D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	IDXGISwapChain *swap;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	CHECK(create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &scd, &swap, &dev, NULL, &ctx));

	D3D11_BUFFER_DESC bd = {};
	constexpr UINT sample_count = 18;
	bd.ByteWidth = 16 * sample_count;
	bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	ID3D11Buffer *buf, *buf_staging;
	CHECK(dev->CreateBuffer(&bd, NULL, &buf));
	bd.BindFlags = 0;
	bd.Usage = D3D11_USAGE_STAGING;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	CHECK(dev->CreateBuffer(&bd, NULL, &buf_staging));
	D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
	ud.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
	ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	ud.Buffer.NumElements = sample_count;
	ID3D11UnorderedAccessView *uav;
	CHECK(dev->CreateUnorderedAccessView(buf, &ud, &uav));
	if (opening)
		return check_opening(argv[1], swap, ctx, uav, buf, buf_staging, reload_opening);
	if (bframes)
		return check_bframes(argv[1], swap, ctx, uav, buf, buf_staging);
	if (retry)
		return check_retry(argv[1], swap, ctx, uav, buf, buf_staging);
	if (speed)
		return check_speed(argv[1], swap, ctx, uav, buf, buf_staging);

	ID3D11Buffer *dbuf, *dbuf_staging;
	ID3D11UnorderedAccessView *duav;
	bd.ByteWidth = 16 * 16;
	ud.Buffer.NumElements = 16;
	bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.CPUAccessFlags = 0;
	CHECK(dev->CreateBuffer(&bd, NULL, &dbuf));
	bd.BindFlags = 0;
	bd.Usage = D3D11_USAGE_STAGING;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	CHECK(dev->CreateBuffer(&bd, NULL, &dbuf_staging));
	CHECK(dev->CreateUnorderedAccessView(dbuf, &ud, &duav));
	ID3D11ComputeShader *probe;
	CHECK(dev->CreateComputeShader(probe_code->GetBufferPointer(), probe_code->GetBufferSize(), NULL, &probe));
	ID3D11DeviceContext *deferred;
	ID3D11DeviceContext *other_deferred;
	CHECK(dev->CreateDeferredContext(0, &deferred));
	CHECK(dev->CreateDeferredContext(0, &other_deferred));
	auto record_probe = [&](ID3D11DeviceContext *context, ID3D11CommandList **list) {
		context->CSSetUnorderedAccessViews(0, 1, &duav, NULL);
		context->CSSetShader(probe, NULL, 0);
		context->Dispatch(1, 1, 1);
		CHECK(context->FinishCommandList(FALSE, list));
	};

	int frames_ok = 0, srgb_ok = 0, stacked_ok = 0, prev = -1;
	int render_target_ok = 0, stacked_edge_ok = 0;
	int offset_ok = 0, offset_prev = -1, audio_ok = 0, audio_prev = -1, paused_ok = 0, paused_used = 0, paused_prev = -1, gap = 0, longest_gap = 0;
	int deferred_ok = 0, deferred_prev = -1, slow = 0;
	constexpr int late_audio_start = 36;
	int late_audio_ok = 0;
	bool gap_async_ok = false, gap_sync_ok = false;
	float concurrent_first_red = -1, concurrent_second_red = -1;
	int ordinal_ok = 0, audio_time_ok = 0;
	int tail_held = 0, tail_wrapped = 0, tail_wrong = 0;
	ID3D11CommandList *first_deferred_list = nullptr;
	for (int frame = 0; frame < frames; frame++) {
		UINT clear[4] = { 0xbf800000, 0xbf800000, 0xbf800000, 0xbf800000 };
		ctx->ClearUnorderedAccessViewUint(uav, clear);
		ctx->ClearUnorderedAccessViewUint(duav, clear);
		ctx->CSSetUnorderedAccessViews(0, 1, &uav, NULL);

		ID3D11CommandList *list;
		ID3D11CommandList *other_list = nullptr;
		if (frame == 5) {
			std::atomic<bool> starting = false;
			std::thread first([&] {
				starting = true;
				record_probe(deferred, &list);
			});
			while (!starting)
				Sleep(0);
			LARGE_INTEGER freq, start, now;
			QueryPerformanceFrequency(&freq);
			QueryPerformanceCounter(&start);
			do {
				QueryPerformanceCounter(&now);
			} while (now.QuadPart - start.QuadPart < freq.QuadPart / 500);
			record_probe(other_deferred, &other_list);
			first.join();
		} else {
			record_probe(deferred, &list);
		}
		ctx->ExecuteCommandList(list, TRUE);
		if (other_list) {
			D3D11_MAPPED_SUBRESOURCE first;
			ctx->CopyResource(dbuf_staging, dbuf);
			CHECK(ctx->Map(dbuf_staging, 0, D3D11_MAP_READ, 0, &first));
			concurrent_first_red = ((const float*)first.pData)[8];
			ctx->Unmap(dbuf_staging, 0);
			ctx->ClearUnorderedAccessViewUint(duav, clear);
			ctx->ExecuteCommandList(other_list, TRUE);
			other_list->Release();
		}
		if (frame == 1) {
			// The first list using the texture after the initial config reload.
			first_deferred_list = list;
		} else {
			list->Release();
		}
		if (frame == 13) {
			ctx->ExecuteCommandList(first_deferred_list, TRUE);
			first_deferred_list->Release();
			first_deferred_list = nullptr;
		}

		ULONGLONG start = GetTickCount64();
		CHECK(swap->Present(0, 0));
		ULONGLONG took = GetTickCount64() - start;
		slow += took > 1000;

		ID3D11RenderTargetView *rtv = nullptr;
		ctx->OMGetRenderTargets(1, &rtv, nullptr);
		if (rtv) {
			render_target_ok++;
			rtv->Release();
		}

		ID3D11UnorderedAccessView *no_uav = NULL;
		ctx->CSSetUnorderedAccessViews(0, 1, &no_uav, NULL);
		ctx->CopyResource(buf_staging, buf);
		ctx->CopyResource(dbuf_staging, dbuf);
		D3D11_MAPPED_SUBRESOURCE map;
		float out[sample_count][4], dout[16][4];
		CHECK(ctx->Map(buf_staging, 0, D3D11_MAP_READ, 0, &map));
		memcpy(out, map.pData, sizeof(out));
		ctx->Unmap(buf_staging, 0);
		CHECK(ctx->Map(dbuf_staging, 0, D3D11_MAP_READ, 0, &map));
		memcpy(dout, map.pData, sizeof(dout));
		ctx->Unmap(dbuf_staging, 0);
		if (frame == 5) {
			concurrent_second_red = dout[2][0];
			printf("concurrent bindings: first red %.3f, second red %.3f\n", concurrent_first_red, concurrent_second_red);
		}

		const float time = out[15][0];
		const float tail_phase = fmodf(time, 3.0f);
		if (tail_phase > 1.02f && tail_phase < 2.98f) {
			tail_held++;
			tail_wrong += !frame_colour(out[12], 29);
		} else if (time >= 3.0f && tail_phase > 0.05f && tail_phase < 0.9f) {
			tail_wrapped++;
			tail_wrong += !frame_colour(out[12], (int)(tail_phase * 30));
		}
		if (frame == 3) {
			const std::string folder = argv[1];
			const std::string mod = folder + "\\VideoMod";
			const std::string disabled = folder + "\\DISABLED VideoMod";
			const bool renamed = MoveFileA(mod.c_str(), disabled.c_str()) != FALSE;
			if (!renamed)
				printf("MoveFile failed: %lu\n", GetLastError());
			expect("a mod folder can be disabled while both videos are playing", renamed);
			const std::string clip = (renamed ? disabled : mod) + "\\res\\frames.mp4";
			expect("a playing clip can be replaced in place", CopyFileA((folder + "\\stacked.mp4").c_str(), clip.c_str(), FALSE));
		}
		if (frame == 6)
			expect("a video assigned null before first use has no texture", out[17][0] == 0);
		if (frame == 7)
			expect("a video can be assigned a texture after null", out[17][0] == 128 && out[17][1] == 1);
		const int ordinal = max(frame - 1, 0);
		ordinal_ok += frame_colour(out[13], min(ordinal + (ordinal >= 3), 29));
		const int audio_time = (int)(fmodf(time, 1.0f) * 30);
		audio_time_ok += frame_colour(out[14], audio_time)
				|| frame_colour(out[14], (audio_time + 29) % 30)
				|| frame_colour(out[14], (audio_time + 1) % 30);

		// Each continues from the frame before; the first two frames come
		// before the configuration is loaded again
		int an = video_frame(out[5]);
		bool audio_good = frame_colour(out[5], an) && (frame < 2 || an == (audio_prev + 1) % 30);
		audio_prev = an;
		audio_ok += audio_good;

		int on = video_frame(out[8]);
		bool offset_good = frame_colour(out[8], on) && (frame < 2 || on == (offset_prev + 1) % 30);
		offset_prev = on;
		offset_ok += offset_good;

		bool p = true;
		if (out[7][0] == 0) {
			gap++;
		} else {
			int pn = video_frame(out[6]);
			p = frame_colour(out[6], pn) && (frame < 2 || paused_prev < 0 || pn == (paused_prev + gap + 1) % 30);
			longest_gap = max(longest_gap, gap);
			gap = 0;
			paused_prev = pn;
			paused_used++;
			paused_ok += p;
		}

		int dn = video_frame(dout[0]);
		bool d = dout[1][0] == 1 && frame_colour(dout[0], dn) && (frame < 4 || dn == (deferred_prev + 1) % 30);
		if (frame == 1)
			expect("the first deferred command list samples frame zero", frame_colour(dout[0], 0));
		if (frame == 13)
			expect("replaying the first deferred command list samples the latest presented video frame",
					frame_colour(dout[0], (deferred_prev + 1) % 30));
		deferred_prev = dn;
		deferred_ok += d;
		if (frame >= late_audio_start)
			late_audio_ok += frame_colour(out[9], 29);
		if (frame == late_audio_start) {
			gap_async_ok = colour(out[10], 0, 0, 1, 1);
			gap_sync_ok = colour(out[11], 0, 0, 1, 1);
		}

		printf("frame %2d (%4llu ms): offset %2d%s | audio %2d%s | paused %s%s | deferred %2d%s\n", frame, took,
			on, offset_good ? "" : " (want other)", an, audio_good ? "" : " (want other)", out[7][0] == 0 ? "unused" : std::to_string(paused_prev).c_str(),
			p ? "" : " (want other)", dn, d ? "" : " (want other)");

		// The frame shown, from its red
		int n = (int)floorf((out[0][0] * 255 - 4) / 8 + 0.5f);
		bool next = frame < 2 || n == (prev + 1) % 30;
		prev = n;
		float r = (8 * n + 4) / 255.0f, g = (251 - 8 * n) / 255.0f, b = 128 / 255.0f, a = (8 * n + 4) / 255.0f;
		bool f = n >= 0 && n < 30 && next && colour(out[0], r, g, b, 1);
		bool s = fabsf(out[1][0] - srgb_to_linear(r)) < 0.012f && fabsf(out[1][1] - srgb_to_linear(g)) < 0.012f
			&& fabsf(out[1][2] - srgb_to_linear(b)) < 0.012f;
		bool st = colour(out[2], 100 / 255.0f, 150 / 255.0f, 200 / 255.0f, a);
		printf("frame %2d: video frame %2d, frames %.3f %.3f %.3f %.3f%s | srgb %.3f %.3f %.3f%s | stacked %.3f %.3f %.3f %.3f%s | timed %.3f %.3f\n",
			frame, n, out[0][0], out[0][1], out[0][2], out[0][3], f ? "" : " (want other)",
			out[1][0], out[1][1], out[1][2], s ? "" : " (want other)",
			out[2][0], out[2][1], out[2][2], out[2][3], st ? "" : " (want other)", out[4][0], out[4][1]);
		frames_ok += f;
		srgb_ok += s;
		stacked_ok += st;
		// The encoded last colour chroma row differs by two YUV code values.
		bool edge_matches = colour(out[16], out[2][0], out[2][1], out[2][2], out[2][3], 5.0f / 255);
		if (!edge_matches && stacked_edge_ok == frame)
			printf("stacked edge %.3f %.3f %.3f %.3f vs centre %.3f %.3f %.3f %.3f\n",
				out[16][0], out[16][1], out[16][2], out[16][3], out[2][0], out[2][1], out[2][2], out[2][3]);
		stacked_edge_ok += edge_matches;

		if (frame == frames - 1) {
			expect("frame_number clock with sync shows the next frame every frame, looping", frames_ok == frames);
			expect("the sRGB view samples the frames decoded to linear", srgb_ok == frames);
			expect("alpha = stacked gives the top half with the bottom half's luma as alpha", stacked_ok == frames);
			expect("alpha = stacked preserves the colour and alpha at the bottom edge", stacked_edge_ok == frames);
			expect("a video sampled as an SRV first can be bound as an RTV", render_target_ok == frames);
			expect("alpha = stacked halves the height (128x128)", out[3][0] == 128 && out[3][1] == 128);
			expect("the time clock without loop holds the last frame after a second",
				colour(out[4], 236 / 255.0f, 19 / 255.0f, 128 / 255.0f, 1));
			expect("a file longer than its video loops at the end of the video", audio_ok == frames);
			expect("first binding after the video ends holds its last frame even with a longer audio track",
					frames > late_audio_start && late_audio_ok == frames - late_audio_start);
			expect("first binding in a timestamp gap samples the preceding frame", gap_async_ok);
			expect("sync first binding in a timestamp gap samples the preceding frame", gap_sync_ok);
			expect("two deferred contexts first binding the same video both sample its first frame",
					concurrent_first_red > 0.9f && concurrent_second_red > 0.9f);
			expect("time clock holds the long final sample until the three-second loop boundary",
					tail_held > 0 && tail_wrapped > 0 && !tail_wrong);
			expect("frame_number clock steps through actual samples across a timestamp gap", ordinal_ok == frames);
			expect("time clock loops at the end of the video when audio runs longer", audio_time_ok == frames);
			expect("a Matroska file with its timestamps starting later plays every frame, looping", offset_ok == frames);
			expect("no present waits a second for a frame", slow == 0);
			expect("a video unused for 20 frames shows the frame of its clock again", paused_ok == paused_used
				&& longest_gap == 20);
			expect("a video used on a deferred context shows the next frame every frame", deferred_ok == frames);
		}
		Sleep(frame == late_audio_start && time > 0 && time < 3.12f ? (DWORD)((3.12f - time) * 1000) : 30);
	}
	if (first_deferred_list)
		first_deferred_list->Release();

	check_device_transfer(lib, level, dev, deferred, probe, probe_code);

	printf(failures ? "%d FAILED\n" : "done\n", failures);
	return failures ? 2 : 0;
}
