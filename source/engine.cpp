// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#include <share.h>
#endif

namespace channeltap {

using Clock = std::chrono::steady_clock;
static void sleepMs (int ms) { std::this_thread::sleep_for (std::chrono::milliseconds (ms)); }

//---------------------------------------------------------------- text
std::u16string toUtf16 (const std::string& s)
{
	std::u16string out;
	for (size_t i = 0; i < s.size ();)
	{
		const unsigned char c = (unsigned char)s[i++];
		const int extra = c < 0x80 ? 0 : c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : -1;
		if (extra < 0)
			continue; // stray continuation byte
		uint32_t v = extra == 0 ? c : c & (0x3f >> extra);
		int k = 0;
		for (; k < extra && i < s.size () && ((unsigned char)s[i] & 0xc0) == 0x80; ++k)
			v = (v << 6) | ((unsigned char)s[i++] & 0x3f);
		if (k < extra)
			v = 0xfffd;
		if (v >= 0x10000 && v <= 0x10ffff)
		{
			v -= 0x10000;
			out += (char16_t)(0xd800 + (v >> 10));
			out += (char16_t)(0xdc00 + (v & 0x3ff));
		}
		else
			out += (char16_t)(v > 0x10ffff ? 0xfffd : v);
	}
	return out;
}
std::string toUtf8 (const std::u16string& s)
{
	std::string out;
	for (size_t i = 0; i < s.size (); ++i)
	{
		uint32_t v = s[i];
		if (v >= 0xd800 && v < 0xdc00 && i + 1 < s.size () && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000)
			v = 0x10000 + ((v - 0xd800) << 10) + (s[++i] - 0xdc00);
		if (v < 0x80)
			out += (char)v;
		else if (v < 0x800)
		{
			out += (char)(0xc0 | (v >> 6));
			out += (char)(0x80 | (v & 0x3f));
		}
		else if (v < 0x10000)
		{
			out += (char)(0xe0 | (v >> 12));
			out += (char)(0x80 | ((v >> 6) & 0x3f));
			out += (char)(0x80 | (v & 0x3f));
		}
		else
		{
			out += (char)(0xf0 | (v >> 18));
			out += (char)(0x80 | ((v >> 12) & 0x3f));
			out += (char)(0x80 | ((v >> 6) & 0x3f));
			out += (char)(0x80 | (v & 0x3f));
		}
	}
	return out;
}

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

//---------------------------------------------------------------- device reader
DriftReader::DriftReader (StereoFifo& f, int bufferMs, uint32_t sr)
: fifo (f), rate (sr), target ((std::max) (1.0, bufferMs * (double)sr / 1000.0)), level (target), in (512 * 2)
{
}
size_t DriftReader::render (float* o, size_t n)
{
	const size_t avail = fifo.available () + (inLen - inPos);
	if (avail > (size_t)(target * 4) + rate / 2)
		fifo.skipTo ((size_t)target);
	level += 0.02 * ((double)avail - level);
	const double adj = (std::min) ((std::max) ((level - target) / target * 0.01, -0.005), 0.005);
	if (waiting && avail >= (size_t)target)
	{
		waiting = false;
		level = target;
	}
	size_t i = 0;
	for (; !waiting && i < n; ++i)
	{
		phase += 1.0 + adj;
		while (phase >= 1.0)
		{
			if (inPos == inLen)
			{
				inLen = fifo.pop (in.data (), 512);
				inPos = 0;
				if (inLen == 0)
				{
					waiting = true;
					break;
				}
			}
			memmove (h[0], h[1], sizeof (float) * 6);
			h[3][0] = in[2 * inPos];
			h[3][1] = in[2 * inPos + 1];
			++inPos;
			phase -= 1.0;
		}
		if (waiting)
			break;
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
	const size_t real = i;
	for (; i < n; ++i)
		o[2 * i] = o[2 * i + 1] = 0.f;
	if (waiting)
		phase = 0;
	return real;
}

//---------------------------------------------------------------- WAV
namespace {

// Opens a file that must not exist yet.
FILE* createNew (const std::string& path, bool& exists)
{
	errno = 0;
#ifdef _WIN32
	const std::u16string p = toUtf16 (path);
	FILE* f = _wfsopen ((const wchar_t*)p.c_str (), L"w+bx", _SH_DENYWR);
#else
	FILE* f = fopen (path.c_str (), "w+bx");
#endif
	exists = !f && errno == EEXIST;
	return f;
}

struct WavFile
{
	FILE* f = nullptr;
	Depth depth = Depth::Int24;
	uint32_t sr = 44100;
	uint64_t bytes = 0;
	uint32_t seed = 0x12345678;
	std::vector<uint8_t> buf;

	int width () const { return depth == Depth::Int16 ? 2 : depth == Depth::Int24 ? 3 : 4; }
	bool put (const void* p, size_t n) { return n == 0 || fwrite (p, 1, n, f) == n; }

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
		if (flt)
		{
			u16 (0);
			tag ("fact"); u32 (4); u32 ((uint32_t)(std::min<uint64_t>) (bytes / align, 0xffffffffu));
		}
		tag ("data"); u32 (big ? 0xffffffffu : (uint32_t)bytes);
		return fseek (f, 0, SEEK_SET) == 0 && put (b.data (), b.size ()) && fseek (f, 0, SEEK_END) == 0 && fflush (f) == 0;
	}
	float rnd ()
	{
		seed = seed * 1664525u + 1013904223u;
		return (float)(seed >> 8) / 16777216.f;
	}
	bool write (const float* x, size_t frames)
	{
		const size_t n = frames * 2;
		buf.resize (n * width ());
		uint8_t* p = buf.data ();
		auto store = [&] (double v, double scale, int w) {
			v = std::isfinite (v) ? std::floor (v + 0.5) : 0.0;
			v = (std::min) ((std::max) (v, -scale), scale - 1);
			const int64_t s = (int64_t)v;
			for (int i = 0; i < w; ++i)
				*p++ = (uint8_t)(s >> (8 * i));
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
		if (!put (buf.data (), buf.size ()))
			return false;
		bytes += buf.size ();
		return true;
	}
};

std::string fmtSeconds (const char* f, double s)
{
	char t[96];
	snprintf (t, sizeof (t), f, s);
	return t;
}

} // namespace

//---------------------------------------------------------------- engine
Engine::Engine () : fifo (1u << 19) {}
Engine::~Engine () { stop (); }

Settings Engine::settings () const { std::lock_guard<std::mutex> g (lock); return cfg; }
void Engine::setSettings (const Settings& s) { std::lock_guard<std::mutex> g (lock); cfg = s; error.clear (); }
std::string Engine::currentFile () const { std::lock_guard<std::mutex> g (lock); return filePath; }
void Engine::fail (const std::string& t)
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
		fail ("Stopped: the sample rate changed");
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
			fail ("Choose a file first");
			return false;
		}
		std::string stem = s.path;
		if (stem.size () > 4)
		{
			std::string end = stem.substr (stem.size () - 4);
			for (char& c : end)
				if (c >= 'A' && c <= 'Z')
					c = (char)(c + 32);
			if (end == ".wav")
				stem.resize (stem.size () - 4);
		}
		FILE* f = nullptr;
		std::string name;
		bool exists = true;
		for (int take = 1; take < 10000 && !f && exists; ++take)
		{
			char num[16] = "";
			if (take > 1)
				snprintf (num, sizeof (num), "_%03d", take);
			name = stem + num + ".wav";
			f = createNew (name, exists);
		}
		if (!f)
		{
			fail (exists ? "Too many takes with this name" : "Cannot create the file");
			return false;
		}
		{
			std::lock_guard<std::mutex> g (lock);
			filePath = name;
		}
		deviceMode = false;
		fifo.skipTo (0);
		running = true;
		worker = std::thread (&Engine::fileThread, this, f, s.depth, sr);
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
		sleepMs (1);
	}
	if (pos < n)
		lost += n - pos;
}

