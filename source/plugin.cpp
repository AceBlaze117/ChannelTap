// SPDX-License-Identifier: GPL-3.0-or-later
// ChannelTap - VST3 wrapper and editor window.
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "public.sdk/source/vst/vstguieditor.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "vstgui/lib/cfileselector.h"
#include "vstgui/lib/cgradient.h"
#include "vstgui/lib/controls/cbuttons.h"
#include "vstgui/lib/controls/coptionmenu.h"
#include "vstgui/lib/controls/ctextlabel.h"

#include "engine.h"

#include <cstring>

#if SMTG_OS_LINUX
#include "base/source/fobject.h"
#include "vstgui/lib/platform/linux/irunloop.h"
#include "vstgui/lib/platform/linux/linuxfactory.h"
#include "vstgui/lib/platform/platformfactory.h"
#include "vstgui/lib/platform/platform_x11.h"
#include "x11_cleanup.h"

static int gOpenWindows = 0; // main thread only
#endif

using namespace Steinberg;
using namespace Steinberg::Vst;
namespace ct = channeltap;
namespace ui = VSTGUI;

// Same ID as version 1.0.0, so existing projects find the plugin. Do not change.
static const FUID kUID (0x6B0E57D1, 0x4A2C4F0B, 0x9C1B2E77, 0x53D8A41F);

#if SMTG_OS_LINUX
//---------------------------------------------------------------- VSTGUI's event loop, run by the host
class RunLoop : public VSTGUI::IRunLoop, public VSTGUI::AtomicReferenceCounted
{
	template <class HostIface, class GuiIface>
	struct Handler : HostIface, FObject
	{
		GuiIface* gui = nullptr;
		DELEGATE_REFCOUNT (FObject)
		tresult PLUGIN_API queryInterface (const TUID iid, void** obj) override
		{
			if (FUnknownPrivate::iidEqual (iid, HostIface::iid))
			{
				addRef ();
				*obj = static_cast<HostIface*> (this);
				return kResultOk;
			}
			return FObject::queryInterface (iid, obj);
		}
	};
	struct Event : Handler<Linux::IEventHandler, VSTGUI::IEventHandler>
	{
		void PLUGIN_API onFDIsSet (Linux::FileDescriptor) override { if (gui) gui->onEvent (); }
	};
	struct Timer : Handler<Linux::ITimerHandler, VSTGUI::ITimerHandler>
	{
		void PLUGIN_API onTimer () override { if (gui) gui->onTimer (); }
	};

public:
	explicit RunLoop (FUnknown* host) : loop (host) {}
	~RunLoop () noexcept override
	{
		for (auto& e : events) // nothing may stay registered with the host
		{
			loop->unregisterEventHandler (e);
			retire (e, retiredEvents ());
		}
		for (auto& t : timers)
		{
			loop->unregisterTimer (t);
			retire (t, retiredTimers ());
		}
	}
	bool valid () const { return loop != nullptr; }
	bool registerEventHandler (int fd, VSTGUI::IEventHandler* g) override
	{
		auto h = owned (new Event);
		h->gui = g;
		if (!loop || loop->registerEventHandler (h, fd) != kResultTrue)
			return false;
		events.push_back (h);
		return true;
	}
	bool unregisterEventHandler (VSTGUI::IEventHandler* g) override
	{
		for (size_t i = 0; loop && i < events.size (); ++i)
			if (events[i]->gui == g)
			{
				loop->unregisterEventHandler (events[i]);
				retire (events[i], retiredEvents ());
				events.erase (events.begin () + i);
				return true;
			}
		return false;
	}
	bool registerTimer (uint64_t ms, VSTGUI::ITimerHandler* g) override
	{
		if (!loop)
			return false;
		IPtr<Timer> h;
		auto& spare = retiredTimers ();
		if (spare.size () > 64) // the oldest one has been idle long enough
		{
			h = spare.front ();
			spare.erase (spare.begin ());
		}
		else
			h = owned (new Timer);
		h->gui = g;
		if (loop->registerTimer (h, ms) != kResultTrue)
		{
			retire (h, spare);
			return false;
		}
		timers.push_back (h);
		return true;
	}
	bool unregisterTimer (VSTGUI::ITimerHandler* g) override
	{
		for (size_t i = 0; loop && i < timers.size (); ++i)
			if (timers[i]->gui == g)
			{
				loop->unregisterTimer (timers[i]);
				retire (timers[i], retiredTimers ());
				timers.erase (timers.begin () + i);
				return true;
			}
		return false;
	}

private:
	// Some hosts still deliver an event or a tick that was queued before the handler was unregistered.
	// So handlers are never deleted: they are kept, doing nothing, and timers are used again later.
	static std::vector<IPtr<Event>>& retiredEvents () { static auto* v = new std::vector<IPtr<Event>>; return *v; }
	static std::vector<IPtr<Timer>>& retiredTimers () { static auto* v = new std::vector<IPtr<Timer>>; return *v; }
	template <class T> static void retire (IPtr<T>& h, std::vector<IPtr<T>>& list)
	{
		h->gui = nullptr;
		list.push_back (h);
	}
	std::vector<IPtr<Event>> events;
	std::vector<IPtr<Timer>> timers;
	FUnknownPtr<Linux::IRunLoop> loop;
};
#endif

