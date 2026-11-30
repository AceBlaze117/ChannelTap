// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace channeltap {

//---------------------------------------------------------------- queue
size_t StereoFifo::push (const float* L, const float* R, size_t n)
{
	n = (std::min) (n, space ());
	const uint64_t pos = w.load (std::memory_order_relaxed);
	for (size_t i = 0; i < n; ++i)
	{
		const size_t k = ((size_t)(pos + i) & (cap - 1)) * 2;
		data[k] = L[i];
		data[k + 1] = R[i];
	}
	w.store (pos + n, std::memory_order_release);
	return n;
}
size_t StereoFifo::pop (float* out, size_t n)
{
	n = (std::min) (n, available ());
	const uint64_t pos = r.load (std::memory_order_relaxed);
	for (size_t i = 0; i < n; ++i)
	{
		const size_t k = ((size_t)(pos + i) & (cap - 1)) * 2;
		out[2 * i] = data[k];
		out[2 * i + 1] = data[k + 1];
	}
	r.store (pos + n, std::memory_order_release);
	return n;
}
void StereoFifo::skipTo (size_t keep)
{
	const size_t a = available ();
	if (a > keep)
		r.store (r.load (std::memory_order_relaxed) + (a - keep), std::memory_order_release);
}

//---------------------------------------------------------------- WAV
namespace {

struct WavFile
{
	HANDLE h = INVALID_HANDLE_VALUE;
	Depth depth;
	uint32_t sr;
	uint64_t bytes = 0;
	uint32_t headerLen = 0;
	uint32_t seed = 0x12345678;

	int width () const { return depth == Depth::Int16 ? 2 : depth == Depth::Int24 ? 3 : 4; }

	bool put (const void* p, size_t n)
	{
		DWORD wr = 0;
		return n == 0 || (WriteFile (h, p, (DWORD)n, &wr, nullptr) && wr == n);
	}
	// Space for a ds64 chunk is reserved up front (as JUNK), so a file that passes 4 GB becomes RF64.
	bool header ()
	{
		std::vector<uint8_t> b;
		auto tag = [&] (const char* t) { b.insert (b.end (), t, t + 4); };
		auto u16 = [&] (uint32_t v) { b.push_back (v & 255); b.push_back ((v >> 8) & 255); };
		auto u32 = [&] (uint32_t v) { u16 (v & 0xffff); u16 (v >> 16); };
		auto u64 = [&] (uint64_t v) { u32 ((uint32_t)v); u32 ((uint32_t)(v >> 32)); };
		const bool flt = depth == Depth::Float32;
		const uint32_t align = width () * 2;
		const uint32_t fmtLen = flt ? 18 : 16;
		const uint32_t total = 12 + 36 + 8 + fmtLen + (flt ? 12 : 0) + 8;
		const uint64_t riff = total - 8 + bytes + (bytes & 1);
		const bool big = riff > 0xfffffff0ull;
		tag (big ? "RF64" : "RIFF"); u32 (big ? 0xffffffffu : (uint32_t)riff); tag ("WAVE");
		tag (big ? "ds64" : "JUNK"); u32 (28);
		u64 (big ? riff : 0); u64 (big ? bytes : 0); u64 (big ? bytes / align : 0); u32 (0);
		tag ("fmt "); u32 (fmtLen); u16 (flt ? 3 : 1); u16 (2); u32 (sr); u32 (sr * align);
		u16 (align); u16 (width () * 8);
		if (flt) { u16 (0); tag ("fact"); u32 (4); u32 ((uint32_t)(std::min<uint64_t>) (bytes / align, 0xffffffffu)); }
		tag ("data"); u32 (big ? 0xffffffffu : (uint32_t)bytes);
		headerLen = (uint32_t)b.size ();
		LARGE_INTEGER zero {}, end {};
		if (!SetFilePointerEx (h, zero, nullptr, FILE_BEGIN) || !put (b.data (), b.size ()))
			return false;
		return SetFilePointerEx (h, end, nullptr, FILE_END) != 0;
	}
	float rnd ()
	{
		seed = seed * 1664525u + 1013904223u;
		return (float)(seed >> 8) / 16777216.f;
	}
	bool write (const float* x, size_t frames)
	{
		const size_t n = frames * 2;
		std::vector<uint8_t> b (n * width ());
		uint8_t* p = b.data ();
		auto store = [&] (double v, double scale, int w) {
			v = std::isfinite (v) ? std::floor (v + 0.5) : 0.0;
			v = (std::min) ((std::max) (v, -scale), scale - 1);
			const int64_t s = (int64_t)v;
			for (int i = 0; i < w; ++i) *p++ = (uint8_t)(s >> (8 * i));
		};
		for (size_t i = 0; i < n; ++i)
		{
			switch (depth)
			{
				case Depth::Int16: store (x[i] * 32768.0 + (rnd () - rnd ()), 32768.0, 2); break; // TPDF dither
				case Depth::Int24: store (x[i] * 8388608.0, 8388608.0, 3); break;
				case Depth::Int32: store (x[i] * 2147483648.0, 2147483648.0, 4); break;
				case Depth::Float32: memcpy (p, &x[i], 4); p += 4; break;
			}
		}
		if (!put (b.data (), b.size ()))
			return false;
		bytes += b.size ();
		return true;
	}
};

std::wstring fmtSeconds (const wchar_t* f, double s)
{
	wchar_t t[96];
	swprintf_s (t, f, s);
	return t;
}

template <class T> struct Com
{
	T* p = nullptr;
	~Com () { if (p) p->Release (); }
	T* operator-> () { return p; }
	T** operator& () { return &p; }
};

} // namespace

