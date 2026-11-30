// SPDX-License-Identifier: GPL-3.0-or-later
// Device playback on macOS (Core Audio) and Linux (PulseAudio/PipeWire, ALSA) through miniaudio.
#include "engine.h"

#define MA_API static // keeps the library private to this file
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wunused-function"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#elif defined(_MSC_VER)
#pragma warning(disable : 4505)
#endif
#include "../third_party/miniaudio.h"

#include <chrono>

namespace channeltap {

namespace {

#if defined(__APPLE__)
const ma_backend kBackends[] = {ma_backend_coreaudio};
#elif defined(_WIN32) // only for testing this file on Windows; the plugin uses device_wasapi.cpp there
const ma_backend kBackends[] = {ma_backend_wasapi};
#else
const ma_backend kBackends[] = {ma_backend_pulseaudio, ma_backend_alsa};
#endif

struct Context
{
	ma_context c;
	bool ok;
	Context () { ok = ma_context_init (kBackends, sizeof (kBackends) / sizeof (kBackends[0]), nullptr, &c) == MA_SUCCESS; }
	~Context () { if (ok) ma_context_uninit (&c); }
	bool playback (ma_device_info*& list, ma_uint32& n)
	{
		return ok && ma_context_get_devices (&c, &list, &n, nullptr, nullptr) == MA_SUCCESS;
	}
	std::string idText (const ma_device_id& id) const
	{
		switch (c.backend)
		{
			case ma_backend_coreaudio: return std::string ("coreaudio:") + id.coreaudio;
			case ma_backend_pulseaudio: return std::string ("pulse:") + id.pulse;
			case ma_backend_alsa: return std::string ("alsa:") + id.alsa;
			case ma_backend_wasapi: return "wasapi:" + toUtf8 ((const char16_t*)id.wasapi);
			default: return {};
		}
	}
};

struct Player
{
	DriftReader* reader;
	std::atomic<uint64_t>* done;
};

void callback (ma_device* d, void* out, const void*, ma_uint32 n)
{
	auto* p = (Player*)d->pUserData;
	*p->done += p->reader->render ((float*)out, n);
}

} // namespace

std::vector<DeviceInfo> listDevices ()
{
	std::vector<DeviceInfo> out;
	Context ctx;
	ma_device_info* list = nullptr;
	ma_uint32 n = 0;
	if (ctx.playback (list, n))
		for (ma_uint32 i = 0; i < n; ++i)
			out.push_back ({ctx.idText (list[i].id), list[i].name});
	return out;
}

void Engine::deviceThread (std::string id, int bufferMs, uint32_t sr)
{
	Context ctx;
	ma_device_info* list = nullptr;
	ma_uint32 n = 0;
	const ma_device_id* chosen = nullptr;
	if (!id.empty () && ctx.playback (list, n))
		for (ma_uint32 i = 0; i < n && !chosen; ++i)
			if (ctx.idText (list[i].id) == id)
				chosen = &list[i].id;

	DriftReader reader (fifo, bufferMs, sr);
	Player player {&reader, &done};
	ma_device_config cfg = ma_device_config_init (ma_device_type_playback);
	cfg.playback.format = ma_format_f32;
	cfg.playback.channels = 2;
	cfg.playback.pDeviceID = chosen;
	cfg.sampleRate = sr; // miniaudio converts to the device's own rate and format
	cfg.periodSizeInMilliseconds = 10;
	cfg.dataCallback = callback;
	cfg.pUserData = &player;
	ma_device dev;
	if (!ctx.ok || (!id.empty () && !chosen) || ma_device_init (&ctx.c, &cfg, &dev) != MA_SUCCESS)
	{
		fail ("Cannot open the output device");
		return;
	}
	if (ma_device_start (&dev) != MA_SUCCESS)
		fail ("Cannot open the output device");
	else
		while (!quit)
		{
			if (ma_device_get_state (&dev) == ma_device_state_stopped)
			{
				fail ("The output device stopped responding");
				break;
			}
			std::this_thread::sleep_for (std::chrono::milliseconds (20));
		}
	ma_device_uninit (&dev);
}

} // namespace channeltap
