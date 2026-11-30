// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Linux only. VSTGUI 4 (SDK 3.8.1) disconnects from the X server when its last window closes, but
// does not finish Cairo's device for that connection. Cairo keeps it cached by address, and a later
// connection at the same address then trips an assertion that aborts the host. Wrapping the closing
// of a window in this object finishes the device first. Create it before the window goes away.
class X11Cleanup
{
public:
	explicit X11Cleanup (bool lastWindow);
	~X11Cleanup ();

private:
	bool last;
};
