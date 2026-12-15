#pragma once
#include "framework.hpp"
#include "cpprt.hpp"

// Window motion drawn inside DWM. Experimental, idle unless the DWORD FluidGlassWindowDroplet is set.
// When a window opens, closes, minimizes or restores, DWM animates a CTopLevelWindow3D: its render data draws a picture
// of the window under a transform that DWM updates every frame. Right after DWM builds that render data, markers are
// added to it, and StopAnimation removes them together with the rest of the list. GlassRenderer draws the droplet at
// the markers (CWindowDropletRealizer).
// Open: two markers just before and just after the picture, inside the transforms, so they move with the window.
// Close (Seam), minimize and restore (Fold): the droplet leaves the window's rectangle, and on a minimize DWM moves the
// window toward its taskbar button itself. So the first and last markers sit outside the transforms, at the top and
// the end of the list, over the area the droplet can reach in desktop coordinates. A third marker inside the transforms,
// right after the picture, tells the renderer where DWM drew the window on this frame.
// With the droplet on, the theme hook in CustomThemeAtlasLoader keeps DWM's own animation running as long as the
// droplet, and in place where it can, so the droplet is the motion the user sees.
namespace OpenGlass::WindowMotionHandler
{
	void Startup();
	void Shutdown();

	// The marker's role, in the two low bits of its slot. The anchor index is the slot shifted right by two.
	constexpr unsigned c_markerBefore{ 0 };
	constexpr unsigned c_markerAfter{ 1 };
	constexpr unsigned c_markerSurface{ 2 };
	// Close, minimize and restore only: inside the transforms right before the window's picture, with the surface
	// marker's rectangle, so it covers where DWM draws the picture on this frame. The glass goes under it there.
	constexpr unsigned c_markerGlass{ 3 };

	// One frame of the droplet at a motion marker. All rectangles and points are render target pixels.
	struct DropletFrame
	{
		D2D1_RECT_F window{};	// the window without its shadow where it rests: open, before a close or minimize, after a restore
		D2D1_RECT_F surface{};	// the window without its shadow where DWM drew it on this frame
		D2D1_POINT_2F anchor{};	// the middle of the taskbar button (minimize and restore)
		float t{};				// 0 to 1 through the droplet
		int kind{};				// CTopLevelWindow3D::WindowAnimationType: 1 open, 3 minimize, 5 restore, 6 close
		UINT style{};			// FluidGlassMotionStyle: stable IDs 0..14, resolved once per gesture
	};

	// GlassRenderer found the marker before or after the window. picture is the marker's whole rectangle in render target
	// pixels. False when there is nothing to draw: an anchor this module did not make, or a droplet that is over.
	bool GetDropletFrame(unsigned slot, const D2D1_RECT_F& picture, DropletFrame& frame) noexcept;
	// GlassRenderer found the marker inside the transforms. picture is where DWM drew the window's picture, shadow
	// included, on this frame.
	void NoteSurface(unsigned slot, const D2D1_RECT_F& picture) noexcept;

	// While DWM animates a window it draws the window from a cached picture, rendered on its own target. The glass in
	// that picture finds no coverage set and no backdrop, so it would be a flat colour (File Explorer looked light and
	// then jumped back to its glass). GlassRenderer asks here first, with the glass's bounds in the picture's own pixels:
	// a glass the size of a window that has a droplet now is left out of the picture, its brush alpha and its place in
	// the picture are kept, and GetGlassUnder has it drawn under the picture instead.
	// inPicture: drawn in a tree that is not the desktop's (GlassIntegrity::IsDrawingCachedPicture), for the log.
	// targetSize: render target texture dimensions in pixels (0,0 if unknown), used to reject desktop/capture targets.
	bool ClaimPictureGlass(const D2D1_RECT_F& bounds, float glassAlpha, bool inPicture, D2D1_SIZE_U targetSize = {}) noexcept;
	// At the glass marker, or at an open's marker before: the window's glass, where to draw it on this frame and its brush
	// alpha. picture is the marker's rectangle, the whole picture where DWM draws it now. False when the window has no
	// glass to draw, or the droplet already covers it with the backdrop alone.
	bool GetGlassUnder(unsigned slot, const D2D1_RECT_F& picture, D2D1_RECT_F& rect, float& glassAlpha) noexcept;

	// Debug output in the animation probe's format, lines start with "[OpenGlass] AnimProbe", at most 300 a second.
	void Log(PCWSTR format, ...) noexcept;
}
