#include "ModAudio.h"

#include <windows.h>
#include <directxtk/Audio.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <intrin.h>
#include <list>
#include <memory>
#include <ranges>
#include <unordered_map>
#include <utility>

#include "MediaFoundation.h"
#include "ResourceLoading.h"
#include "log.h"

#pragma comment(lib, "delayimp.lib")

using Microsoft::WRL::ComPtr;

namespace ModAudio {
struct Stop {
	unsigned count = 0, duration = 0;
};

struct Pulse {
	Levels levels{0, 0};
	unsigned time = 0, stops = 0;
	double start_ms = 0;

	bool live(unsigned generation, unsigned now) const
	{
		return levels.rate > 0 && stops == generation && now - time <= 250;
	}
};

struct TelemetrySnapshot {
	double length_ms = 0;
	double anchor_ms = 0;
	int64_t anchor_qpc = 0;
	float effective_rate = 0;
	float max_extrap_ms = 0;
	float volume = 1;
	float rate = 1;
	uint32_t status = uint32_t(Status::Stopped);
	uint32_t stop_generation = 0;
	uint8_t looping = 0;
	uint8_t clip_failed = 0;
};

struct Telemetry {
	std::atomic<uint64_t> seq{0};
	std::atomic<double> length_ms{0};
	std::atomic<double> anchor_ms{0};
	std::atomic<int64_t> anchor_qpc{0};
	std::atomic<float> effective_rate{0};
	std::atomic<float> max_extrap_ms{0};
	std::atomic<float> volume{1};
	std::atomic<float> rate{1};
	std::atomic<uint32_t> status{uint32_t(Status::Stopped)};
	std::atomic<uint32_t> stop_generation{0};
	std::atomic<uint8_t> looping{0};
	std::atomic<uint8_t> clip_failed{0};

	void write(const TelemetrySnapshot &s) noexcept
	{
		uint64_t current_seq = seq.load(std::memory_order_relaxed);
		seq.store(current_seq + 1, std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_release);
		length_ms.store(s.length_ms, std::memory_order_relaxed);
		anchor_ms.store(s.anchor_ms, std::memory_order_relaxed);
		anchor_qpc.store(s.anchor_qpc, std::memory_order_relaxed);
		effective_rate.store(s.effective_rate, std::memory_order_relaxed);
		max_extrap_ms.store(s.max_extrap_ms, std::memory_order_relaxed);
		volume.store(s.volume, std::memory_order_relaxed);
		rate.store(s.rate, std::memory_order_relaxed);
		status.store(s.status, std::memory_order_relaxed);
		stop_generation.store(s.stop_generation, std::memory_order_relaxed);
		looping.store(s.looping, std::memory_order_relaxed);
		clip_failed.store(s.clip_failed, std::memory_order_relaxed);
		seq.store(current_seq + 2, std::memory_order_release);
	}

	TelemetrySnapshot read() const noexcept
	{
		TelemetrySnapshot s;
		for (;;) {
			uint64_t before = seq.load(std::memory_order_acquire);
			if (before & 1) {
				_mm_pause();
				continue;
			}
			s.length_ms = length_ms.load(std::memory_order_relaxed);
			s.anchor_ms = anchor_ms.load(std::memory_order_relaxed);
			s.anchor_qpc = anchor_qpc.load(std::memory_order_relaxed);
			s.effective_rate = effective_rate.load(std::memory_order_relaxed);
			s.max_extrap_ms = max_extrap_ms.load(std::memory_order_relaxed);
			s.volume = volume.load(std::memory_order_relaxed);
			s.rate = rate.load(std::memory_order_relaxed);
			s.status = status.load(std::memory_order_relaxed);
			s.stop_generation = stop_generation.load(std::memory_order_relaxed);
			s.looping = looping.load(std::memory_order_relaxed);
			s.clip_failed = clip_failed.load(std::memory_order_relaxed);
			std::atomic_thread_fence(std::memory_order_acquire);
			if (seq.load(std::memory_order_relaxed) == before)
				return s;
		}
	}
};

struct Control {
	Edge edge;
	std::atomic<Stop> stopped{};
	std::atomic<uint64_t> condition{0};
	std::atomic<Levels> modulation{};
	std::atomic<unsigned> users{0};
	std::atomic<bool> preload_requested{false};
	Telemetry telemetry;
	std::atomic<Pulse> pulse{};

	Pulse latest(unsigned generation)
	{
		auto value = pulse.load();
		while (value.levels.rate && value.stops == generation) {
			if (value.live(generation, unsigned(GetTickCount64())))
				return value;
			if (pulse.compare_exchange_strong(value, {}))
				break;
		}
		return {};
	}

	void stop(unsigned duration)
	{
		condition.fetch_and(~uint64_t(1));
		auto before = stopped.load();
		while (!stopped.compare_exchange_weak(before, {before.count + 1, duration})) {}
	}
};

struct Request {
	unsigned index, stops;
	float gain;
	uint64_t time, condition = 0;
	float rate = 1;
	Levels modulation{};
	double start_ms = 0;
};

struct alignas(MEMORY_ALLOCATION_ALIGNMENT) Entry {
	SLIST_ENTRY link;
	Request request;
};

struct Session {
	Settings settings;
	std::vector<Sound> sounds;
	std::vector<Control> controls;
	std::array<Entry, 256> entries;
	SLIST_HEADER available, pending;
	HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	std::atomic<bool> cancelled{false}, running{false};
	std::atomic<bool> changed{true}, users_changed{false};
	std::atomic<unsigned> epoch{0};
	std::vector<unsigned> dynamic, active;
	std::atomic<uint64_t> last_frame{0};

	Session(Settings settings, std::vector<Sound> sounds)
		: settings(settings), sounds(std::move(sounds)), controls(this->sounds.size())
	{
		for (unsigned i = 0; i < this->sounds.size(); ++i) {
			if (this->sounds[i].dynamic && this->sounds[i].loop)
				dynamic.push_back(i);
			TelemetrySnapshot initial;
			initial.volume = this->sounds[i].levels.volume;
			initial.rate = this->sounds[i].levels.rate;
			controls[i].telemetry.write(initial);
		}
		InitializeSListHead(&available);
		InitializeSListHead(&pending);
		for (auto &entry : entries)
			InterlockedPushEntrySList(&available, &entry.link);
	}

	~Session()
	{
		if (wake)
			CloseHandle(wake);
	}

