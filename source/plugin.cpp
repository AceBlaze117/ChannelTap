// SPDX-License-Identifier: GPL-3.0-or-later
// ChannelTap - VST3 wrapper and editor window.
#include "engine.h"

#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "public.sdk/source/common/pluginview.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/main/moduleinit.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <cstring>

using namespace Steinberg;
using namespace Steinberg::Vst;
namespace ct = channeltap;


static const FUID kUID (0x6B0E57D1, 0x4A2C4F0B, 0x9C1B2E77, 0x53D8A41F);

class Plugin;

//---------------------------------------------------------------- editor
class View : public CPluginView, public IPlugViewContentScaleSupport
{
public:
	explicit View (Plugin* p);
	~View () override;
	tresult PLUGIN_API isPlatformTypeSupported (FIDString t) override { return strcmp (t, kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse; }
	tresult PLUGIN_API attached (void* parent, FIDString type) override;
	tresult PLUGIN_API removed () override;
	tresult PLUGIN_API onSize (ViewRect* r) override;
	tresult PLUGIN_API setContentScaleFactor (ScaleFactor f) override;
	OBJ_METHODS (View, CPluginView)
	DEFINE_INTERFACES
		DEF_INTERFACE (IPlugViewContentScaleSupport)
	END_DEFINE_INTERFACES (CPluginView)
	REFCOUNT_METHODS (CPluginView)

private:
	enum { W = 470, H = 220 };
	enum { idMode = 100, idDevice, idBuffer, idDepth, idBrowse, idStart, idPath, idStatus };
	static LRESULT CALLBACK proc (HWND, UINT, WPARAM, LPARAM);
	LRESULT handle (HWND, UINT, WPARAM, LPARAM);
	void build ();
	void place ();
	void load ();
	void refresh ();
	void browse ();
	void change (int id);
	int px (int v) const { return (int)(v * scale + 0.5f); }

	Plugin* plug;
	HWND wnd = nullptr;
	HFONT font = nullptr, bold = nullptr;
	HBRUSH bg = nullptr;
	float scale = 1.f;
	std::vector<ct::DeviceInfo> devices;
	std::wstring shownStatus, shownPath;
	int shownRun = -1;
	bool loading = false;
};

//---------------------------------------------------------------- processor + controller
class Plugin : public SingleComponentEffect
{
public:
	static FUnknown* create (void*) { return (IAudioProcessor*)new Plugin; }
	ct::Engine engine;

	tresult PLUGIN_API initialize (FUnknown* ctx) override
	{
		const tresult r = SingleComponentEffect::initialize (ctx);
		if (r != kResultOk)
			return r;
		addAudioInput (STR16 ("Stereo In"), SpeakerArr::kStereo);
		addAudioOutput (STR16 ("Stereo Out"), SpeakerArr::kStereo);
		return kResultOk;
	}
	tresult PLUGIN_API terminate () override
	{
		engine.stop ();
		return SingleComponentEffect::terminate ();
	}
	tresult PLUGIN_API setBusArrangements (SpeakerArrangement* in, int32 ni, SpeakerArrangement* out, int32 no) override
	{
		if (ni != 1 || no != 1 || in[0] != out[0])
			return kResultFalse;
		if (in[0] != SpeakerArr::kStereo && in[0] != SpeakerArr::kMono)
			return kResultFalse;
		return SingleComponentEffect::setBusArrangements (in, ni, out, no);
	}
	tresult PLUGIN_API canProcessSampleSize (int32 s) override { return s == kSample32 ? kResultTrue : kResultFalse; }
	tresult PLUGIN_API setupProcessing (ProcessSetup& s) override
	{
		engine.setSampleRate (s.sampleRate);
		return SingleComponentEffect::setupProcessing (s);
	}
	tresult PLUGIN_API process (ProcessData& d) override
	{
		if (d.numSamples <= 0 || d.numInputs < 1 || d.numOutputs < 1)
			return kResultOk;
		AudioBusBuffers &in = d.inputs[0], &out = d.outputs[0];
		for (int32 c = 0; c < out.numChannels; ++c)
		{
			const float* s = c < in.numChannels ? in.channelBuffers32[c] : nullptr;
			float* o = out.channelBuffers32[c];
			if (s && s != o)
				memcpy (o, s, sizeof (float) * d.numSamples);
			else if (!s)
				memset (o, 0, sizeof (float) * d.numSamples);
		}
		out.silenceFlags = in.numChannels == out.numChannels ? in.silenceFlags : 0;
		if (out.numChannels > 0)
			engine.push (out.channelBuffers32[0], out.channelBuffers32[out.numChannels > 1 ? 1 : 0],
			             d.numSamples, processSetup.processMode == kOffline);
		return kResultOk;
	}

