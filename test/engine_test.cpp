// SPDX-License-Identifier: GPL-3.0-or-later
// Drives the engine directly. Usage: engine_test <empty temp folder>
// Device test plays SILENCE on the default Windows device.
#include "engine.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
using namespace channeltap;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { ++failures; printf ("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static std::vector<uint8_t> slurp (const std::wstring& p)
{
	std::vector<uint8_t> b;
	FILE* f = nullptr;
	if (_wfopen_s (&f, p.c_str (), L"rb") || !f) return b;
	fseek (f, 0, SEEK_END); b.resize (ftell (f)); fseek (f, 0, SEEK_SET);
	fread (b.data (), 1, b.size (), f); fclose (f);
	return b;
}
static uint32_t u32 (const uint8_t* p) { uint32_t v; memcpy (&v, p, 4); return v; }
static uint16_t u16 (const uint8_t* p) { uint16_t v; memcpy (&v, p, 2); return v; }

static float sig (int i, int c) { return 0.5f * (float)sin (i * (c ? 0.031 : 0.057)); }

static void fileTest (const std::wstring& dir, Depth d, int bits, int tag, double tol, bool offline)
{
	Engine e;
	e.setSampleRate (48000);
	Settings s;
	s.mode = Mode::File; s.depth = d;
	s.path = dir + L"\\t" + std::to_wstring (bits) + L"_" + std::to_wstring (tag) + L".wav";
	e.setSettings (s);
	CHECK (e.start ());
	const int total = 48000 * 3 + 123;
	std::vector<float> L (480), R (480);
	for (int pos = 0; pos < total;)
	{
		int n = (std::min) (480, total - pos);
		for (int i = 0; i < n; ++i) { L[i] = sig (pos + i, 0); R[i] = sig (pos + i, 1); }
		e.push (L.data (), R.data (), n, offline);
		pos += n;
		if (!offline) Sleep (1);
	}
	e.stop ();
	CHECK (e.framesLost () == 0);
	CHECK (e.framesDone () == (uint64_t)total);
	auto b = slurp (e.currentFile ());
	CHECK (b.size () > 100);
	if (b.size () < 100) return;
	CHECK (!memcmp (&b[0], "RIFF", 4) && !memcmp (&b[8], "WAVE", 4));
	CHECK (u32 (&b[4]) == b.size () - 8);
	size_t p = 12, data = 0, dlen = 0;
	while (p + 8 <= b.size ())
	{
		uint32_t len = u32 (&b[p + 4]);
		if (!memcmp (&b[p], "fmt ", 4))
		{
			CHECK (u16 (&b[p + 8]) == tag); CHECK (u16 (&b[p + 10]) == 2);
			CHECK (u32 (&b[p + 12]) == 48000); CHECK (u16 (&b[p + 22]) == bits);
		}
		if (!memcmp (&b[p], "data", 4)) { data = p + 8; dlen = len; break; }
		p += 8 + len + (len & 1);
	}
	CHECK (data && dlen == (size_t)total * 2 * bits / 8);
	double worst = 0;
	for (int i = 0; data && i < total; ++i)
		for (int c = 0; c < 2; ++c)
		{
			const uint8_t* q = &b[data + ((size_t)i * 2 + c) * bits / 8];
			double v = 0;
			if (tag == 3) { float f; memcpy (&f, q, 4); v = f; }
			else if (bits == 16) v = (int16_t)u16 (q) / 32768.0;
			else if (bits == 24) v = ((int32_t)((q[0] << 8) | (q[1] << 16) | ((uint32_t)q[2] << 24)) >> 8) / 8388608.0;
			else v = (int32_t)u32 (q) / 2147483648.0;
			worst = (std::max) (worst, fabs (v - sig (i, c)));
		}
	CHECK (worst <= tol);
	printf ("file %d-bit tag %d offline %d: worst error %.3g\n", bits, tag, offline, worst);
}

int wmain (int argc, wchar_t** argv)
{
	if (argc < 2) return 2;
	std::wstring dir = argv[1];
	if (argc > 2 && !wcscmp (argv[2], L"huge")) // writes a file over 4 GB, then checks the RF64 header
	{
		Engine e; Settings s; s.depth = Depth::Float32; s.path = dir + L"\\huge.wav"; e.setSettings (s); CHECK (e.start ());
		std::vector<float> z (65536, 0.1f);
		for (int i = 0; i < 8300; ++i) e.push (z.data (), z.data (), z.size (), true);
		e.stop ();
		FILE* fp = nullptr; uint8_t h[48] = {}; _wfopen_s (&fp, e.currentFile ().c_str (), L"rb"); fread (h, 1, 48, fp); fclose (fp);
		uint64_t riff, data; memcpy (&riff, h + 20, 8); memcpy (&data, h + 28, 8);
		WIN32_FILE_ATTRIBUTE_DATA a; GetFileAttributesExW (e.currentFile ().c_str (), GetFileExInfoStandard, &a);
		const uint64_t size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
		CHECK (!memcmp (h, "RF64", 4) && !memcmp (h + 12, "ds64", 4)); CHECK (riff == size - 8); CHECK (data == 8300ull * 65536 * 8); CHECK (e.framesLost () == 0);
		printf ("huge: %llu bytes, failures %d\n", (unsigned long long)size, failures);
		return failures != 0;
	}
	fileTest (dir, Depth::Int16, 16, 1, 2.0 / 32768, false);
	fileTest (dir, Depth::Int24, 24, 1, 1.0 / 8388608, false);
	fileTest (dir, Depth::Int32, 32, 1, 1.0 / 2147483648.0, false);
	fileTest (dir, Depth::Float32, 32, 3, 0, false);
	fileTest (dir, Depth::Float32, 32, 3, 0, true); // same name again: must become a numbered take
	CHECK (GetFileAttributesW ((dir + L"\\t32_3_002.wav").c_str ()) != INVALID_FILE_ATTRIBUTES);
	{ // offline, far faster than the disk thread polls, more than the queue holds
		Engine e; Settings s; s.depth = Depth::Float32; s.path = dir + L"\\big.wav";
		e.setSettings (s); CHECK (e.start ());
		std::vector<float> z (4096, 0.25f);
		for (int i = 0; i < 1000; ++i) e.push (z.data (), z.data (), 4096, true);
		e.stop ();
		CHECK (e.framesLost () == 0 && e.framesDone () == 4096000);
	}
	{ // errors
		Engine e; CHECK (!e.start ()); wprintf (L"no file: %s\n", e.status ().c_str ());
		Settings s; s.path = dir + L"\\missing\\x.wav"; e.setSettings (s);
		CHECK (!e.start ()); wprintf (L"bad path: %s\n", e.status ().c_str ());
		s.mode = Mode::Device; s.deviceId = L"nonsense"; e.setSettings (s);
		e.start (); Sleep (500); CHECK (!e.isRunning ()); wprintf (L"bad device: %s\n", e.status ().c_str ());
	}
	{ // clipping must not wrap
		Engine e; Settings s; s.depth = Depth::Int24; s.path = dir + L"\\clip.wav"; e.setSettings (s); e.start ();
		float l[2] = {4.f, -4.f}; e.push (l, l, 2, true); e.stop ();
		auto b = slurp (e.currentFile ()); CHECK (b.size () > 12);
		if (b.size () > 12) { const uint8_t* q = &b[b.size () - 12]; CHECK (q[2] == 0x7f && q[8] == 0x80); }
	}
	if (argc > 2 && !wcscmp (argv[2], L"nodevice")) // for machines without audio
	{
		printf (failures ? "FAILED: %d\n" : "ALL PASSED (device test skipped)\n", failures);
		return failures != 0;
	}
	auto devs = listDevices ();
	printf ("devices: %zu\n", devs.size ());
	for (double sr : {44100.0, 48000.0, 96000.0})
	{
		Engine e; e.setSampleRate (sr);
		Settings s; s.mode = Mode::Device; s.bufferMs = 100; e.setSettings (s);
		CHECK (e.start ());
		std::vector<float> z ((size_t)(sr / 100), 0.f); // silence, 10 ms blocks paced by the clock
		LARGE_INTEGER f, t0, t; QueryPerformanceFrequency (&f); QueryPerformanceCounter (&t0);
		const double secs = 6;
		for (int k = 0; k < secs * 100;)
		{
			QueryPerformanceCounter (&t);
			if ((double)(t.QuadPart - t0.QuadPart) / f.QuadPart * 100 > k) { e.push (z.data (), z.data (), z.size (), false); ++k; }
			else Sleep (1);
		}
		const double played = e.framesDone () / sr;
		wprintf (L"device %.0f Hz: played %.2f of %.0f s, lost %llu, status: %s\n", sr, played, secs, e.framesLost (), e.status ().c_str ());
		CHECK (e.isRunning ()); CHECK (played > secs - 0.5 && e.framesLost () == 0);
		e.stop ();
	}
	printf (failures ? "FAILED: %d\n" : "ALL PASSED\n", failures);
	return failures != 0;
}