	void track(const Request &request)
	{
		auto &sound = sounds[request.index];
		if (!sound.dynamic || !sound.loop)
			return;
		auto &control = controls[request.index];
		if (control.users.fetch_add(1) == 0) {
			if (!request.condition && !(control.condition.load() & 1))
				control.modulation.store(request.modulation);
			users_changed = true;
		}
	}

	void untrack(const Request &request)
	{
		auto &sound = sounds[request.index];
		if (sound.dynamic && sound.loop && --controls[request.index].users == 0)
			users_changed = true;
	}

	bool valid(const Request &request)
	{
		auto &control = controls[request.index];
		if (cancelled || request.stops != control.stopped.load().count)
			return false;
		if (!request.condition)
			return true;
		if (sounds[request.index].compatible)
			return control.latest(request.stops).levels.rate > 0;
		return request.condition == control.condition;
	}
};

namespace {
// Each configuration owns its queue. A worker finishing an old decode has
// no route to a replacement configuration, even if indices are reused.
std::shared_ptr<Session> current;

struct Samples {
	std::unique_ptr<uint8_t[]> buffer;
	size_t bytes = 0;
	uint32_t loop_start = 0, loop_length = 0, source_rate = 0;

	uint8_t *allocate(WAVEFORMATEX format, size_t size)
	{
		bytes = size;
		buffer = std::make_unique_for_overwrite<uint8_t[]>(sizeof(format) + size);
		memcpy(buffer.get(), &format, sizeof(format));
		return buffer.get() + sizeof(format);
	}
};

int64_t qpc_now() noexcept
{
	LARGE_INTEGER value{};
	QueryPerformanceCounter(&value);
	return value.QuadPart;
}

double qpc_to_ms(int64_t delta) noexcept
{
	static const double scale = [] {
		LARGE_INTEGER freq{};
		QueryPerformanceFrequency(&freq);
		return freq.QuadPart ? 1000.0 / double(freq.QuadPart) : 0.0;
	}();
	return double(delta) * scale;
}

bool offset_to_sample(double start_ms, uint32_t sample_rate, size_t total_samples, uint32_t &sample) noexcept
{
	double pos = start_ms * double(sample_rate) / 1000.0;
	if (!(pos >= 0.0) || !(pos < double(total_samples)))
		return false;
	sample = uint32_t(pos);
	return true;
}

// XAudio2 rejects a buffer carrying a loop region when not looping, when the
// region extends past the audio data, or when PlayBegin starts at or past it.
void drop_unusable_loop_region(bool loop, uint32_t play_begin, size_t total_samples,
		UINT32 &loop_begin, UINT32 &loop_length) noexcept
{
	uint64_t loop_end = uint64_t(loop_begin) + loop_length;
	if (loop && loop_length && loop_end <= total_samples && play_begin < loop_end)
		return;
	loop_begin = 0;
	loop_length = 0;
}

size_t clip_limit(const Session &session)
{
	return (std::min)(session.settings.cache_bytes, size_t(32) << 20);
}

// S_FALSE delegates a format outside the direct reader to Media Foundation.
HRESULT read_wave(const FileContents &file, const Session &session, Samples &samples)
{
	struct { char id[4]; uint32_t size; char type[4]; } header;
	if (!file.read_into(reinterpret_cast<uint8_t*>(&header), 0, sizeof(header)))
		return E_INVALIDARG;
	if (memcmp(header.id, "RIFF", 4))
		return S_FALSE;
	const size_t end = size_t(header.size) + 8;
	if (memcmp(header.type, "WAVE", 4) || end > file.identity.size)
		return E_INVALIDARG;

	WAVEFORMATEXTENSIBLE wave{};
	auto &format = wave.Format;
	size_t data = 0, length = 0;
	bool have_format = false;
	bool have_wsmp = false, have_smpl = false;
	uint32_t wsmp_start = 0, wsmp_length = 0, smpl_start = 0, smpl_length = 0;
	for (size_t pos = sizeof(header); pos < end;) {
		if (session.cancelled)
			return E_ABORT;
		struct { char id[4]; uint32_t size; } chunk;
		if (end - pos < sizeof(chunk) || !file.read_into(reinterpret_cast<uint8_t*>(&chunk), pos, sizeof(chunk)))
			return E_INVALIDARG;
		pos += sizeof(chunk);
		if (chunk.size > end - pos)
			return E_INVALIDARG;
		// Some encoders omit the final alignment byte after an odd number of mono 8-bit samples.
		size_t padded = size_t(chunk.size) + (chunk.size & 1);
		if (padded > end - pos && memcmp(chunk.id, "data", 4))
			return E_INVALIDARG;
		if (!memcmp(chunk.id, "fmt ", 4)) {
			if (have_format || chunk.size < 16 || chunk.size == 17 ||
					!file.read_into(reinterpret_cast<uint8_t*>(&wave), pos, (std::min)(sizeof(wave), size_t(chunk.size))) ||
					(format.cbSize && sizeof(format) + format.cbSize > chunk.size))
				return E_INVALIDARG;
			have_format = true;
		} else if (!memcmp(chunk.id, "data", 4)) {
			if (data)
				return S_FALSE;
			data = pos;
			length = chunk.size;
		} else if (!memcmp(chunk.id, "wsmp", 4) && !have_wsmp && chunk.size >= 20) {
			struct {
				uint32_t cbSize;
				uint16_t usUnityNote;
				int16_t sFineTune;
				int32_t lAttenuation;
				uint32_t fulOptions;
				uint32_t cSampleLoops;
			} dls{};
			static_assert(sizeof(dls) == 20);
			if (file.read_into(reinterpret_cast<uint8_t*>(&dls), pos, sizeof(dls)) &&
					dls.cbSize >= sizeof(dls) && dls.cbSize <= chunk.size &&
					dls.cSampleLoops <= (chunk.size - dls.cbSize) / 16) {
				for (uint32_t j = 0; j < dls.cSampleLoops; ++j) {
					struct { uint32_t cbSize, loopType, loopStart, loopLength; } loop{};
					static_assert(sizeof(loop) == 16);
					if (!file.read_into(reinterpret_cast<uint8_t*>(&loop),
							pos + dls.cbSize + size_t(j) * sizeof(loop), sizeof(loop)))
						break;
					if (loop.loopType == 0 || loop.loopType == 1) {
						wsmp_start = loop.loopStart;
						wsmp_length = loop.loopLength;
						have_wsmp = true;
						break;
					}
				}
			}
		} else if (!memcmp(chunk.id, "smpl", 4) && !have_smpl && chunk.size >= 36) {
			uint32_t smpl[9]{};
			if (file.read_into(reinterpret_cast<uint8_t*>(smpl), pos, sizeof(smpl))) {
				uint32_t loop_count = smpl[7];
				if (loop_count <= (chunk.size - 36) / 24) {
					for (uint32_t j = 0; j < loop_count; ++j) {
						uint32_t loop[6]{};
						if (!file.read_into(reinterpret_cast<uint8_t*>(loop),
								pos + 36 + size_t(j) * sizeof(loop), sizeof(loop)))
							break;
						if (loop[1] == 0 && loop[3] >= loop[2]) {
							uint64_t loop_len = uint64_t(loop[3]) - loop[2] + 1;
							if (loop_len <= UINT32_MAX) {
								smpl_start = loop[2];
								smpl_length = uint32_t(loop_len);
								have_smpl = true;
								break;
							}
						}
					}
				}
			}
		}
		pos += padded;
	}
	if (!have_format || !length || !format.nChannels || !format.nSamplesPerSec || !format.nBlockAlign)
		return E_INVALIDARG;
	samples.source_rate = format.nSamplesPerSec;
	if (have_wsmp) {
		samples.loop_start = wsmp_start;
		samples.loop_length = wsmp_length;
	} else if (have_smpl) {
		samples.loop_start = smpl_start;
		samples.loop_length = smpl_length;
	}
	if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
		if (format.cbSize < sizeof(wave) - sizeof(format))
			return E_INVALIDARG;
		if (wave.SubFormat == MFAudioFormat_PCM)
			format.wFormatTag = WAVE_FORMAT_PCM;
		else if (wave.SubFormat == MFAudioFormat_Float)
			format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
		else
			return S_FALSE;
		if (wave.Samples.wValidBitsPerSample > format.wBitsPerSample)
			return E_INVALIDARG;
		if (wave.Samples.wValidBitsPerSample && wave.Samples.wValidBitsPerSample != format.wBitsPerSample)
			return S_FALSE;
	}
	if (format.nChannels > 2 || (format.wFormatTag == WAVE_FORMAT_PCM
			? format.wBitsPerSample != 8 && format.wBitsPerSample != 16
			: format.wFormatTag != WAVE_FORMAT_IEEE_FLOAT || format.wBitsPerSample != 32))
		return S_FALSE;
	if (format.nSamplesPerSec < XAUDIO2_MIN_SAMPLE_RATE || format.nSamplesPerSec > XAUDIO2_MAX_SAMPLE_RATE ||
			format.nBlockAlign != format.nChannels * format.wBitsPerSample / 8 ||
			format.nAvgBytesPerSec != format.nBlockAlign * format.nSamplesPerSec || length % format.nBlockAlign)
		return E_INVALIDARG;
	if (length > clip_limit(session))
		return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
	format.cbSize = 0;
	return file.read_into(samples.allocate(format, length), data, length) ? S_OK : E_FAIL;
}

HRESULT decode(const std::wstring &path, const Session &session, Samples &samples)
{
	ComPtr<IMFSourceReader> reader;
	ComPtr<IMFMediaType> type;
	HRESULT hr = mf.CreateSourceReaderFromURL(path.c_str(), nullptr, &reader);
	constexpr DWORD audio = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
	if (FAILED(hr) || FAILED(hr = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
			FAILED(hr = reader->SetStreamSelection(audio, TRUE)) ||
			FAILED(hr = mf.CreateMediaType(&type)) ||
			FAILED(hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
			FAILED(hr = type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) ||
			FAILED(hr = reader->SetCurrentMediaType(audio, nullptr, type.Get())) ||
			FAILED(hr = reader->GetCurrentMediaType(audio, &type)))
		return hr;
	UINT32 channels, rate, bits;
	if (FAILED(hr = type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels)) ||
			FAILED(hr = type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate)) ||
			FAILED(hr = type->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits)))
		return hr;
	if (!channels || channels > 2 || rate < XAUDIO2_MIN_SAMPLE_RATE || rate > XAUDIO2_MAX_SAMPLE_RATE ||
			(bits != 8 && bits != 16 && bits != 24 && bits != 32))
		return E_INVALIDARG;
	if (samples.source_rate && samples.source_rate != rate) {
		samples.loop_start = 0;
		samples.loop_length = 0;
	}