std::string Engine::status () const
{
	std::string err;
	{
		std::lock_guard<std::mutex> g (lock);
		err = error;
	}
	if (!err.empty ())
		return err;
	const double sec = rate > 0 ? (double)done.load () / rate : 0;
	std::string t;
	if (running)
		t = fmtSeconds (deviceMode ? "Playing, %.1f s" : "Recording, %.1f s written", sec);
	else if (done > 0)
		t = fmtSeconds (deviceMode ? "Stopped, %.1f s played" : "Stopped, %.1f s written", sec);
	else
		t = "Stopped";
	if (lost > 0)
		t += "  (" + std::to_string (lost.load ()) + " samples lost!)";
	return t;
}

void Engine::fileThread (FILE* file, Depth depth, uint32_t sr)
{
	WavFile wav;
	wav.f = file;
	wav.depth = depth;
	wav.sr = sr;
	std::vector<float> buf (8192 * 2);
	bool ok = wav.header ();
	auto lastHeader = Clock::now ();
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
		if (ok && Clock::now () - lastHeader > std::chrono::seconds (1)) // keeps the file usable if the host crashes
		{
			ok = wav.header ();
			lastHeader = Clock::now ();
		}
		sleepMs (5);
	}
	if (ok && (wav.bytes & 1))
		ok = wav.put ("\0", 1);
	if (ok)
		ok = wav.header ();
	if (fclose (wav.f) != 0)
		ok = false;
	if (!ok)
		fail ("Write error (disk full?)");
}

} // namespace channeltap