	// Settings live in the project file; recording never starts by itself on load.
	tresult PLUGIN_API getState (IBStream* s) override
	{
		const ct::Settings c = engine.settings ();
		const int32 head[4] = {1, (int32)c.mode, (int32)c.depth, (int32)c.bufferMs};
		if (s->write ((void*)head, sizeof (head)) != kResultOk)
			return kResultFalse;
		writeText (s, c.deviceId);
		writeText (s, c.path);
		return kResultOk;
	}
	tresult PLUGIN_API setState (IBStream* s) override
	{
		int32 head[4] = {};
		int32 got = 0;
		if (s->read (head, sizeof (head), &got) != kResultOk || got != sizeof (head) || head[0] != 1)
			return kResultFalse;
		ct::Settings c;
		c.mode = head[1] == 1 ? ct::Mode::Device : ct::Mode::File;
		c.depth = (head[2] >= 0 && head[2] <= 3) ? (ct::Depth)head[2] : ct::Depth::Int24;
		c.bufferMs = (head[3] >= 10 && head[3] <= 1000) ? head[3] : 100;
		if (!readText (s, c.deviceId) || !readText (s, c.path))
			return kResultFalse;
		engine.setSettings (c);
		return kResultOk;
	}
	tresult PLUGIN_API setEditorState (IBStream*) override { return kResultOk; }
	tresult PLUGIN_API getEditorState (IBStream*) override { return kResultOk; }