#if SMTG_OS_LINUX
// VSTGUI uses one event loop for all windows of this plugin. It must be set before the first window
// opens; the SDK's own one (if any) is put back after the last window has closed.
static VSTGUI::SharedPointer<VSTGUI::IRunLoop> gSdkLoop;
static bool installLoop (FUnknown* frameHost, FUnknown* contextHost)
{
	auto* f = VSTGUI::getPlatformFactory ().asLinuxFactory ();
	if (!f)
		return false;
	if (gOpenWindows > 0)
		return true;
	auto loop = VSTGUI::makeOwned<RunLoop> (frameHost);
	if (!loop->valid ())
		loop = VSTGUI::makeOwned<RunLoop> (contextHost);
	if (!loop->valid ())
		return false; // the host offers no event loop, so there can be no window
	gSdkLoop = f->getRunLoop ();
	f->setRunLoop (loop);
	return true;
}
static void removeLoop ()
{
	if (auto* f = VSTGUI::getPlatformFactory ().asLinuxFactory ())
	{
		if (!gSdkLoop) // VSTGUI does not expect none
			gSdkLoop = VSTGUI::makeOwned<RunLoop> (nullptr);
		f->setRunLoop (gSdkLoop);
	}
	gSdkLoop = nullptr;
}
#endif

class Plugin;

//---------------------------------------------------------------- editor
class View : public VSTGUIEditor, public ui::IControlListener, public IPlugViewContentScaleSupport
{
public:
	explicit View (Plugin* p);
	bool PLUGIN_API open (void* parent, const ui::PlatformType& type) override;
	void PLUGIN_API close () override;
	void valueChanged (ui::CControl* c) override;
	ui::CMessageResult notify (ui::CBaseObject* sender, const char* message) override;
	tresult PLUGIN_API setContentScaleFactor (ScaleFactor f) override;

	OBJ_METHODS (View, VSTGUIEditor)
	DEFINE_INTERFACES
		DEF_INTERFACE (IPlugViewContentScaleSupport)
	END_DEFINE_INTERFACES (VSTGUIEditor)
	REFCOUNT_METHODS (VSTGUIEditor)

private:
	enum { W = 470, H = 220 };
	enum { idMode = 100, idDevice, idBuffer, idDepth, idBrowse, idStart };
	ui::CTextLabel* label (const char* text, double x, double y, double w, double h, double size = 12);
	ui::COptionMenu* menu (int id, double x, double y, double w);
	ui::CTextButton* button (int id, const char* text, double x, double y, double w, double h, double size = 12);
	void load ();
	void refresh ();
	void browse ();

	Plugin* plug; // kept alive by the base class, which holds its controller
	ui::COptionMenu *mode = nullptr, *depth = nullptr, *device = nullptr, *buffer = nullptr;
	ui::CTextButton *browseBtn = nullptr, *startBtn = nullptr;
	ui::CTextLabel *path = nullptr, *state = nullptr;
	std::vector<ct::DeviceInfo> devices;
	std::string shownPath, shownState;
	int shownKey = -1;
	double scale = 1;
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

