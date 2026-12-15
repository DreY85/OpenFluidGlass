#pragma once
#include "framework.hpp"
#include "cpprt.hpp"
#include "GlassEngine.hpp"
#include "dwmcoreProjection.hpp"

namespace OpenGlass::GlassIntegrity
{
	void DestroyDeviceResources(dwmcore::CD2DContext* d2dContext);
	// Remembers where pill glass was drawn, in device pixels.
	// The safety zone stays on for small redraws (a hover on a taskbar button, the clock) that touch it.
	void RememberDrawnPillGlass(const D2D1_RECT_F& deviceBounds);
	// True while CDrawingContext::DrawVisualTree draws a tree that is not the desktop's: on this thread, the picture of a
	// window DWM caches for its animations and thumbnails (CCachedVisualImage), or another offscreen tree.
	bool IsDrawingCachedPicture() noexcept;

	void Update(GlassEngine::UpdateType type);
	void Startup();
	void Shutdown();
	void Cleanup();
}
