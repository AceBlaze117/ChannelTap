// SPDX-License-Identifier: GPL-3.0-or-later
// ChannelTap - records a stereo channel to a WAV file, or plays it on an audio device.
// The engine knows nothing about VST, so the tests can drive it directly.
// All text is UTF-8.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace channeltap {

enum class Mode { File = 0, Device = 1 };
enum class Depth { Int16 = 0, Int24 = 1, Int32 = 2, Float32 = 3 };

struct Settings
{
	Mode mode = Mode::File;
	Depth depth = Depth::Int24;
	int bufferMs = 100;    // device mode: how much audio is queued before playing
	std::string deviceId;  // empty = system default device
	std::string path;      // file mode: chosen name; existing files are never overwritten
};

struct DeviceInfo { std::string id, name; };
std::vector<DeviceInfo> listDevices (); // one of the device_*.cpp files

std::u16string toUtf16 (const std::string&);
std::string toUtf8 (const std::u16string&);

// Lock-free queue of stereo frames: one writer (audio thread), one reader (worker or device thread).
class StereoFifo
{
public:
	explicit StereoFifo (size_t framesPow2) : data (framesPow2 * 2), cap (framesPow2) {}
	size_t available () const { return (size_t)(w.load (std::memory_order_acquire) - r.load (std::memory_order_acquire)); }
	size_t space () const { return cap - available (); }
	size_t push (const float* L, const float* R, size_t n);
	size_t pop (float* interleaved, size_t n);
	void skipTo (size_t keep); // reader side: drop the oldest frames until `keep` remain
private:
	std::vector<float> data;
	const size_t cap;
	std::atomic<uint64_t> w {0}, r {0};
};

// Reads the queue for a device. The host and the device run on different clocks: the queue level
// steers a tiny speed correction (at most 0.5 %), so the delay stays constant without clicks.
class DriftReader
{
public:
	DriftReader (StereoFifo& f, int bufferMs, uint32_t sr);
	size_t render (float* out, size_t n); // always fills n stereo frames; returns how many are real audio
private:
	StereoFifo& fifo;
	const uint32_t rate;
	const double target;
	double level, phase = 0;
	float h[4][2] = {};
	bool waiting = true;
	std::vector<float> in;
	size_t inPos = 0, inLen = 0;
};

class Engine
{
public:
	Engine ();
	~Engine ();

	// UI / main thread
	bool start ();
	void stop ();
	bool isRunning () const { return running.load (); }
	std::string status () const;
	std::string currentFile () const; // file really being written (or last written)
	Settings settings () const;
	void setSettings (const Settings&);
	void setSampleRate (double sr);

	// audio thread: never blocks in real time; in offline render it waits for the disk
	void push (const float* L, const float* R, size_t n, bool offline);

	uint64_t framesDone () const { return done.load (); }
	uint64_t framesLost () const { return lost.load (); }

private:
	void fileThread (FILE* file, Depth depth, uint32_t sr);
	void deviceThread (std::string id, int bufferMs, uint32_t sr); // in the device_*.cpp files
	void fail (const std::string& text);

	StereoFifo fifo;
	std::thread worker;
	std::atomic<bool> running {false}, quit {false}, deviceMode {false};
	std::atomic<uint64_t> done {0}, lost {0};
	mutable std::mutex lock; // settings and text, never taken on the audio thread
	Settings cfg;
	std::string error, filePath;
	std::atomic<double> rate {44100};
};

} // namespace channeltap
