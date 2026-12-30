#pragma once

#include <xaudio2.h>
#include <cstdio>
#include <cstdint>
#include <memory>

namespace ModAudio {
struct IXAudio2SourceVoice {
	float volume = 1, rate = 1, limit = 1;
	bool loop = false, playing = false;
	unsigned attempt = 0;
	uint32_t sample_rate = 48000;
	uint32_t block_align = 2;
	uint32_t play_length = 0;
	mutable double played_samples = 0.0;
	mutable int64_t last_qpc = 0;

	static int64_t now_qpc() noexcept
	{
		LARGE_INTEGER v{};
		QueryPerformanceCounter(&v);
		return v.QuadPart;
	}

	static double qpc_ms(int64_t delta) noexcept
	{
		static const double scale = [] {
			LARGE_INTEGER f{};
			QueryPerformanceFrequency(&f);
			return f.QuadPart ? 1000.0 / double(f.QuadPart) : 0.0;
		}();
		return double(delta) * scale;
	}

	void advance() const noexcept
	{
		if (!playing)
			return;
		int64_t now = now_qpc();
		if (now > last_qpc) {
			double dt_ms = qpc_ms(now - last_qpc);
			played_samples += dt_ms * double(rate) * double(sample_rate) / 1000.0;
			last_qpc = now;
		}
	}

	HRESULT SetVolume(float gain)
	{
		if (playing && gain != volume)
			fprintf(stderr, "gain %g\n", gain);
		volume = gain;
		return S_OK;
	}
	HRESULT SetFrequencyRatio(float value)
	{
		if (value > limit)
			return E_INVALIDARG;
		advance();
		if (value != rate)
			fprintf(stderr, "rate %g\n", value);
		rate = value;
		return S_OK;
	}
	HRESULT SubmitSourceBuffer(const XAUDIO2_BUFFER *buffer)
	{
		loop = buffer->LoopCount == XAUDIO2_LOOP_INFINITE;
		const auto total_samples = buffer->AudioBytes / block_align;
		if (!buffer->PlayLength && buffer->PlayBegin)
			return E_INVALIDARG;
		play_length = buffer->PlayLength ? buffer->PlayLength : total_samples;
		const uint64_t play_end = uint64_t(buffer->PlayBegin) + play_length;
		if (!play_length || play_end > total_samples)
			return E_INVALIDARG;
		if (!loop && (buffer->LoopBegin || buffer->LoopLength))
			return E_INVALIDARG;
		if (buffer->LoopLength) {
			uint64_t loop_end = uint64_t(buffer->LoopBegin) + buffer->LoopLength;
			if (loop_end > play_end || buffer->PlayBegin >= loop_end)
				return E_INVALIDARG;
		}
		if (buffer->PlayBegin || buffer->LoopBegin || buffer->LoopLength)
			fprintf(stderr, "buf %u %u %u\n", buffer->PlayBegin, buffer->LoopBegin, buffer->LoopLength);
		return S_OK;
	}
	HRESULT Start()
	{
		if (attempt == 2)
			return E_FAIL;
		playing = true;
		played_samples = 0.0;
		last_qpc = now_qpc();
		fprintf(stderr, "voice %g %u\n", volume, unsigned(loop));
		return S_OK;
	}
	void GetState(XAUDIO2_VOICE_STATE *state, UINT32) const
	{
		advance();
		if (!playing || attempt == 3 || (!loop && played_samples >= play_length)) {
			state->BuffersQueued = 0;
			state->SamplesPlayed = 0;
			return;
		}
		state->SamplesPlayed = uint64_t(played_samples);
		state->BuffersQueued = 1;
	}
	void DestroyVoice()
	{
		if (playing && loop)
			fprintf(stderr, "stop %g\n", volume);
		delete this;
	}
};
}

namespace DirectX {
struct AudioStatistics {};
struct IVoiceNotify {
	virtual ~IVoiceNotify() = default;
	virtual void OnCriticalError() = 0;
	virtual void OnReset() = 0;
	virtual void OnUpdate() = 0;
	virtual void OnTrim() = 0;
	virtual void OnBufferEnd() = 0;
	virtual void OnDestroyParent() noexcept = 0;
	virtual void OnDestroyEngine() noexcept = 0;
	virtual void GatherStatistics(AudioStatistics &) const = 0;
};

struct AudioEngine {
	// Fail creation, fail Start, then lose the first playing voice's buffer.
	unsigned attempt = GetEnvironmentVariableW(L"XXMI_AUDIO_TEST_RECOVERY", nullptr, 0) ? 1 : 0;
	bool Update() { return true; }
	bool Reset() { return true; }
	void SetMasterVolume(float) {}
	void RegisterNotify(IVoiceNotify *, bool) {}
	void UnregisterNotify(IVoiceNotify *, bool, bool) {}
	AudioEngine *GetInterface() { return this; }
	HRESULT CreateSourceVoice(ModAudio::IXAudio2SourceVoice **source, const WAVEFORMATEX *format, UINT32, float limit)
	{
		if (attempt == 1) {
			++attempt;
			return E_FAIL;
		}
		*source = new ModAudio::IXAudio2SourceVoice;
		if (attempt)
			(*source)->attempt = attempt++;
		(*source)->limit = limit;
		if (format) {
			(*source)->sample_rate = format->nSamplesPerSec;
			(*source)->block_align = format->nBlockAlign;
		}
		return S_OK;
	}
};

struct SoundEffect {
	size_t size;
	WAVEFORMATEX format;
	uint32_t loop_start = 0;
	uint32_t loop_length = 0;

	SoundEffect(AudioEngine *, std::unique_ptr<uint8_t[]> &, const WAVEFORMATEX *wave,
			const uint8_t *data, size_t bytes, uint32_t loopStart = 0, uint32_t loopLength = 0)
		: size(bytes), format(*wave), loop_start(loopStart), loop_length(loopLength)
	{
		fprintf(stderr, "pcm %lu %u %u %zu %lu\n", wave->nSamplesPerSec, unsigned(wave->nChannels),
			unsigned(wave->wBitsPerSample), bytes, static_cast<unsigned long>(data[0]));
	}
	size_t GetSampleSizeInBytes() const { return size; }
	size_t GetSampleDuration() const { return format.nBlockAlign ? size / format.nBlockAlign : 0; }
	const WAVEFORMATEX *GetFormat() const { return &format; }
	void FillSubmitBuffer(XAUDIO2_BUFFER &buffer, XAUDIO2_BUFFER_WMA &) const
	{
		buffer.AudioBytes = UINT32(size);
		buffer.LoopBegin = loop_start;
		buffer.LoopLength = loop_length;
	}
};
}
