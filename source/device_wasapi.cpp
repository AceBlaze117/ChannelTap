// SPDX-License-Identifier: GPL-3.0-or-later
// Device playback on Windows (WASAPI shared mode).
#include "engine.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>

namespace channeltap {

namespace {
template <class T> struct Com
{
	T* p = nullptr;
	~Com () { if (p) p->Release (); }
	T* operator-> () { return p; }
	T** operator& () { return &p; }
};
std::string narrow (LPCWSTR s) { return toUtf8 ((const char16_t*)s); }
} // namespace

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
				DeviceInfo info {narrow (id), narrow (id)};
				CoTaskMemFree (id);
				PROPVARIANT v;
				PropVariantInit (&v);
				if (SUCCEEDED (d->OpenPropertyStore (STGM_READ, &ps)) && SUCCEEDED (ps->GetValue (PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR)
					info.name = narrow (v.pwszVal);
				PropVariantClear (&v);
				out.push_back (info);
			}
		}
	}
	if (SUCCEEDED (co))
		CoUninitialize ();
	return out;
}

void Engine::deviceThread (std::string id, int bufferMs, uint32_t sr)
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
		const std::u16string wid = toUtf16 (id);
		HRESULT hr = CoCreateInstance (__uuidof (MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof (IMMDeviceEnumerator), (void**)&en);
		if (SUCCEEDED (hr))
			hr = id.empty () ? en->GetDefaultAudioEndpoint (eRender, eConsole, &dev) : en->GetDevice ((LPCWSTR)wid.c_str (), &dev);
		if (SUCCEEDED (hr))
			hr = dev->Activate (__uuidof (IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac);
		if (SUCCEEDED (hr)) // Windows converts to the device's own sample rate and format
			hr = ac->Initialize (AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 300000, 0, &f, nullptr);
		if (SUCCEEDED (hr)) hr = ac->SetEventHandle (ev);
		if (SUCCEEDED (hr)) hr = ac->GetBufferSize (&size);
		if (SUCCEEDED (hr)) hr = ac->GetService (__uuidof (IAudioRenderClient), (void**)&rc);
		if (SUCCEEDED (hr)) hr = ac->Start ();
		const bool opened = SUCCEEDED (hr);
		if (!opened)
			fail ("Cannot open the output device");

		DriftReader reader (fifo, bufferMs, sr);
		while (SUCCEEDED (hr) && !quit)
		{
			const bool signalled = WaitForSingleObject (ev, 200) == WAIT_OBJECT_0;
			UINT32 pad = 0;
			hr = ac->GetCurrentPadding (&pad); // also notices an unplugged device
			if (FAILED (hr) || !signalled || pad >= size)
				continue;
			const UINT32 n = size - pad;
			BYTE* p = nullptr;
			if (FAILED (hr = rc->GetBuffer (n, &p)))
				break;
			done += reader.render ((float*)p, n);
			hr = rc->ReleaseBuffer (n, 0);
		}
		if (ac.p)
			ac->Stop ();
		if (opened && FAILED (hr) && !quit)
			fail ("The output device stopped responding");
	}
	CloseHandle (ev);
	if (SUCCEEDED (co))
		CoUninitialize ();
}

} // namespace channeltap
