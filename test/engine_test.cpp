// SPDX-License-Identifier: GPL-3.0-or-later
// Drives the engine directly. Usage: engine_test <empty temp folder> [nodevice | huge]
// The device test plays SILENCE on the default device.
#include "engine.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
using namespace channeltap;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { ++failures; printf ("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static void sleepMs (int ms) { std::this_thread::sleep_for (std::chrono::milliseconds (ms)); }
static FILE* openRead (const std::string& p)
{
#ifdef _WIN32
	const std::u16string w = toUtf16 (p);
	return _wfopen ((const wchar_t*)w.c_str (), L"rb");
#else
	return fopen (p.c_str (), "rb");
#endif
}
static std::vector<uint8_t> slurp (const std::string& p)
{
	std::vector<uint8_t> b;
	FILE* f = openRead (p);
	if (!f) return b;
	uint8_t t[65536];
	for (size_t n; (n = fread (t, 1, sizeof (t), f)) > 0;) b.insert (b.end (), t, t + n);
	fclose (f);
	return b;
}
static uint32_t u32 (const uint8_t* p) { uint32_t v; memcpy (&v, p, 4); return v; }
static uint16_t u16 (const uint8_t* p) { uint16_t v; memcpy (&v, p, 2); return v; }
static float sig (int i, int c) { return 0.5f * (float)sin (i * (c ? 0.031 : 0.057)); }

static void fileTest (const std::string& path, Depth d, int bits, int tag, double tol, bool offline)
{
	Engine e;
	e.setSampleRate (48000);
	Settings s;
	s.mode = Mode::File; s.depth = d; s.path = path;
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
		if (!offline) sleepMs (1);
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
			else if (bits == 24) v = ((int32_t)(((uint32_t)q[0] << 8) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 24)) >> 8) / 8388608.0;
			else v = (int32_t)u32 (q) / 2147483648.0;
			worst = (std::max) (worst, fabs (v - sig (i, c)));
		}
	CHECK (worst <= tol);
	printf ("file %d-bit tag %d offline %d: worst error %.3g\n", bits, tag, offline, worst);
}

// Feeds a sine through the drift correction and checks that it comes out continuous.
static void driftTest ()
{
	StereoFifo fifo (1u << 16);
	DriftReader r (fifo, 100, 48000);
	std::vector<float> l (480), out (2 * 490);
	double ph = 0, worst = 0, prev = 0;
	bool started = false;
	size_t real = 0;
	for (int k = 0; k < 3000; ++k) // host 480 frames per 10 ms, device takes 479 or 481: 0.2 % apart
	{
		for (auto& x : l) { x = (float)(0.5 * sin (ph)); ph += 0.05; }
		fifo.push (l.data (), l.data (), 480);
		const size_t n = k < 1500 ? 481 : 479;
		const size_t got = r.render (out.data (), n);
		real += got;
		if (got == n && !started && k > 20) { started = true; prev = out[0]; }
		if (started)
		{
			CHECK (got == n);
			for (size_t i = 0; i < n; ++i) { worst = (std::max) (worst, fabs (out[2 * i] - prev)); prev = out[2 * i]; }
		}
	}
	printf ("drift: largest step %.4f (sine alone 0.025), %zu frames\n", worst, real);
	CHECK (started && worst < 0.0262);
}