	IPlugView* PLUGIN_API createView (FIDString name) override
	{
		return strcmp (name, ViewType::kEditor) == 0 ? new View (this) : nullptr;
	}
	void markDirty ()
	{
		FUnknownPtr<IComponentHandler2> h (getComponentHandler ());
		if (h)
			h->setDirty (true);
	}

private:
	static void writeText (IBStream* s, const std::wstring& t)
	{
		int32 n = (int32)t.size ();
		s->write (&n, 4);
		if (n)
			s->write ((void*)t.data (), n * 2);
	}
	static bool readText (IBStream* s, std::wstring& t)
	{
		int32 n = 0, got = 0;
		if (s->read (&n, 4, &got) != kResultOk || got != 4 || n < 0 || n > 32767)
			return false;
		t.resize (n);
		return n == 0 || (s->read (&t[0], n * 2, &got) == kResultOk && got == n * 2);
	}
};

//---------------------------------------------------------------- editor code
static const int kBuffers[] = {30, 60, 100, 200, 400};

View::~View ()
{
	removed ();
	plug->release ();
}

View::View (Plugin* p) : plug (p)
{
	plug->addRef ();
	ViewRect r (0, 0, W, H);
	setRect (r);
}

tresult PLUGIN_API View::setContentScaleFactor (ScaleFactor f)
{
	if (f < 0.5f || f > 4.f)
		return kResultFalse;
	scale = f;
	ViewRect r (0, 0, px (W), px (H));
	setRect (r);
	if (wnd)
	{
		place ();
		if (plugFrame)
			plugFrame->resizeView (this, &r);
	}
	return kResultOk;
}

tresult PLUGIN_API View::attached (void* parent, FIDString type)
{
	if (isPlatformTypeSupported (type) != kResultTrue)
		return kResultFalse;
	WNDCLASSEXW wc {sizeof (wc)};
	wc.lpfnWndProc = proc;
	wc.hInstance = (HINSTANCE)getPlatformModuleHandle ();
	wc.hCursor = LoadCursor (nullptr, IDC_ARROW);
	wc.lpszClassName = L"ChannelTapEditor";
	RegisterClassExW (&wc); // fails harmlessly when already registered
	bg = CreateSolidBrush (RGB (34, 38, 46));
	wnd = CreateWindowExW (0, wc.lpszClassName, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, px (W), px (H),
	                       (HWND)parent, nullptr, (HINSTANCE)getPlatformModuleHandle (), this);
	if (!wnd)
		return kResultFalse;
	build ();
	load ();
	place ();
	refresh ();
	SetTimer (wnd, 1, 100, nullptr);
	return CPluginView::attached (parent, type);
}

tresult PLUGIN_API View::removed ()
{
	if (wnd)
	{
		KillTimer (wnd, 1);
		SetWindowLongPtrW (wnd, GWLP_USERDATA, 0);
		DestroyWindow (wnd);
		wnd = nullptr;
	}
	if (font) DeleteObject (font);
	if (bold) DeleteObject (bold);
	if (bg) DeleteObject (bg);
	font = bold = nullptr;
	bg = nullptr;
	return kResultOk;
}

tresult PLUGIN_API View::onSize (ViewRect* r)
{
	setRect (*r);
	if (wnd)
		MoveWindow (wnd, 0, 0, r->getWidth (), r->getHeight (), TRUE);
	return kResultOk;
}

void View::build ()
{
	auto mk = [&] (const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
		CreateWindowExW (0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, wnd, (HMENU)(INT_PTR)id, (HINSTANCE)getPlatformModuleHandle (), nullptr);
	};
	const DWORD combo = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP;
	mk (L"STATIC", L"ChannelTap", 0, 1);
	mk (L"STATIC", L"Output to", 0, 2);
	mk (L"STATIC", L"Bit depth", 0, 3);
	mk (L"STATIC", L"Device", 0, 4);
	mk (L"STATIC", L"Buffer", 0, 5);
	mk (L"STATIC", L"File", 0, 6);
	mk (L"COMBOBOX", L"", combo, idMode);
	mk (L"COMBOBOX", L"", combo, idDepth);
	mk (L"COMBOBOX", L"", combo, idDevice);
	mk (L"COMBOBOX", L"", combo, idBuffer);
	mk (L"BUTTON", L"Browse...", WS_TABSTOP, idBrowse);
	mk (L"STATIC", L"", SS_PATHELLIPSIS | SS_NOPREFIX, idPath);
	mk (L"STATIC", L"", SS_NOPREFIX, idStatus);
	mk (L"BUTTON", L"Start", BS_OWNERDRAW | WS_TABSTOP, idStart);
}

void View::place ()
{
	if (font) DeleteObject (font);
	if (bold) DeleteObject (bold);
	font = CreateFontW (-px (13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	bold = CreateFontW (-px (17), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
	auto put = [&] (int id, int x, int y, int w, int h, bool b = false) {
		HWND c = GetDlgItem (wnd, id);
		SendMessageW (c, WM_SETFONT, (WPARAM)(b ? bold : font), TRUE);
		MoveWindow (c, px (x), px (y), px (w), px (h), TRUE);
	};
	MoveWindow (wnd, 0, 0, px (W), px (H), TRUE);
	put (1, 14, 8, 300, 24, true);
	put (2, 14, 45, 66, 18);   put (idMode, 84, 41, 130, 200);
	put (3, 240, 45, 66, 18);  put (idDepth, 310, 41, 146, 200);
	put (4, 14, 79, 66, 18);   put (idDevice, 84, 75, 240, 260);
	put (5, 334, 79, 44, 18);  put (idBuffer, 380, 75, 76, 200);
	put (6, 14, 113, 66, 18);  put (idBrowse, 84, 109, 84, 26);
	put (idPath, 178, 114, 278, 18);
	put (idStatus, 14, 160, 330, 46);
	put (idStart, 356, 154, 100, 46, true);
	InvalidateRect (wnd, nullptr, TRUE);
}

void View::load ()
{
	loading = true;
	const ct::Settings s = plug->engine.settings ();
	auto add = [&] (int id, const wchar_t* t) { SendDlgItemMessageW (wnd, id, CB_ADDSTRING, 0, (LPARAM)t); };
	auto sel = [&] (int id, int i) { SendDlgItemMessageW (wnd, id, CB_SETCURSEL, i, 0); };
	for (int id : {(int)idMode, (int)idDepth, (int)idDevice, (int)idBuffer})
		SendDlgItemMessageW (wnd, id, CB_RESETCONTENT, 0, 0);
	add (idMode, L"WAV file");
	add (idMode, L"Windows device");
	sel (idMode, (int)s.mode);
	for (auto t : {L"16-bit (dithered)", L"24-bit", L"32-bit integer", L"32-bit float"})
		add (idDepth, t);
	sel (idDepth, (int)s.depth);
	devices = ct::listDevices ();
	add (idDevice, L"Windows default device");
	int pick = 0;
	for (size_t i = 0; i < devices.size (); ++i)
	{
		add (idDevice, devices[i].name.c_str ());
		if (devices[i].id == s.deviceId)
			pick = (int)i + 1;
	}
	if (!s.deviceId.empty () && pick == 0) // keep a saved device that is unplugged right now
	{
		devices.push_back ({s.deviceId, L"(saved device, not connected)"});
		add (idDevice, devices.back ().name.c_str ());
		pick = (int)devices.size ();
	}
	sel (idDevice, pick);
	int buf = 2;
	for (int i = 0; i < 5; ++i)
	{
		wchar_t t[16];
		swprintf_s (t, L"%d ms", kBuffers[i]);
		add (idBuffer, t);
		if (kBuffers[i] == s.bufferMs)
			buf = i;
	}
	sel (idBuffer, buf);
	loading = false;
}

void View::change (int id)
{
	if (loading)
		return;
	const int i = (int)SendDlgItemMessageW (wnd, id, CB_GETCURSEL, 0, 0);
	if (i < 0)
		return;
	ct::Settings s = plug->engine.settings ();
	if (id == idMode) s.mode = (ct::Mode)i;
	if (id == idDepth) s.depth = (ct::Depth)i;
	if (id == idDevice) s.deviceId = i == 0 ? L"" : devices[i - 1].id;
	if (id == idBuffer) s.bufferMs = kBuffers[i];
	plug->engine.setSettings (s);
	plug->markDirty ();
	refresh ();
}

void View::browse ()
{
	ct::Settings s = plug->engine.settings ();
	wchar_t name[4096] = L"";
	wcsncpy_s (name, s.path.c_str (), _TRUNCATE);
	OPENFILENAMEW o {sizeof (o)};
	o.hwndOwner = wnd;
	o.lpstrFilter = L"WAV files (*.wav)\0*.wav\0";
	o.lpstrFile = name;
	o.nMaxFile = 4096;
	o.lpstrDefExt = L"wav";
	o.lpstrTitle = L"Record to (existing files are kept; takes are numbered)";
	o.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
	if (!GetSaveFileNameW (&o) || !wnd)
		return;
	s = plug->engine.settings ();
	s.path = name;
	plug->engine.setSettings (s);
	plug->markDirty ();
	refresh ();
}

void View::refresh ()
{
	if (!wnd)
		return;
	ct::Engine& e = plug->engine;
	const ct::Settings s = e.settings ();
	const bool run = e.isRunning ();
	const bool file = s.mode == ct::Mode::File;
	std::wstring path = e.currentFile ();
	if (path.empty () || !run)
		path = s.path.empty () ? L"No file chosen" : s.path;
	if (path != shownPath)
		SetDlgItemTextW (wnd, idPath, (shownPath = path).c_str ());
	std::wstring st = e.status ();
	if (st != shownStatus)
		SetDlgItemTextW (wnd, idStatus, (shownStatus = st).c_str ());
	const int key = (run ? 1 : 0) + (file ? 2 : 0);
	if (key != shownRun)
	{
		shownRun = key;
		auto en = [&] (int id, bool on) { EnableWindow (GetDlgItem (wnd, id), on); };
		en (idMode, !run);
		en (idDepth, !run && file);
		en (idBrowse, !run && file);
		en (idDevice, !run && !file);
		en (idBuffer, !run && !file);
		InvalidateRect (GetDlgItem (wnd, idStart), nullptr, TRUE);
	}
}

LRESULT CALLBACK View::proc (HWND h, UINT m, WPARAM w, LPARAM l)
{
	if (m == WM_NCCREATE)
		SetWindowLongPtrW (h, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)l)->lpCreateParams);
	auto* v = (View*)GetWindowLongPtrW (h, GWLP_USERDATA);
	return v ? v->handle (h, m, w, l) : DefWindowProcW (h, m, w, l);
}

LRESULT View::handle (HWND h, UINT m, WPARAM w, LPARAM l)
{
	switch (m)
	{
		case WM_TIMER: refresh (); return 0;
		case WM_ERASEBKGND:
		{
			RECT r;
			GetClientRect (h, &r);
			FillRect ((HDC)w, &r, bg);
			return 1;
		}
		case WM_CTLCOLORSTATIC:
			SetTextColor ((HDC)w, GetDlgCtrlID ((HWND)l) == 1 ? RGB (120, 200, 255) : RGB (222, 226, 232));
			SetBkMode ((HDC)w, OPAQUE);
			SetBkColor ((HDC)w, RGB (34, 38, 46));
			return (LRESULT)bg;
		case WM_DRAWITEM:
		{
			auto* d = (DRAWITEMSTRUCT*)l;
			const bool run = plug->engine.isRunning ();
			HBRUSH b = CreateSolidBrush (run ? RGB (190, 60, 60) : RGB (50, 130, 90));
			FillRect (d->hDC, &d->rcItem, b);
			DeleteObject (b);
			SetBkMode (d->hDC, TRANSPARENT);
			SetTextColor (d->hDC, RGB (255, 255, 255));
			HGDIOBJ old = SelectObject (d->hDC, bold);
			DrawTextW (d->hDC, run ? L"Stop" : L"Start", -1, &d->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
			SelectObject (d->hDC, old);
			if (d->itemState & ODS_FOCUS)
				DrawFocusRect (d->hDC, &d->rcItem);
			return TRUE;
		}
		case WM_COMMAND:
		{
			const int id = LOWORD (w);
			if (HIWORD (w) == CBN_SELCHANGE && l)
				change (id);
			else if (HIWORD (w) == BN_CLICKED && l && id == idBrowse)
				browse ();
			else if (HIWORD (w) == BN_CLICKED && l && id == idStart)
			{
				if (plug->engine.isRunning ())
					plug->engine.stop ();
				else
					plug->engine.start ();
				refresh ();
			}
			return 0;
		}
	}
	return DefWindowProcW (h, m, w, l);
}

//---------------------------------------------------------------- factory
BEGIN_FACTORY_DEF ("ChannelTap", "", "")
	DEF_CLASS2 (INLINE_UID_FROM_FUID (kUID), PClassInfo::kManyInstances, kVstAudioEffectClass, "ChannelTap",
	            0, PlugType::kFxTools, "1.0.0", kVstVersionString, Plugin::create)
END_FACTORY