	// Settings live in the project file, in the same layout as 1.0.0 (16-bit text) on every system.
	// Recording never starts by itself on load.
	tresult PLUGIN_API getState (IBStream* s) override
	{
		if (!s)
			return kInvalidArgument;
		const ct::Settings c = engine.settings ();
		int32 head[4] = {1, (int32)c.mode, (int32)c.depth, (int32)c.bufferMs};
		if (s->write (head, sizeof (head)) != kResultOk)
			return kResultFalse;
		writeText (s, c.deviceId);
		writeText (s, c.path);
		return kResultOk;
	}
	tresult PLUGIN_API setState (IBStream* s) override
	{
		if (!s)
			return kInvalidArgument;
		int32 head[4] = {};
		int32 got = 0;
		if (s->read (head, sizeof (head), &got) != kResultOk || got != (int32)sizeof (head) || head[0] != 1)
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
	static void writeText (IBStream* s, const std::string& t)
	{
		std::u16string u = ct::toUtf16 (t);
		int32 n = (int32)u.size ();
		s->write (&n, 4);
		if (n)
			s->write (&u[0], n * 2);
	}
	static bool readText (IBStream* s, std::string& t)
	{
		int32 n = 0, got = 0;
		if (s->read (&n, 4, &got) != kResultOk || got != 4 || n < 0 || n > 32767)
			return false;
		std::u16string u (n, 0);
		if (n && (s->read (&u[0], n * 2, &got) != kResultOk || got != n * 2))
			return false;
		t = ct::toUtf8 (u);
		return true;
	}
};

//---------------------------------------------------------------- editor code
static const int kBuffers[] = {30, 60, 100, 200, 400};
static const ui::CColor kBack (34, 38, 46), kField (52, 58, 70), kEdge (92, 100, 116), kText (222, 226, 232), kTitle (120, 200, 255);

View::View (Plugin* p) : VSTGUIEditor (static_cast<EditController*> (p)), plug (p)
{
	ViewRect r (0, 0, W, H);
	setRect (r);
	setIdleRate (100);
}

ui::CTextLabel* View::label (const char* text, double x, double y, double w, double h, double size)
{
	auto* l = new ui::CTextLabel (ui::CRect (x, y, x + w, y + h), text, nullptr, ui::CParamDisplay::kNoFrame);
	l->setBackColor (ui::kTransparentCColor);
	l->setFontColor (kText);
	l->setHoriAlign (ui::kLeftText);
	l->setFont (ui::makeOwned<ui::CFontDesc> (ui::kNormalFont->getName (), size));
	l->setMouseEnabled (false);
	frame->addView (l);
	return l;
}

ui::COptionMenu* View::menu (int id, double x, double y, double w)
{
	auto* m = new ui::COptionMenu (ui::CRect (x, y, x + w, y + 24), this, id, nullptr, nullptr, ui::COptionMenu::kCheckStyle | ui::COptionMenu::kPopupStyle);
	m->setBackColor (kField);
	m->setFrameColor (kEdge);
	m->setFontColor (kText);
	m->setHoriAlign (ui::kLeftText);
	m->setTextInset (ui::CPoint (8, 0));
	m->setFont (ui::makeOwned<ui::CFontDesc> (ui::kNormalFont->getName (), 12));
	frame->addView (m);
	label ("\xE2\x96\xBE", x + w - 18, y + 2, 14, 20); // drop-down arrow
	return m;
}

ui::CTextButton* View::button (int id, const char* text, double x, double y, double w, double h, double size)
{
	auto* b = new ui::CTextButton (ui::CRect (x, y, x + w, y + h), this, id, text);
	b->setFont (ui::makeOwned<ui::CFontDesc> (ui::kNormalFont->getName (), size));
	b->setTextColor (kText);
	b->setTextColorHighlighted (kText);
	b->setFrameColor (kEdge);
	b->setFrameColorHighlighted (kTitle);
	b->setRoundRadius (4);
	b->setGradient (ui::owned (ui::CGradient::create (0, 1, kField, kField)));
	b->setGradientHighlighted (ui::owned (ui::CGradient::create (0, 1, kEdge, kEdge)));
	frame->addView (b);
	return b;
}

bool PLUGIN_API View::open (void* parent, const ui::PlatformType& type)
{
	if (frame)
		return false;
#if SMTG_OS_LINUX
	if (!installLoop (plugFrame, plug->getHostContext ()))
		return false;
#endif
	frame = new ui::CFrame (ui::CRect (0, 0, W, H), this);
	frame->setBackgroundColor (kBack);
#if SMTG_OS_LINUX
	ui::X11::FrameConfig x11config;
	x11config.runLoop = ui::getPlatformFactory ().asLinuxFactory ()->getRunLoop ();
	const bool ok = frame->open (parent, type, &x11config);
#else
	const bool ok = frame->open (parent, type);
#endif
	if (!ok)
	{
		frame->forget ();
		frame = nullptr;
#if SMTG_OS_LINUX
		if (gOpenWindows == 0)
			removeLoop ();
#endif
		return false;
	}
#if SMTG_OS_LINUX
	++gOpenWindows;
#endif
	label ("ChannelTap", 14, 8, 300, 26, 17)->setFontColor (kTitle);
	label ("Output to", 14, 44, 66, 20);
	mode = menu (idMode, 84, 42, 130);
	label ("Bit depth", 240, 44, 66, 20);
	depth = menu (idDepth, 310, 42, 146);
	label ("Device", 14, 78, 66, 20);
	device = menu (idDevice, 84, 76, 240);
	label ("Buffer", 334, 78, 46, 20);
	buffer = menu (idBuffer, 380, 76, 76);
	label ("File", 14, 112, 66, 20);
	browseBtn = button (idBrowse, "Browse...", 84, 110, 84, 24);
	path = label ("", 178, 112, 278, 20);
	path->setTextTruncateMode (ui::CTextLabel::kTruncateHead);
	state = label ("", 14, 166, 336, 24);
	startBtn = button (idStart, "Start", 356, 154, 100, 46, 16);
	load ();
	shownKey = -1;
	shownPath = shownState = "\n";
	refresh ();
	if (scale != 1)
		frame->setZoom (scale);
	return true;
}

void PLUGIN_API View::close ()
{
	mode = depth = device = buffer = nullptr;
	browseBtn = startBtn = nullptr;
	path = state = nullptr;
	if (frame)
	{
#if SMTG_OS_LINUX
		{
			X11Cleanup cleanup (--gOpenWindows == 0);
			frame->forget ();
		}
		if (gOpenWindows == 0)
			removeLoop ();
#else
		frame->forget (); // also destroys the controls
#endif
		frame = nullptr;
	}
}

tresult PLUGIN_API View::setContentScaleFactor (ScaleFactor f)
{
#if SMTG_OS_MACOS
	return kResultFalse; // macOS scales by itself
#else
	if (f < 0.5f || f > 4.f)
		return kResultFalse;
	scale = f;
	ViewRect r (0, 0, (int32)(W * scale + 0.5), (int32)(H * scale + 0.5));
	setRect (r);
	if (frame)
	{
		if (plugFrame)
			plugFrame->resizeView (this, &r);
		frame->setZoom (scale);
	}
	return kResultTrue;
#endif
}

void View::load ()
{
	const ct::Settings s = plug->engine.settings ();
	mode->removeAllEntry ();
	mode->addEntry ("WAV file");
	mode->addEntry ("Audio device");
	mode->setCurrent ((int32)s.mode);
	depth->removeAllEntry ();
	for (auto t : {"16-bit (dithered)", "24-bit", "32-bit integer", "32-bit float"})
		depth->addEntry (t);
	depth->setCurrent ((int32)s.depth);
	devices = ct::listDevices ();
	device->removeAllEntry ();
	device->addEntry ("System default device");
	int pick = 0;
	for (size_t i = 0; i < devices.size (); ++i)
	{
		device->addEntry (devices[i].name.c_str ());
		if (devices[i].id == s.deviceId)
			pick = (int)i + 1;
	}
	if (!s.deviceId.empty () && pick == 0) // keep a saved device that is not connected right now
	{
		devices.push_back ({s.deviceId, "(saved device, not connected)"});
		device->addEntry (devices.back ().name.c_str ());
		pick = (int)devices.size ();
	}
	device->setCurrent (pick);
	buffer->removeAllEntry ();
	int buf = 2;
	for (int i = 0; i < 5; ++i)
	{
		buffer->addEntry ((std::to_string (kBuffers[i]) + " ms").c_str ());
		if (kBuffers[i] == s.bufferMs)
			buf = i;
	}
	buffer->setCurrent (buf);
}

void View::valueChanged (ui::CControl* c)
{
	const int id = c->getTag ();
	if (id == idBrowse || id == idStart)
	{
		if (c->getValue () < 0.5f) // a button reports press and release
			return;
		if (id == idBrowse)
			browse ();
		else if (plug->engine.isRunning ())
			plug->engine.stop ();
		else
			plug->engine.start ();
		refresh ();
		return;
	}
	auto* m = dynamic_cast<ui::COptionMenu*> (c);
	const int i = m ? m->getCurrentIndex () : -1;
	if (i < 0)
		return;
	ct::Settings s = plug->engine.settings ();
	if (id == idMode) s.mode = (ct::Mode)i;
	if (id == idDepth) s.depth = (ct::Depth)i;
	if (id == idDevice) s.deviceId = (i == 0 || i > (int)devices.size ()) ? "" : devices[i - 1].id;
	if (id == idBuffer && i < 5) s.bufferMs = kBuffers[i];
	plug->engine.setSettings (s);
	plug->markDirty ();
	refresh ();
}

void View::browse ()
{
	auto* sel = ui::CNewFileSelector::create (frame, ui::CNewFileSelector::kSelectSaveFile);
	if (!sel)
		return;
	sel->setTitle ("Record to (existing files are kept; takes are numbered)");
	sel->setDefaultExtension (ui::CFileExtension ("WAV file", "wav", "audio/wav", 0, "com.microsoft.waveform-audio"));
	sel->setDefaultSaveName ("Recording.wav");
	IPtr<View> self (this); // the window may be closed while the dialog is open
	sel->run ([self] (ui::CNewFileSelector* done) {
		if (done->getNumSelectedFiles () < 1 || !done->getSelectedFile (0))
			return;
		ct::Settings s = self->plug->engine.settings ();
		s.path = done->getSelectedFile (0);
		self->plug->engine.setSettings (s);
		self->plug->markDirty ();
		self->refresh ();
	});
	sel->forget ();
}

void View::refresh ()
{
	if (!frame || !state)
		return;
	ct::Engine& e = plug->engine;
	const ct::Settings s = e.settings ();
	const bool run = e.isRunning ();
	const bool file = s.mode == ct::Mode::File;
	std::string p = e.currentFile ();
	if (p.empty () || !run)
		p = s.path.empty () ? "No file chosen" : s.path;
	if (p != shownPath)
		path->setText ((shownPath = p).c_str ());
	const std::string st = e.status ();
	if (st != shownState)
		state->setText ((shownState = st).c_str ());
	const int key = (run ? 1 : 0) + (file ? 2 : 0);
	if (key != shownKey)
	{
		shownKey = key;
		auto en = [] (ui::CView* v, bool on) {
			v->setMouseEnabled (on);
			v->setAlphaValue (on ? 1.f : 0.4f);
		};
		en (mode, !run);
		en (depth, !run && file);
		en (browseBtn, !run && file);
		en (device, !run && !file);
		en (buffer, !run && !file);
		const ui::CColor c = run ? ui::CColor (190, 60, 60) : ui::CColor (50, 130, 90);
		startBtn->setTitle (run ? "Stop" : "Start");
		startBtn->setGradient (ui::owned (ui::CGradient::create (0, 1, c, c)));
		startBtn->setGradientHighlighted (ui::owned (ui::CGradient::create (0, 1, c, c)));
		startBtn->invalid ();
	}
}

ui::CMessageResult View::notify (ui::CBaseObject* sender, const char* message)
{
	if (message == ui::CVSTGUITimer::kMsgTimer)
		refresh ();
	return VSTGUIEditor::notify (sender, message);
}

//---------------------------------------------------------------- factory
BEGIN_FACTORY_DEF ("ChannelTap", "https://github.com/AceBlaze117/ChannelTap", "")
	DEF_CLASS2 (INLINE_UID_FROM_FUID (kUID), PClassInfo::kManyInstances, kVstAudioEffectClass, "ChannelTap",
	            0, PlugType::kFxTools, CHANNELTAP_VERSION, kVstVersionString, Plugin::create)
END_FACTORY