int main (int argc, char** argv)
{
	if (argc < 2) return 2;
	const std::string dir = argv[1], opt = argc > 2 ? argv[2] : "";
	if (opt == "huge") // writes a file over 4 GB, then checks the RF64 header
	{
		Engine e; Settings s; s.depth = Depth::Float32; s.path = dir + "/huge.wav"; e.setSettings (s); CHECK (e.start ());
		std::vector<float> z (65536, 0.1f);
		for (int i = 0; i < 8300; ++i) e.push (z.data (), z.data (), z.size (), true);
		e.stop ();
		uint8_t h[48] = {};
		FILE* fp = openRead (e.currentFile ());
		CHECK (fp != nullptr);
		if (fp) { CHECK (fread (h, 1, 48, fp) == 48); fclose (fp); }
		uint64_t riff, data; memcpy (&riff, h + 20, 8); memcpy (&data, h + 28, 8);
		CHECK (!memcmp (h, "RF64", 4) && !memcmp (h + 12, "ds64", 4));
		CHECK (data == 8300ull * 65536 * 8); CHECK (riff == data + 86); CHECK (e.framesLost () == 0);
		printf ("huge: %llu bytes of audio, failures %d\n", (unsigned long long)data, failures);
		return failures != 0;
	}
	CHECK (toUtf8 (toUtf16 ("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5")) == "a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5");
	CHECK (toUtf16 ("\xF0\x9F\x8E\xB5") == u"\xD83C\xDFB5");
	toUtf16 ("\xFF\xC3\xE2\x82"); // broken text must not crash
	fileTest (dir + "/t16.wav", Depth::Int16, 16, 1, 2.0 / 32768, false);
	fileTest (dir + "/t24.wav", Depth::Int24, 24, 1, 1.0 / 8388608, false);
	fileTest (dir + "/t32.wav", Depth::Int32, 32, 1, 1.0 / 2147483648.0, false);
	fileTest (dir + "/f32.wav", Depth::Float32, 32, 3, 0, false);
	fileTest (dir + "/f32.WAV", Depth::Float32, 32, 3, 0, true); // same name again: must become a numbered take
	CHECK (slurp (dir + "/f32_002.wav").size () > 100);
	fileTest (dir + "/n\xC3\xA4me \xE2\x82\xAC", Depth::Int24, 24, 1, 1.0 / 8388608, true); // non-English name, no extension
	driftTest ();
	{ // offline, far faster than the disk thread polls, more than the queue holds
		Engine e; Settings s; s.depth = Depth::Float32; s.path = dir + "/big.wav";
		e.setSettings (s); CHECK (e.start ());
		std::vector<float> z (4096, 0.25f);
		for (int i = 0; i < 1000; ++i) e.push (z.data (), z.data (), 4096, true);
		e.stop ();
		CHECK (e.framesLost () == 0 && e.framesDone () == 4096000);
	}
	{ // errors
		Engine e; CHECK (!e.start ()); printf ("no file: %s\n", e.status ().c_str ());
		Settings s; s.path = dir + "/missing/x.wav"; e.setSettings (s);
		CHECK (!e.start ()); printf ("bad path: %s\n", e.status ().c_str ());
		s.mode = Mode::Device; s.deviceId = "nonsense"; e.setSettings (s);
		e.start (); sleepMs (2000); CHECK (!e.isRunning ()); printf ("bad device: %s\n", e.status ().c_str ());
	}
	{ // clipping must not wrap
		Engine e; Settings s; s.depth = Depth::Int24; s.path = dir + "/clip.wav"; e.setSettings (s); e.start ();
		float l[2] = {4.f, -4.f}; e.push (l, l, 2, true); e.stop ();
		auto b = slurp (e.currentFile ()); CHECK (b.size () > 12);
		if (b.size () > 12) { const uint8_t* q = &b[b.size () - 12]; CHECK (q[2] == 0x7f && q[8] == 0x80); }
	}
	if (opt == "nodevice") // for machines without audio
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
		const auto t0 = std::chrono::steady_clock::now ();
		const double secs = 6;
		double atHalf = 0; // a device may take a moment to start; after that it must run without gaps
		for (int k = 0; k < secs * 100;)
		{
			if (std::chrono::duration<double> (std::chrono::steady_clock::now () - t0).count () * 100 > k)
			{
				e.push (z.data (), z.data (), z.size (), false);
				++k;
				if (k == 300)
					atHalf = e.framesDone () / sr;
				if (k % 50 == 0)
					printf (" %.2f", e.framesDone () / sr); // progress every half second
			}
			else
				sleepMs (1);
		}
		const double played = e.framesDone () / sr;
		printf ("\ndevice %.0f Hz: played %.2f of %.0f s, lost %llu, status: %s\n", sr, played, secs, (unsigned long long)e.framesLost (), e.status ().c_str ());
		CHECK (e.isRunning ()); CHECK (played > secs - 2.6 && e.framesLost () == 0);
		CHECK (fabs (played - atHalf - secs / 2) < 0.15);
		e.stop ();
	}
	printf (failures ? "FAILED: %d\n" : "ALL PASSED\n", failures);
	return failures != 0;
}