	const size_t limit = clip_limit(session);
	std::vector<uint8_t> pcm;
	while (!session.cancelled) {
		DWORD flags = 0;
		ComPtr<IMFSample> sample;
		if (FAILED(hr = reader->ReadSample(audio, 0, nullptr, &flags, nullptr, &sample)))
			return hr;
		if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED))
			return E_FAIL;
		if (sample) {
			ComPtr<IMFMediaBuffer> buffer;
			DWORD size;
			if (FAILED(hr = sample->ConvertToContiguousBuffer(&buffer)) ||
					FAILED(hr = buffer->GetCurrentLength(&size)))
				return hr;
			if (size > limit - pcm.size())
				return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
			auto start = pcm.size();
			pcm.resize(start + size);
			BYTE *data;
			if (FAILED(hr = buffer->Lock(&data, nullptr, nullptr)))
				return hr;
			if (size)
				memcpy(pcm.data() + start, data, size);
			buffer->Unlock();
		}
		if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
			break;
	}
	if (session.cancelled)
		return E_ABORT;
	WORD stride = WORD(channels * bits / 8);
	if (pcm.empty() || pcm.size() % stride)
		return E_INVALIDARG;
	auto *data = samples.allocate({WAVE_FORMAT_PCM, WORD(channels), rate, rate * stride, stride, WORD(bits), 0}, pcm.size());
	memcpy(data, pcm.data(), pcm.size());
	return S_OK;
}

struct Clip {
	std::wstring path;
	Clip *source = this;
	double length_ms = 0;
	std::list<Clip*>::iterator position;
	bool failed = false, queued = false, preload = false;
	std::shared_ptr<DirectX::SoundEffect> effect;
};

struct FileHash {
	size_t operator()(const FileIdentity &file) const noexcept
	{
		return file.index ^ file.volume ^ file.size ^ file.write_time;
	}
};

struct Decoder {
	Session &session;
	Clip *clip = nullptr;
	Samples samples;
	Clip *alias = nullptr;
	std::unordered_map<FileIdentity, Clip*, FileHash> identities;
	HRESULT result = E_PENDING;
	std::atomic<bool> done{false};
	PTP_WORK work = CreateThreadpoolWork(run, this, nullptr);