//---------------------------------------------------------------- device list
std::vector<DeviceInfo> listDevices ()
{
	std::vector<DeviceInfo> out;
	const HRESULT co = CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED);
	{
		Com<IMMDeviceEnumerator> en;
		Com<IMMDeviceCollection> col;
		UINT n = 0;
		if (SUCCEEDED (CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator), (void**)&en)) &&
		    SUCCEEDED (en->EnumAudioEndpoints (eRender, DEVICE_STATE_ACTIVE, &col)) && SUCCEEDED (col->GetCount (&n)))
		{
			for (UINT i = 0; i < n; ++i)
			{
				Com<IMMDevice> d;
				Com<IPropertyStore> ps;
				LPWSTR id = nullptr;
				if (FAILED (col->Item (i, &d)) || FAILED (d->GetId (&id)))
					continue;
				DeviceInfo info {id, id};
				CoTaskMemFree (id);
				PROPVARIANT v;
				PropVariantInit (&v);
				if (SUCCEEDED (d->OpenPropertyStore (STGM_READ, &ps)) && SUCCEEDED (ps->GetValue (PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
					info.name = v.pwszVal;
				PropVariantClear (&v);
				out.push_back (info);
			}
		}
	}
	if (SUCCEEDED (co))
		CoUninitialize ();
	return out;
}

//---------------------------------------------------------------- engine
Engine::Engine () : fifo (1u << 19) {}
Engine::~Engine () { stop (); }

Settings Engine::settings () const { std::lock_guard<std::mutex> g (lock); return cfg; }
void Engine::setSettings (const Settings& s) { std::lock_guard<std::mutex> g (lock); cfg = s; error.clear (); }
std::wstring Engine::currentFile () const { std::lock_guard<std::mutex> g (lock); return filePath; }
void Engine::fail (const std::wstring& t)
{
	std::lock_guard<std::mutex> g (lock);
	error = t;
	running = false;
}
void Engine::setSampleRate (double sr)
{
	if (sr == rate)
		return;
	if (running)
	{
		stop ();
		fail (L"Stopped: the sample rate changed");
	}
	rate = sr;
}

bool Engine::start ()
{
	stop ();
	const Settings s = settings ();
	{
		std::lock_guard<std::mutex> g (lock);
		error.clear ();
		filePath.clear ();
	}
	done = 0;
	lost = 0;
	quit = false;
	const uint32_t sr = (uint32_t)(rate + 0.5);
	if (s.mode == Mode::File)
	{
		if (s.path.empty ())
		{
			fail (L"Choose a file first");
			return false;
		}
		std::wstring stem = s.path, ext = L".wav";
		if (stem.size () > 4 && _wcsicmp (stem.c_str () + stem.size () - 4, L".wav") == 0)
			stem.resize (stem.size () - 4);
		HANDLE h = INVALID_HANDLE_VALUE;
		std::wstring name;
		DWORD err = 0;
		for (int take = 1; take < 10000; ++take)
		{
			wchar_t num[16] = L"";
			if (take > 1)
				swprintf_s (num, L"_%03d", take);
			name = stem + num + ext;
			h = CreateFileW (name.c_str (), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (h != INVALID_HANDLE_VALUE)
				break;
			err = GetLastError ();
			if (err != ERROR_FILE_EXISTS)
				break;
		}
		if (h == INVALID_HANDLE_VALUE)
		{
			fail (err == ERROR_FILE_EXISTS ? L"Too many takes with this name" : L"Cannot create the file");
			return false;
		}
		{
			std::lock_guard<std::mutex> g (lock);
			filePath = name;
		}
		deviceMode = false;
		fifo.skipTo (0);
		running = true;
		worker = std::thread (&Engine::fileThread, this, (void*)h, name, s.depth, sr);
	}
	else
	{
		deviceMode = true;
		fifo.skipTo (0);
		running = true;
		worker = std::thread (&Engine::deviceThread, this, s.deviceId, s.bufferMs, sr);
	}
	return true;
}

void Engine::stop ()
{
	running = false;
	quit = true;
	if (worker.joinable ())
		worker.join ();
}

void Engine::push (const float* L, const float* R, size_t n, bool offline)
{
	if (!running.load (std::memory_order_acquire))
		return;
	if (offline && deviceMode)
		return; // a faster-than-real-time render cannot be played
	size_t pos = 0;
	for (int wait = 0; pos < n; ++wait)
	{
		pos += fifo.push (L + pos, R + pos, n - pos);
		if (pos == n || !offline || wait > 5000 || !running)
			break;
		Sleep (1);
	}
	if (pos < n)
		lost += n - pos;
}

std::wstring Engine::status () const
{
	const Settings s = settings ();
	std::wstring err;
	{
		std::lock_guard<std::mutex> g (lock);
		err = error;
	}
	if (!err.empty ())
		return err;
	const double sec = rate > 0 ? (double)done.load () / rate : 0;
	std::wstring t;
	if (running)
		t = fmtSeconds (deviceMode ? L"Playing, %.1f s" : L"Recording, %.1f s written", sec);
	else if (done > 0)
		t = fmtSeconds (deviceMode ? L"Stopped, %.1f s played" : L"Stopped, %.1f s written", sec);
	else
		t = L"Stopped";
	if (lost > 0)
	{
		wchar_t b[64];
		swprintf_s (b, L"  (%llu samples lost!)", (unsigned long long)lost.load ());
		t += b;
	}
	return t;
}

void Engine::fileThread (void* handle, std::wstring, Depth depth, uint32_t sr)
{
	WavFile wav;
	wav.h = (HANDLE)handle;
	wav.depth = depth;
	wav.sr = sr;
	std::vector<float> buf (8192 * 2);
	bool ok = wav.header ();
	ULONGLONG lastHeader = GetTickCount64 ();
	while (ok)
	{
		const bool last = quit.load ();
		size_t got;
		while (ok && (got = fifo.pop (buf.data (), 8192)) > 0)
		{
			ok = wav.write (buf.data (), got);
			if (ok)
				done += got;
		}
		if (last)
			break;
		if (ok && GetTickCount64 () - lastHeader > 1000) // keeps the file usable if the host crashes
		{
			ok = wav.header ();
			lastHeader = GetTickCount64 ();
		}
		Sleep (5);
	}
	if (ok && (wav.bytes & 1))
		ok = wav.put ("\0", 1);
	if (ok)
		ok = wav.header ();
	CloseHandle (wav.h);
	if (!ok)
		fail (L"Write error (disk full?)");
}

void Engine::deviceThread (std::wstring id, int bufferMs, uint32_t sr)
{
	const HRESULT co = CoInitializeEx (nullptr, COINIT_MULTITHREADED);
	HANDLE ev = CreateEventW (nullptr, FALSE, FALSE, nullptr);
	{
		Com<IMMDeviceEnumerator> en;
		Com<IMMDevice> dev;
		Com<IAudioClient> ac;
		Com<IAudioRenderClient> rc;
		UINT32 size = 0;
		WAVEFORMATEX f {};
		f.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
		f.nChannels = 2;
		f.nSamplesPerSec = sr;
		f.wBitsPerSample = 32;
		f.nBlockAlign = 8;
		f.nAvgBytesPerSec = sr * 8;
		HRESULT hr = CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator), (void**)&en);
		if (SUCCEEDED (hr))
			hr = id.empty () ? en->GetDefaultAudioEndpoint (eRender, eConsole, &dev) : en->GetDevice (id.c_str (), &dev);
		if (SUCCEEDED (hr))
			hr = dev->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac);
		if (SUCCEEDED (hr)) // Windows converts to the device's own sample rate and format
			hr = ac->Initialize (AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 300000, 0, &f, nullptr);
		if (SUCCEEDED (hr)) hr = ac->SetEventHandle (ev);
		if (SUCCEEDED (hr)) hr = ac->GetBufferSize (&size);
		if (SUCCEEDED (hr)) hr = ac->GetService (__uuidof (IAudioRenderClient), (void**)&rc);
		if (SUCCEEDED (hr)) hr = ac->Start ();
		if (FAILED (hr))
			fail (L"Cannot open the output device");

		// The host and the device run on different clocks. The queue level steers a tiny
		// speed correction (at most 0.5 %), so the delay stays constant without clicks.
		const double target = (std::max) (1.0, bufferMs * sr / 1000.0);
		double level = target, phase = 0;
		float h[4][2] = {};
		bool waiting = true;
		std::vector<float> in;
		size_t inPos = 0, inLen = 0;
		in.resize (512 * 2);

		while (SUCCEEDED (hr) && !quit)
		{
			if (WaitForSingleObject (ev, 200) != WAIT_OBJECT_0)
			{
				UINT32 pad;
				hr = ac->GetCurrentPadding (&pad); // notices an unplugged device
				continue;
			}
			UINT32 pad = 0;
			if (FAILED (hr = ac->GetCurrentPadding (&pad))) break;
			const UINT32 n = size - pad;
			if (n == 0) continue;
			BYTE* p = nullptr;
			if (FAILED (hr = rc->GetBuffer (n, &p))) break;
			float* o = (float*)p;

			const size_t avail = fifo.available () + (inLen - inPos);
			if (avail > (size_t)(target * 4) + sr / 2)
				fifo.skipTo ((size_t)target);
			level += 0.02 * ((double)avail - level);
			const double adj = (std::min) ((std::max) ((level - target) / target * 0.01, -0.005), 0.005);
			if (waiting && avail >= (size_t)target)
			{
				waiting = false;
				level = target;
			}
			UINT32 i = 0;
			if (!waiting)
			{
				for (; i < n; ++i)
				{
					phase += 1.0 + adj;
					while (phase >= 1.0)
					{
						if (inPos == inLen)
						{
							inLen = fifo.pop (in.data (), 512);
							inPos = 0;
							if (inLen == 0) { waiting = true; break; }
						}
						memmove (h[0], h[1], sizeof (float) * 6);
						h[3][0] = in[2 * inPos];
						h[3][1] = in[2 * inPos + 1];
						++inPos;
						phase -= 1.0;
					}
					if (waiting) break;
					const float t = (float)phase;
					for (int c = 0; c < 2; ++c) // 4-point Hermite
					{
						const float a = h[0][c], b = h[1][c], d = h[2][c], e = h[3][c];
						const float c1 = 0.5f * (d - a);
						const float c2 = a - 2.5f * b + 2.f * d - 0.5f * e;
						const float c3 = 0.5f * (e - a) + 1.5f * (b - d);
						o[2 * i + c] = ((c3 * t + c2) * t + c1) * t + b;
					}
				}
				done += i;
			}
			for (; i < n; ++i)
				o[2 * i] = o[2 * i + 1] = 0.f;
			if (waiting)
				phase = 0;
			hr = rc->ReleaseBuffer (n, 0);
		}
		if (ac.p)
			ac->Stop ();
		if (FAILED (hr) && !quit)
		{
			std::lock_guard<std::mutex> g (lock);
			if (error.empty ())
				error = L"The output device stopped responding";
			running = false;
		}
	}
	CloseHandle (ev);
	if (SUCCEEDED (co))
		CoUninitialize ();
}

} // namespace channeltap
