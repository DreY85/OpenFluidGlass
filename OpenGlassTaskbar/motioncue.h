#pragma once
#include <windows.h>
namespace MotionCue
{
	enum Kind : UINT { Fold = 1, Seam, StartOpen, StartClose, StartIdle };
	constexpr UINT Message = WM_APP + 114;
	inline void Send(Kind kind, LONG screenX)
	{
		if (HWND host = FindWindowW(L"FluidGlassTaskbarHost", nullptr))
			PostMessageW(host, Message, kind, LPARAM(screenX));
	}
}