	HRESULT load()
	{
		alias = nullptr;
		samples = {};
		FileContents file;
		if (!file.open(clip->path.c_str()))
			return HRESULT_FROM_WIN32(file.error);
		if (file.identity.index) {
			auto *source = identities.try_emplace(file.identity, clip).first->second;
			if (source != clip) {
				alias = source;
				return S_OK;
			}
		}
		if (auto extension = wcsrchr(clip->path.c_str(), L'.'); extension && !_wcsicmp(extension, L".wav")) {
			auto hr = read_wave(file, session, samples);
			if (hr != S_FALSE)
				return hr;
		}
		InitOnceExecuteOnce(&mf_once, load_media_foundation, nullptr, nullptr);
		auto hr = mf.audio_available ? mf.Startup(MF_VERSION, MFSTARTUP_NOSOCKET) : E_NOTIMPL;
		if (FAILED(hr))
			return hr;
		try {
			hr = decode(clip->path, session, samples);
		} catch (...) {
			hr = E_FAIL;
		}
		mf.Shutdown();
		return hr;
	}

	static void CALLBACK run(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK)
	{
		auto &job = *static_cast<Decoder*>(context);
		bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
		try {
			job.result = job.load();
		} catch (...) {
			job.result = E_FAIL;
		}
		if (com)
			CoUninitialize();
		job.done.store(true);
		SetEvent(job.session.wake);
	}

	~Decoder()
	{
		if (work) {
			WaitForThreadpoolWorkCallbacks(work, TRUE);
			CloseThreadpoolWork(work);
		}
	}
};

struct DestroySource {
	void operator()(IXAudio2SourceVoice *voice) const noexcept { voice->DestroyVoice(); }
};

struct Ramp {
	float from, target;
	uint64_t start = 0;
	unsigned duration = 0;

	float at(uint64_t now) const
	{
		if (now - start >= duration)
			return target;
		return std::lerp(from, target, float(now - start) / duration);
	}

	float follow(float value, unsigned ms, uint64_t now)
	{
		if (value != target)
			*this = {at(now), value, now, ms};
		return at(now);
	}
};

static Levels combine(const Sound &sound, const Request &request, Levels modulation)
{
	return {
		std::clamp(sound.levels.volume * modulation.volume * request.gain, 0.f, 4.f),
		std::clamp(sound.levels.rate * modulation.rate * request.rate, 0.05f, 8.f)
	};
}

struct Voice {
	Session &session;
	Request request;
	// XAudio2 reads the PCM until DestroyVoice returns.
	std::shared_ptr<DirectX::SoundEffect> effect;
	std::unique_ptr<IXAudio2SourceVoice, DestroySource> source;
	Ramp volume, rate, envelope;
	float fade_from = 0;
	Levels applied;
	uint64_t last;
	uint32_t sample_rate = 0;
	uint64_t last_samples = 0;
	double start_ms = 0;
	double anchor_ms = 0;
	int64_t anchor_qpc = 0;
	double quantum_budget_ms = 10.0;
	bool loop = false;
	bool fading = false;
	bool finished = false;

	Voice(Session &session, Request request, const std::shared_ptr<DirectX::SoundEffect> &effect,
			std::unique_ptr<IXAudio2SourceVoice, DestroySource> source, Levels initial, uint64_t now,
			uint32_t sample_rate, double start_ms, int64_t start_qpc)
		: session(session), request(request), effect(effect), source(std::move(source)),
		  volume{initial.volume, initial.volume}, rate{initial.rate, initial.rate},
		  envelope{0, 1, now, session.sounds[request.index].fade_in}, applied(initial), last(now),
		  sample_rate(sample_rate),
		  start_ms(start_ms), anchor_ms(start_ms), anchor_qpc(start_qpc),
		  loop(session.sounds[request.index].loop)
	{
		auto &sound = session.sounds[request.index];
		if (sound.fade_in || (sound.compatible && sound.loop && sound.fade_ms))
			applied.volume = 0;
		session.track(request);
	}

	~Voice()
	{
		session.untrack(request);
	}

	bool update(uint64_t now)
	{
		XAUDIO2_VOICE_STATE state{};
		source->GetState(&state, 0);
		if (!state.BuffersQueued) {
			finished = !loop;
			return false;
		}
		int64_t qpc = qpc_now();
		if (state.SamplesPlayed != last_samples) {
			last_samples = state.SamplesPlayed;
			anchor_ms = start_ms + double(last_samples) * 1000.0 / sample_rate;
			anchor_qpc = qpc;
			quantum_budget_ms = 10.0;
		}

		auto &sound = session.sounds[request.index];
		auto &control = session.controls[request.index];
		auto stop = control.stopped.load();
		bool stopped = stop.count != request.stops;
		Levels next = applied;
		if (stopped || (!sound.compatible && request.condition && request.condition != control.condition)) {
			unsigned duration = stopped ? stop.duration : sound.fade_out;
			if (!duration)
				return false;
			if (!fading || now + duration < envelope.start + envelope.duration) {
				envelope = {applied.volume, 0, now, duration};
				fading = true;
			}
			next.volume = envelope.at(now);
			if (next.volume <= 0)
				return false;
		} else if (sound.compatible && sound.loop) {
			auto pulse = control.pulse.load();
			now = GetTickCount64();
			bool live = pulse.live(request.stops, unsigned(now));
			uint64_t elapsed = now - last;
			if (!live && pulse.levels.rate && pulse.stops == request.stops) {
				// A late update may span both the hold interval and the fade.
				elapsed = (std::min)(elapsed, uint64_t(unsigned(now) - pulse.time - 250));
				control.pulse.compare_exchange_strong(pulse, {});
			}
			float target = live ? pulse.levels.volume : 0;
			float step = sound.fade_ms > 0 ? elapsed / sound.fade_ms : 4.f;
			next.volume = std::clamp(target, applied.volume - step, applied.volume + step);
			if (live)
				next.rate = pulse.levels.rate;
			else if (next.volume <= 0)
				return false;
		} else if (sound.fade_in || (sound.loop && (sound.dynamic || sound.fade_out))) {
			auto levels = combine(sound, request, sound.dynamic && sound.loop
				? control.modulation.load() : request.modulation);
			next.volume = std::lerp(fade_from, volume.follow(levels.volume, sound.smooth, now), envelope.at(now));
			next.rate = rate.follow(levels.rate, sound.smooth, now);
		}
		last = now;
		if (next.volume != applied.volume && FAILED(source->SetVolume(next.volume)))
			return false;
		if (next.rate != applied.rate) {
			if (FAILED(source->SetFrequencyRatio(next.rate)))
				return false;
			double dt = std::clamp(qpc_to_ms(qpc - anchor_qpc), 0.0, quantum_budget_ms);
			anchor_ms += dt * double(applied.rate);
			anchor_qpc = qpc;
			quantum_budget_ms -= dt;
		}
		applied = next;
		return true;
	}
};

