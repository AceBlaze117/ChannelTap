// SPDX-License-Identifier: GPL-3.0-or-later
#include "x11_cleanup.h"

#include "vstgui/lib/platform/linux/x11platform.h"

#include <cairo-xcb.h>
#include <xcb/xcb.h>

X11Cleanup::X11Cleanup (bool lastWindow) : last (lastWindow)
{
	VSTGUI::X11::RunLoop::init (); // one more user, so the connection outlives the window
}

X11Cleanup::~X11Cleanup ()
{
	xcb_connection_t* c = VSTGUI::X11::RunLoop::instance ().getXcbConnection ();
	if (last && c && !xcb_connection_has_error (c))
	{
		xcb_screen_t* screen = xcb_setup_roots_iterator (xcb_get_setup (c)).data;
		xcb_visualtype_t* visual = nullptr;
		for (auto d = xcb_screen_allowed_depths_iterator (screen); d.rem && !visual; xcb_depth_next (&d))
			for (auto v = xcb_depth_visuals_iterator (d.data); v.rem && !visual; xcb_visualtype_next (&v))
				if (v.data->visual_id == screen->root_visual)
					visual = v.data;
		if (visual)
		{
			// Cairo hands out the cached device of this connection through any surface on it.
			cairo_surface_t* s = cairo_xcb_surface_create (c, screen->root, visual, 1, 1);
			cairo_device_t* dev = cairo_surface_get_device (s);
			if (dev)
				cairo_device_reference (dev);
			cairo_surface_destroy (s);
			if (dev)
			{
				cairo_device_finish (dev);
				cairo_device_destroy (dev);
			}
		}
	}
	VSTGUI::X11::RunLoop::exit (); // disconnects when no window is left
}