struct Channel {
	Clip *clip;
	uint64_t next_play = 0;
	uint64_t condition = 0, playing_loop = 0;
	uint32_t last_stop_gen = 0;
	bool start_failed = false;
	bool finished = false;
	bool published = false;
};

class Player final : private DirectX::IVoiceNotify {
	Session &session;
	DirectX::AudioEngine engine;
	std::unordered_map<std::wstring, Clip> files;
	std::vector<Channel> channels;
	std::vector<unsigned> automatic;
	std::list<Clip*> cache;
	size_t used = 0;
	std::list<Clip*> jobs, preloads;
	std::vector<Request> waiting;
	Decoder decoder;
	// Destroy voices before the decoder waits for an outstanding file read.
	std::list<Voice> voices;
	static constexpr DWORD loop_retry_ms = 100;
	uint64_t retry = 0, loop_retry = 0;
	bool blocked = false;

	void defer_loop(const Request &request, bool startup_failed = false)
	{
		if (!request.condition || !session.sounds[request.index].loop || !session.valid(request))
			return;
		channels[request.index].condition = 0;
		// A failed start may leave no voice to release and wake the loop scan.
		if (!startup_failed)
			blocked = true;
		else if (!loop_retry)
			loop_retry = GetTickCount64() + loop_retry_ms;
	}

	void schedule(Clip &clip, bool preload)
	{
		if (clip.effect || clip.failed)
			return;
		if (!clip.queued) {
			clip.queued = true;
			clip.preload = preload;
			auto &queue = preload ? preloads : jobs;
			clip.position = queue.insert(queue.end(), &clip);
		} else if (!preload && clip.preload) {
			jobs.splice(jobs.end(), preloads, clip.position);
			clip.preload = false;
		}
	}

	void publish_channel(unsigned index, const Voice *voice)
	{
		auto &channel = channels[index];
		auto &sound = session.sounds[index];
		auto &control = session.controls[index];
		uint32_t stops = control.stopped.load(std::memory_order_relaxed).count;
		if (!voice && stops != channel.last_stop_gen) {
			channel.finished = false;
			channel.start_failed = false;
			channel.last_stop_gen = stops;
		}

		TelemetrySnapshot snap;
		const auto &clip = *channel.clip->source;
		snap.length_ms = clip.length_ms;
		snap.clip_failed = clip.failed;
		snap.volume = sound.levels.volume;
		snap.rate = sound.levels.rate;
		snap.stop_generation = stops;
		if (voice) {
			snap.status = uint32_t(Status::Playing);
			snap.anchor_ms = voice->anchor_ms;
			snap.anchor_qpc = voice->anchor_qpc;
			snap.effective_rate = voice->applied.rate;
			snap.max_extrap_ms = float(voice->quantum_budget_ms);
			snap.volume = voice->applied.volume;
			snap.rate = voice->applied.rate;
			snap.stop_generation = voice->request.stops;
			snap.looping = voice->loop ? 1 : 0;
		} else if (clip.failed || channel.start_failed) {
			snap.status = uint32_t(Status::Failed);
		} else if (channel.finished) {
			snap.status = uint32_t(Status::Finished);
			// XAudio2 resets SamplesPlayed at XAUDIO2_END_OF_STREAM.
			snap.anchor_ms = clip.length_ms;
		}
		control.telemetry.write(snap);
	}

	void publish_all_telemetry()
	{
		for (const auto &voice : std::views::reverse(voices)) {
			auto index = voice.request.index;
			if (!std::exchange(channels[index].published, true))
				publish_channel(index, &voice);
		}
		for (unsigned i = 0; i < channels.size(); ++i) {
			if (!std::exchange(channels[i].published, false))
				publish_channel(i, nullptr);
		}
	}

	void finish()
	{
		auto &clip = *decoder.clip;
		decoder.clip = nullptr;
		clip.queued = false;
		auto samples = std::move(decoder.samples);
		if (FAILED(decoder.result)) {
			clip.failed = true;
			if (!session.cancelled)
				LogWarningW(L"Audio: cannot load %ls (0x%08x)\n", clip.path.c_str(), decoder.result);
			return;
		}
		if (decoder.alias) {
			clip.source = decoder.alias;
			schedule(*clip.source, false);
			return;
		}

		for (auto it = cache.begin(); used + samples.bytes > session.settings.cache_bytes && it != cache.end();) {
			auto *old = *it;
			if (old->effect.use_count() > 1) {
				++it;
				continue;
			}
			used -= old->effect->GetSampleSizeInBytes();
			old->effect.reset();
			it = cache.erase(it);
		}
		if (used + samples.bytes > session.settings.cache_bytes)
			return;
		auto *format = reinterpret_cast<const WAVEFORMATEX*>(samples.buffer.get());
		auto *data = samples.buffer.get() + sizeof(*format);
		uint64_t total_samples = format->nBlockAlign ? samples.bytes / format->nBlockAlign : 0;
		uint32_t loop_start = samples.loop_start, loop_length = samples.loop_length;
		if (!loop_length || uint64_t(loop_start) + loop_length > total_samples)
			loop_start = loop_length = 0;
		try {
			clip.effect = std::make_shared<DirectX::SoundEffect>(
					&engine, samples.buffer, format, data, samples.bytes, loop_start, loop_length);
			used += samples.bytes;
			clip.position = cache.insert(cache.end(), &clip);
			clip.length_ms = double(total_samples) * 1000.0 / format->nSamplesPerSec;
		} catch (const std::exception &error) {
			clip.failed = true;
			LogWarningW(L"Audio: invalid format %ls (%hs)\n", clip.path.c_str(), error.what());
		}
	}

	void play(const Request &request)
	{
		auto &channel = channels[request.index];
		auto &clip = *channel.clip->source;
		auto &sound = session.sounds[request.index];
		auto oldest = voices.end();
		unsigned count = 0;
		for (auto it = voices.begin(); it != voices.end(); ++it) {
			if (it->request.index != request.index || it->request.stops != request.stops)
				continue;
			if (it->request.condition != request.condition) {
				if (sound.loop && it->request.condition && request.condition) {
					it->request = request;
					it->fading = false;
					it->fade_from = it->applied.volume;
					it->envelope = {0, 1, GetTickCount64(), sound.fade_in};
					channel.playing_loop = request.condition;
					channel.next_play = request.time + sound.cooldown;
					return;
				}
				continue;
			}
			if (oldest == voices.end())
				oldest = it;
			++count;
		}
		if (count && sound.retrigger == Retrigger::Ignore)
			return;
		if (count && (sound.retrigger == Retrigger::Restart || count >= sound.instances))
			voices.erase(oldest);
		if (voices.size() >= session.settings.voices) {
			auto retiring = std::find_if(voices.begin(), voices.end(), [&](const Voice &voice) {
				if (voice.request.index == request.index)
					return !session.valid(voice.request);
				auto stop = session.controls[voice.request.index].stopped.load();
				return stop.count != voice.request.stops && !stop.duration;
			});
			if (retiring != voices.end())
				voices.erase(retiring);
			if (voices.size() >= session.settings.voices) {
				defer_loop(request);
				return;
			}
		}
		try {
			bool pulse = sound.compatible && sound.loop;
			auto &control = session.controls[request.index];
			auto modulation = sound.dynamic && sound.loop && (request.condition || control.users)
				? control.modulation.load() : request.modulation;
			const auto current_pulse = pulse ? control.latest(request.stops) : Pulse{};
			auto initial = pulse ? current_pulse.levels : combine(sound, request, modulation);
			if (pulse && !initial.volume)
				return;
			IXAudio2SourceVoice *source = nullptr;
			auto *output = engine.GetInterface();
			const auto *format = clip.effect->GetFormat();
			if (!output || !format || FAILED(output->CreateSourceVoice(&source, format, 0,
					pulse || (sound.loop && sound.dynamic) ? 8.f : (std::max)(1.f, initial.rate)))) {
				channel.start_failed = true;
				defer_loop(request, true);
				return;
			}
			std::unique_ptr<IXAudio2SourceVoice, DestroySource> owner(source);
			XAUDIO2_BUFFER buffer{};
			XAUDIO2_BUFFER_WMA wma{};
			clip.effect->FillSubmitBuffer(buffer, wma);
			buffer.Flags = XAUDIO2_END_OF_STREAM;
			buffer.LoopCount = sound.loop ? XAUDIO2_LOOP_INFINITE : 0;
			size_t total_samples = clip.effect->GetSampleDuration();
			const double start_ms = pulse ? current_pulse.start_ms : request.start_ms;
			double applied_start_ms = 0.0;
			if (start_ms != 0.0) {
				uint32_t begin = 0;
				if (offset_to_sample(start_ms, format->nSamplesPerSec, total_samples, begin)) {
					buffer.PlayBegin = begin;
					buffer.PlayLength = UINT32(total_samples - begin);
					applied_start_ms = double(begin) * 1000.0 / format->nSamplesPerSec;
				} else {
					LogInfoW(L"Audio: start offset %g ms is outside %ls, playing from the start\n",
							start_ms, clip.path.c_str());
				}
			}
			drop_unusable_loop_region(sound.loop, buffer.PlayBegin, total_samples,
					buffer.LoopBegin, buffer.LoopLength);
			float gain = sound.fade_in || (pulse && sound.fade_ms) ? 0 : initial.volume;
			if (FAILED(source->SetVolume(gain)) ||
					FAILED(source->SetFrequencyRatio(initial.rate)) ||
					FAILED(source->SubmitSourceBuffer(&buffer)) ||
					!session.valid(request) || FAILED(source->Start())) {
				channel.start_failed = true;
				defer_loop(request, true);
				return;
			}
			int64_t start_qpc = qpc_now();
			channel.start_failed = false;
			channel.finished = false;
			channel.last_stop_gen = request.stops;
			voices.emplace_back(session, request, clip.effect, std::move(owner), initial, GetTickCount64(),
					format->nSamplesPerSec, applied_start_ms, start_qpc);
			if (!request.condition || request.condition != channel.playing_loop)
				channel.next_play = request.time + sound.cooldown;
			if (request.condition && sound.loop)
				channel.playing_loop = request.condition;
			cache.splice(cache.end(), cache, clip.position);
		} catch (const std::exception &error) {
			channel.start_failed = true;
			LogInfoW(L"Audio: cannot play %ls (%hs)\n", clip.path.c_str(), error.what());
		}
	}

	void submit(const Request &request)
	{
		if (!session.valid(request))
			return;
		auto &channel = channels[request.index];
		auto &clip = *channel.clip->source;
		auto &sound = session.sounds[request.index];
		bool resuming = request.condition && request.condition == channel.playing_loop;
		if (clip.failed || (!resuming && sound.cooldown && request.time < channel.next_play))
			return;
		if (clip.effect) {
			play(request);
		} else {
			if (sound.retrigger != Retrigger::Overlap) {
				for (auto &pending : waiting) {
					if (pending.index != request.index || !session.valid(pending) ||
							pending.condition != request.condition)
						continue;
					if (sound.retrigger == Retrigger::Restart && request.time >= pending.time + sound.cooldown)
						pending = request;
					return;
				}
			}
			if (waiting.size() >= session.entries.size()) {
				defer_loop(request);
				return;
			}
			schedule(clip, false);
			waiting.push_back(request);
			session.track(request);
		}
	}

	void drain(bool ready)
	{
		// Windows interlocked lists are LIFO. Reverse the detached batch
		// before dispatch so independent producers share one FIFO order.
		SLIST_ENTRY *batch = nullptr;
		for (auto *item = InterlockedFlushSList(&session.pending); item;) {
			auto *next = item->Next;
			item->Next = batch;
			batch = item;
			item = next;
		}
		while (batch) {
			auto *item = CONTAINING_RECORD(batch, Entry, link);
			batch = batch->Next;
			if (ready)
				submit(item->request);
			InterlockedPushEntrySList(&session.available, &item->link);
		}
	}

	// AudioEngine tears down the master voice inside Update, before it returns false.
	void OnCriticalError() override
	{
		for (auto &voice : voices) {
			auto &channel = channels[voice.request.index];
			channel.finished = false;
			channel.last_stop_gen = session.controls[voice.request.index].stopped.load(std::memory_order_relaxed).count;
			defer_loop(voice.request);
		}
		voices.clear();
		publish_all_telemetry();
	}
	void OnReset() override {}
	void OnUpdate() override {}
	void OnTrim() override {}
	void OnBufferEnd() override {}
	void OnDestroyParent() noexcept override {}
	void OnDestroyEngine() noexcept override {}
	void GatherStatistics(DirectX::AudioStatistics &) const override {}

public:
	explicit Player(Session &session) : session(session), decoder{session}
	{
		engine.SetMasterVolume(session.settings.volume);
		for (unsigned i = 0; i < session.sounds.size(); ++i) {
			auto &sound = session.sounds[i];
			auto &clip = files[sound.path];
			clip.path = sound.path;
			if ((sound.trigger == Trigger::WhileTrue || sound.compatible) && sound.loop)
				automatic.push_back(i);
			channels.push_back({&clip});
			if (sound.preload || session.controls[i].preload_requested.load(std::memory_order_relaxed))
				schedule(clip, true);
		}
		engine.RegisterNotify(this, false);
	}

	~Player() override
	{
		for (auto &request : waiting)
			session.untrack(request);
		engine.UnregisterNotify(this, false, false);
	}

	void run()
	{
		if (!decoder.work)
			throw std::bad_alloc();
		while (!session.cancelled) {
			auto now = GetTickCount64();
			// Release the worker's DLL reference when the game stops presenting.
			if (now > session.last_frame.load() + 30000)
				break;
			if (!engine.Update()) {
				for (auto &request : waiting) {
					session.untrack(request);
					defer_loop(request);
				}
				waiting.clear();
				drain(false);
				if (now >= retry) {
					retry = now + 1000;
					try {
						if (engine.Reset())
							engine.SetMasterVolume(session.settings.volume);
					} catch (const std::exception &) {
						// An endpoint can disappear while XAudio2 is opening it.
					}
				}
				WaitForSingleObject(session.wake, 100);
				continue;
			}
			auto released = voices.remove_if([&](auto &voice) {
				if (voice.update(now))
					return false;
				auto &channel = channels[voice.request.index];
				channel.finished = voice.finished;
				channel.last_stop_gen = voice.finished ? voice.request.stops :
					session.controls[voice.request.index].stopped.load(std::memory_order_relaxed).count;
				defer_loop(voice.request);
				return true;
			});
			if (decoder.clip && decoder.done)
				finish();
			bool full = waiting.size() == session.entries.size();
			std::erase_if(waiting, [&](const Request &request) {
				if (session.valid(request)) {
					auto &clip = *channels[request.index].clip->source;
					if (clip.queued)
						return false;
					if (clip.effect)
						submit(request);
					else if (!clip.failed)
						defer_loop(request);
				}
				session.untrack(request);
				return true;
			});
			drain(true);
			if (session.changed.exchange(false) || retry || (loop_retry && now >= loop_retry) ||
					(blocked && (released || (full && waiting.size() < session.entries.size())))) {
				retry = loop_retry = 0;
				blocked = false;
				for (unsigned i = 0; i < channels.size(); ++i) {
					if (session.controls[i].preload_requested.load(std::memory_order_relaxed))
						schedule(*channels[i].clip->source, true);
				}
				for (auto index : automatic) {
					auto &channel = channels[index];
					auto &control = session.controls[index];
					unsigned stops = control.stopped.load().count;
					if (session.sounds[index].compatible) {
						if (control.latest(stops).levels.volume > 0)
							submit({index, stops, 1, now, 1});
						continue;
					}
					auto value = control.condition.load();
					if (std::exchange(channel.condition, value) != value && (value & 1))
						submit({index, stops, 1, now, value, 1, control.modulation.load()});
				}
			}
			publish_all_telemetry();
			if (!decoder.clip && (!jobs.empty() || !preloads.empty())) {
				auto &queue = jobs.empty() ? preloads : jobs;
				decoder.clip = queue.front();
				decoder.clip->preload = false;
				queue.pop_front();
				decoder.done = false;
				SubmitThreadpoolWork(decoder.work);
			}
			DWORD idle_wait = loop_retry ? loop_retry_ms : 250;
			WaitForSingleObject(session.wake, voices.empty() ? idle_wait : 10);
		}
	}
};

struct Worker {
	std::shared_ptr<Session> session;
	HMODULE module;

	static DWORD WINAPI run(void *data)
	{
		auto worker = std::unique_ptr<Worker>(static_cast<Worker*>(data));
		auto module = worker->module;
		auto &session = *worker->session;
		bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
		try {
			Player player(session);
			player.run();
		} catch (...) {
			LogWarningW(L"Audio: output initialization or playback failed\n");
			session.cancelled = true;
		}
		if (com)
			CoUninitialize();
		session.running = false;
		worker.reset();
		FreeLibraryAndExitThread(module, 0);
	}
};

void enqueue(Session &session, Request request)
{
	if (auto *link = InterlockedPopEntrySList(&session.available)) {
		auto *entry = CONTAINING_RECORD(link, Entry, link);
		entry->request = request;
		InterlockedPushEntrySList(&session.pending, link);
		SetEvent(session.wake);
	}
}
}

void Cancel()
{
	if (current) {
		current->cancelled = true;
		SetEvent(current->wake);
		current.reset();
	}
}

void StopAll()
{
	if (!current)
		return;
	++current->epoch;
	for (auto &control : current->controls)
		control.stop(0);
	current->users_changed = true;
	SetEvent(current->wake);
}

void Configure(Settings settings, std::vector<Sound> sounds)
{
	if (settings.enabled && !sounds.empty())
		current = std::make_shared<Session>(settings, std::move(sounds));
}

bool BeginFrame()
{
	if (!current || current->cancelled || !current->wake)
		return false;
	current->last_frame = GetTickCount64();
	if (current->running.exchange(true))
		return true;
	auto worker = std::make_unique<Worker>();
	current->changed = true;
	worker->session = current;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Worker::run), &worker->module)) {
		auto *context = worker.release();
		if (HANDLE thread = CreateThread(nullptr, 0, Worker::run, context, 0, nullptr)) {
			CloseHandle(thread);
			return true;
		}
		worker.reset(context);
		FreeLibrary(worker->module);
	}
	current->cancelled = true;
	return false;
}

bool Edge::fire(bool value, Trigger trigger, bool play_on_load, unsigned epoch)
{
	uint64_t next = (uint64_t(epoch) << 1) | uint64_t(value);
	if (previous.load(std::memory_order_relaxed) == next)
		return false;
	auto before = previous.exchange(next);
	if ((before >> 1) != epoch) {
		if (trigger != Trigger::WhileTrue && (!play_on_load || epoch))
			return false;
		before = 0;
	}
	return bool(before & 1) != value && (trigger == Trigger::Change || trigger == Trigger::WhileTrue ||
			(trigger == Trigger::Rising) == value);
}

Command::Command(unsigned index) : session(current), index(index) {}

void Command::play(float gain, bool draw, unsigned frame, float rate, Levels modulation, double start_ms)
{
	if (!session || session->cancelled || !std::isfinite(gain) || !std::isfinite(rate) ||
			!std::isfinite(modulation.volume) || !std::isfinite(modulation.rate))
		return;
	auto &control = session->controls[index];
	auto &sound = session->sounds[index];
	unsigned stops = control.stopped.load().count;
	gain = std::clamp(gain, 0.f, sound.compatible ? 4.f : 1.f);
	if (sound.compatible && sound.loop) {
		auto before = control.pulse.load();
		Pulse next{{gain, std::clamp(rate, 0.05f, 8.f)}, 0, stops};
		bool starting;
		do {
			next.time = unsigned(GetTickCount64());
			if (control.stopped.load().count != stops)
				return;
			starting = !before.live(stops, next.time) || !before.levels.volume;
			next.start_ms = starting ? start_ms : before.start_ms;
		} while (!control.pulse.compare_exchange_weak(before, next));
		if (gain && starting) {
			session->changed = true;
			SetEvent(session->wake);
		}
		return;
	}
	if (!gain)
		return;
	if (draw && session->sounds[index].once_per_frame) {
		uint64_t stamp = (uint64_t(stops) << 32) | frame;
		if (last_draw.load(std::memory_order_relaxed) == stamp || last_draw.exchange(stamp) == stamp)
			return;
	}
	enqueue(*session, {index, stops, gain, GetTickCount64(), 0, rate, modulation, start_ms});
}

Query::Query(unsigned index) : session(current), index(index) {}

float Query::read(Property property) const
{
	if (!session || session->cancelled)
		return 0;
	auto &control = session->controls[index];
	auto snap = control.telemetry.read();
	auto stop = control.stopped.load(std::memory_order_relaxed);
	bool hard_stopped = stop.count != snap.stop_generation && stop.duration == 0;

	switch (property) {
	case Property::Length:
		return float(snap.length_ms);
	case Property::Status:
		if (snap.clip_failed)
			return float(uint32_t(Status::Failed));
		if (hard_stopped)
			return float(uint32_t(Status::Stopped));
		return float(snap.status);
	case Property::Playing:
		if (snap.clip_failed || hard_stopped)
			return 0;
		return snap.status == uint32_t(Status::Playing) ? 1.f : 0.f;
	case Property::Position: {
		if (snap.clip_failed || hard_stopped)
			return 0;
		if (snap.status == uint32_t(Status::Finished))
			return float(snap.anchor_ms);
		if (snap.status != uint32_t(Status::Playing))
			return 0;
		double dt = std::clamp(qpc_to_ms(qpc_now() - snap.anchor_qpc), 0.0, double(snap.max_extrap_ms));
		double pos = snap.anchor_ms + dt * double(snap.effective_rate);
		if (!snap.looping && snap.length_ms > 0.0)
			pos = (std::min)(pos, snap.length_ms);
		return float(pos);
	}
	case Property::Volume:
		return hard_stopped ? session->sounds[index].levels.volume : snap.volume;
	case Property::Rate:
		return hard_stopped ? session->sounds[index].levels.rate : snap.rate;
	}
	return 0;
}

void Query::request_preload() const
{
	if (!session || session->cancelled)
		return;
	if (!session->controls[index].preload_requested.exchange(true)) {
		session->changed = true;
		SetEvent(session->wake);
	}
}

void Command::stop(unsigned duration)
{
	if (!session)
		return;
	auto &sound = session->sounds[index];
	session->controls[index].stop(duration == UINT32_MAX ? sound.fade_out : duration);
	if (sound.dynamic && sound.loop)
		session->users_changed = true;
	SetEvent(session->wake);
}

void Command::trigger(bool value, bool draw, unsigned frame, Levels modulation)
{
	if (session && edge.fire(value, Trigger::Rising, session->sounds[index].play_on_load, session->epoch.load()))
		play(1, draw, frame, 1, modulation);
}

std::span<const unsigned> ActiveModulations()
{
	if (current->users_changed.exchange(false)) {
		current->active.clear();
		for (auto i : current->dynamic)
			if (current->controls[i].users || (current->controls[i].condition.load() & 1))
				current->active.push_back(i);
	}
	return current->active;
}

void UpdateLevels(unsigned index, Levels value)
{
	if (std::isfinite(value.volume) && std::isfinite(value.rate))
		current->controls[index].modulation.store(value);
}

bool ConditionFired(unsigned index, bool value)
{
	auto &sound = current->sounds[index];
	return current->controls[index].edge.fire(value, sound.trigger, sound.play_on_load, current->epoch.load());
}

void UpdateCondition(unsigned index, bool value, Levels modulation)
{
	auto &sound = current->sounds[index];
	auto &control = current->controls[index];
	if (sound.trigger != Trigger::WhileTrue) {
		if (std::isfinite(modulation.volume) && std::isfinite(modulation.rate))
			enqueue(*current, {index, control.stopped.load().count, 1, GetTickCount64(), 0, 1, modulation});
		return;
	}
	uint64_t previous = control.condition;
	uint64_t condition = ((previous & ~uint64_t(1)) + 2) | uint64_t(value);
	if (value && (!std::isfinite(modulation.volume) || !std::isfinite(modulation.rate)))
		return;
	if (value && sound.loop)
		control.modulation.store(modulation);
	control.condition = condition;
	// Only loops represent persistent state. A one-shot entry must not be
	// replayed when a device reconnects or an idle worker starts again.
	if (sound.loop) {
		if (sound.dynamic)
			current->users_changed = true;
		current->changed = true;
	} else if (value) {
		enqueue(*current, {index, control.stopped.load().count, 1, GetTickCount64(), condition, 1, modulation});
		return;
	}
	SetEvent(current->wake);
}
}
