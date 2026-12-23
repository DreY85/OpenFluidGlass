// Fluid Glass Start menu and Search, inside StartMenuExperienceHost or SearchHost. Loaded by pillhost.exe, attaches as
// a XAML diagnostics TAP, swaps the flyout's own acrylic for a clear fill and publishes where the flyout is on screen,
// so pillhost can keep a glass window under it. While pillhost's glass window is gone (the host stopped, or the
// setting is off), the original acrylic comes back.
// The approach follows TranslucentTB's ExplorerTAP (GPL-3.0, https://github.com/TranslucentTB/TranslucentTB).
#include <windows.h>
#include <ocidl.h>
#include <xamlOM.h>
#include <CoreWindow.h>
#undef GetCurrentTime	// windows.h macro clashes with C++/WinRT
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Animation.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include "pilllog.h"
#include "startshare.h"
#include "pillshare.h"
#include "fillboost.h"

namespace wux = winrt::Windows::UI::Xaml;

// {9B1E4C52-3A7D-4E0F-8C61-2D5A7B3E9F14}
static const CLSID CLSID_StartTap = { 0x9b1e4c52, 0x3a7d, 0x4e0f, { 0x8c, 0x61, 0x2d, 0x5a, 0x7b, 0x3e, 0x9f, 0x14 } };
using InitializeXamlDiagnosticsEx_t = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

namespace
{
	HMODULE g_module{};
	bool g_search{};	// loaded into SearchHost rather than StartMenuExperienceHost
	std::mutex g_logLock;

	// Rare events only. Inside SearchHost's app container GetTempPathW is the package's own AC\Temp folder.
	void Log(const std::wstring& line)
	{
		std::lock_guard guard{ g_logLock };
		FILE* file = OpenLog(g_search ? L"searchtap.txt" : L"starttap.txt");
		if (!file) return;
		SYSTEMTIME now{};
		GetLocalTime(&now);
		fwprintf(file, L"%02u:%02u:%02u.%03u %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, line.c_str());
		fclose(file);
	}

	std::wstring Hex(UINT64 value) { wchar_t text[24]; swprintf_s(text, L"%llx", value); return text; }

	// One of the flyout's own fills, with what Windows put there and what goes there under our glass.
	struct Restyled
	{
		wux::Controls::Border border{ nullptr };
		wux::Media::Brush original{ nullptr };
		wux::Media::Brush ours{ nullptr };
	};

	class Tap : public IObjectWithSite, public IVisualTreeServiceCallback
	{
	public:
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
		{
			if (riid == IID_IUnknown || riid == IID_IObjectWithSite) *out = static_cast<IObjectWithSite*>(this);
			else if (riid == __uuidof(IVisualTreeServiceCallback)) *out = static_cast<IVisualTreeServiceCallback*>(this);
			else { *out = nullptr; return E_NOINTERFACE; }
			AddRef();
			return S_OK;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
		ULONG STDMETHODCALLTYPE Release() override { const ULONG refs = --m_refs; if (!refs) delete this; return refs; }

		HRESULT STDMETHODCALLTYPE SetSite(IUnknown* site) override
		{
			if (m_site) { m_site->Release(); m_site = nullptr; }
			if (!site) return S_OK;
			site->AddRef();
			m_site = site;
			site->QueryInterface(__uuidof(IXamlDiagnostics), reinterpret_cast<void**>(&m_diagnostics));
			// Lives as long as the process: the handlers below keep using it.
			AddRef();
			std::thread([this]
			{
				IVisualTreeService3* tree{};
				if (SUCCEEDED(m_site->QueryInterface(__uuidof(IVisualTreeService3), reinterpret_cast<void**>(&tree))))
				{
					const HRESULT hr = tree->AdviseVisualTreeChange(this);
					if (FAILED(hr)) Log(L"advise failed, 0x" + Hex(static_cast<unsigned long>(hr)));
				}
			}).detach();
			return S_OK;
		}
		HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** out) override { return m_site ? m_site->QueryInterface(riid, out) : E_FAIL; }

		// Runs on the UI thread. Keeps the named parts as they arrive; Search adds them again each time it opens.
		// Start: AcrylicBorder paints the acrylic inside MainMenu. Search: AppBorder is both the acrylic and the outline,
		// and AccentAppBorder takes over in some accent color modes.
		// Start's AcrylicOverlay lightens the middle by 3.5% white, which on the acrylic set the search box band above it
		// and the account band below it apart. On our brighter glass that vanished, so the glass under the whole menu
		// is darkened a little and the middle lifted by more, which brings the two bands back.
		HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation, VisualElement element, VisualMutationType mutation) override
		{
			if (mutation == Add && element.Name && m_diagnostics)
			{
				const std::wstring_view name(element.Name);
				std::optional<winrt::Windows::UI::Color> fill;
				if (g_search && (name == L"AppBorder" || name == L"AccentAppBorder")) fill = winrt::Windows::UI::Colors::Transparent();
				else if (!g_search && name == L"AcrylicBorder") fill = winrt::Windows::UI::ColorHelper::FromArgb(0x33, 0, 0, 0);
				else if (!g_search && name == L"AcrylicOverlay") fill = winrt::Windows::UI::ColorHelper::FromArgb(0x14, 0xFF, 0xFF, 0xFF);
				const bool outline = name == (g_search ? L"AppBorder" : L"MainMenu");
				if (fill || outline) Take(element.Handle, name, fill, outline);
			}
			if (mutation == Add && element.Type && m_diagnostics)
			{
				const std::wstring_view type(element.Type);
				// A list item draws its own hover and pressed fills. The first few items tell which brushes those are.
				if (m_itemsTaken < 16 && (type == L"Windows.UI.Xaml.Controls.Primitives.ListViewItemPresenter" || type == L"Windows.UI.Xaml.Controls.Primitives.GridViewItemPresenter"))
				{
					++m_itemsTaken;
					TakeItem(element.Handle);
				}
				// The All list's category cards have a faint fill of their own, somewhere in their template.
				else if (m_cardsTaken < 2 && type == L"StartMenu.CategoryControl")
				{
					++m_cardsTaken;
					TakeCard(element.Handle);
				}
				// Pinned tiles and category cards are no list items. Their hover fill only shows up once hovered.
				if (type == L"StartMenu.PinnedListTile" || type == L"StartMenu.CategoryControl") WatchHover(element.Handle);
#ifdef FLUIDGLASS_LOGS
				if (m_types.insert(std::wstring(type)).second) Log(L"type " + std::wstring(type));
#endif
			}
			// The tree changes as a flyout opens, which may come before the host notices.
			if (m_publishing) Wake(L"tree");
			SysFreeString(element.Type);
			SysFreeString(element.Name);
			SysFreeString(element.SrcInfo.FileName);
			SysFreeString(element.SrcInfo.Hash);
			return S_OK;
		}

	private:
		void Take(InstanceHandle handle, std::wstring_view name, std::optional<winrt::Windows::UI::Color> fill, bool outline)
		{
			try
			{
				winrt::Windows::Foundation::IInspectable object;
				if (FAILED(m_diagnostics->GetIInspectableFromHandle(handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(object)))) || !object) return;
				if (fill)
				{
					const auto border = object.as<wux::Controls::Border>();
					auto known = std::find_if(m_restyled.begin(), m_restyled.end(), [&](const Restyled& item) { return item.border == border; });
					if (known == m_restyled.end())
					{
						// The first time only: when Search adds the part again, it still wears what we gave it.
						m_restyled.push_back({ border, border.Background(), wux::Media::SolidColorBrush(*fill) });
						known = std::prev(m_restyled.end());
						Log(std::wstring(name) + L" found");
					}
					m_glass = m_glassSeen && GlassShown();
					border.Background(m_glass ? known->ours : known->original);
					// Restyle is skipped when the glass is already there, so the stronger fills are shown from here too.
					if (m_glass) BoostThemeFills();
					m_boost.Show(m_glass);
				}
				if (outline)
				{
					const auto next = object.as<wux::FrameworkElement>();
					if (next != m_outline)
					{
						EndCloseCommit();
						m_lensTarget = nullptr;
					}
					m_outline = next;
					Start();
				}
			}
			catch (...) { Log(L"take threw for " + std::wstring(name)); }
		}

		void TakeItem(InstanceHandle handle)
		{
			try
			{
				winrt::Windows::Foundation::IInspectable object;
				if (FAILED(m_diagnostics->GetIInspectableFromHandle(handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(object)))) || !object) return;
				namespace primitives = wux::Controls::Primitives;
				if (const auto list = object.try_as<primitives::ListViewItemPresenter>())
					Boost({ list.PointerOverBackground(), list.PressedBackground() }, L"list item");
				else if (const auto grid = object.try_as<primitives::GridViewItemPresenter>())
					Boost({ grid.PointerOverBackground() }, L"grid item");
			}
			catch (...) {}
		}

		void TakeCard(InstanceHandle handle)
		{
			try
			{
				winrt::Windows::Foundation::IInspectable object;
				if (FAILED(m_diagnostics->GetIInspectableFromHandle(handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(object)))) || !object) return;
				const auto card = object.as<wux::Controls::Control>();
				Boost({ card.Background() }, L"category card");
				// Its template is only there once it is loaded.
				card.Loaded([this](const winrt::Windows::Foundation::IInspectable& sender, auto&&)
				{
					try { BoostTree(sender.as<wux::DependencyObject>(), 4, L"category card"); }
					catch (...) {}
				});
			}
			catch (...) {}
		}

		// The hover and pressed fills are set as the state changes, so the tree is searched just after it has.
		void WatchHover(InstanceHandle handle)
		{
			try
			{
				winrt::Windows::Foundation::IInspectable object;
				if (FAILED(m_diagnostics->GetIInspectableFromHandle(handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(object)))) || !object) return;
				const auto element = object.as<wux::UIElement>();
				const wux::Input::PointerEventHandler look = [this](const winrt::Windows::Foundation::IInspectable& sender, const wux::Input::PointerRoutedEventArgs&)
				{
					try
					{
						const auto node = sender.as<wux::DependencyObject>();
						node.Dispatcher().RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::Low, [this, node]
						{
							try { BoostTree(node, 6, L"hover"); }
							catch (...) {}
						});
					}
					catch (...) {}
				};
				// The clear fill a hover starts from is taken once the tile is laid out, before its first hover fades.
				element.as<wux::FrameworkElement>().Loaded([this](const winrt::Windows::Foundation::IInspectable& sender, auto&&)
				{
					try { BoostTree(sender.as<wux::DependencyObject>(), 6, L"tile"); }
					catch (...) {}
				});
				element.PointerEntered(look);
				element.AddHandler(wux::UIElement::PointerPressedEvent(), winrt::box_value(look), true);
			}
			catch (...) {}
		}

		void WatchFill(const wux::Controls::Border& border, const std::wstring& from)
		{
			// Once per border. A border that went away leaves a dead entry, and a new one at its address is watched anew.
			auto& known = m_watched[winrt::get_abi(border)];
			if (known.get() == border) return;
			known = winrt::make_weak(border);
			Log(L"watching " + from);
			border.RegisterPropertyChangedCallback(wux::Controls::Border::BackgroundProperty(), [this](const wux::DependencyObject& sender, const wux::DependencyProperty&)
			{
				try
				{
					const auto fill = sender.as<wux::Controls::Border>().Background();
					Boost({ fill }, L"faded fill");
					Clear(fill, L"faded fill");
				}
				catch (...) {}
			});
		}

		void BoostTree(const wux::DependencyObject& node, int depth, std::wstring_view what)
		{
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int index = 0; index < count; ++index)
			{
				const auto child = wux::Media::VisualTreeHelper::GetChild(node, index);
				const auto element = child.try_as<wux::FrameworkElement>();
				const std::wstring from = std::wstring(what) + L" " + std::wstring(winrt::get_class_name(child)) + L" '" + std::wstring(element ? element.Name() : L"") + L"'";
				wux::Media::Brush fill{ nullptr };
				if (const auto border = child.try_as<wux::Controls::Border>()) fill = border.Background();
				else if (const auto panel = child.try_as<wux::Controls::Panel>()) fill = panel.Background();
				else if (const auto control = child.try_as<wux::Controls::Control>()) fill = control.Background();
				else if (const auto presenter = child.try_as<wux::Controls::ContentPresenter>()) fill = presenter.Background();
#ifdef FLUIDGLASS_LOGS
				// Every fill a hover shows, once, faint or not, so the log tells which one Start really uses.
				if (fill)
				{
					std::wstring seen = std::wstring(winrt::get_class_name(fill));
					if (const auto solid = fill.try_as<wux::Media::SolidColorBrush>())
					{
						const auto color = solid.Color();
						wchar_t argb[16];
						swprintf_s(argb, L" %02X%02X%02X%02X", color.A, color.R, color.G, color.B);
						seen += argb;
					}
					seen = L"seen " + seen + L" on " + from;
					if (m_types.insert(seen).second) Log(seen);
				}
#endif
				// A border that fades between its fills is a tile's hover. Start sets its hover fill a moment after the pointer
				// comes in, mostly after the search above, so the border tells us each time its fill changes.
				if (const auto border = child.try_as<wux::Controls::Border>(); border && border.BackgroundTransition()) WatchFill(border, from);
				Boost({ fill }, from);
				Clear(fill, from);
				if (depth > 0) BoostTree(child, depth - 1, what);
			}
		}

		// The theme's hover and pressed fills, wherever a part of the flyout takes them from. Looked up again at every
		// opening, as a theme change brings other brushes.
		static constexpr const wchar_t* HoverKeys[]
		{
			L"SubtleFillColorSecondaryBrush", L"SubtleFillColorTertiaryBrush",
			L"ListViewItemBackgroundPointerOver", L"ListViewItemBackgroundPressed",
			L"GridViewItemBackgroundPointerOver", L"GridViewItemBackgroundPressed",
			L"ItemContainerPointerOverBackground", L"ItemContainerPressedBackground",
			L"CardBackgroundFillColorDefaultBrush", L"CardBackgroundFillColorSecondaryBrush",
		};

		void BoostThemeFills()
		{
			try
			{
				const auto resources = wux::Application::Current().Resources();
				for (const wchar_t* key : HoverKeys)
				{
					const auto value = resources.TryLookup(winrt::box_value(key));
					if (!value && !m_keysLogged) Log(std::wstring(L"no ") + key);
					Boost({ value ? value.try_as<wux::Media::Brush>() : nullptr }, key);
				}
				if (const auto clear = resources.TryLookup(winrt::box_value(L"SubtleFillColorTransparentBrush")))
					Clear(clear.try_as<wux::Media::Brush>(), L"SubtleFillColorTransparentBrush");
			}
			catch (...) { if (!m_keysLogged) Log(L"no app resources"); }
			m_keysLogged = true;
		}

		void Clear(const wux::Media::Brush& brush, std::wstring_view from)
		{
			if (m_boost.AddClear(brush)) Log(L"clear fill from " + std::wstring(from) + L" made black");
		}

		void Boost(std::initializer_list<wux::Media::Brush> brushes, std::wstring_view from)
		{
			for (const auto& brush : brushes)
			{
				if (!m_boost.Add(brush)) continue;
				const auto color = m_boost.Last();
				wchar_t line[64];
				swprintf_s(line, L"fill %02X%02X%02X%02X from ", color.A, color.R, color.G, color.B);
				Log(line + std::wstring(from) + L" made stronger");
			}
		}

		// pillhost keeps this window while the setting is on. FindWindow works from inside the app container too.
		static bool GlassShown() { return FindWindowW(StartGlassClass, nullptr) != nullptr; }

		// Our fills only make sense over our glass; without it the flyout gets its own acrylic back.
		void Restyle(bool glass)
		{
			if (glass == m_glass) return;
			m_glass = glass;
			Log(glass ? L"glass is back, clear fills" : L"glass is gone, original acrylic");
			if (glass) BoostThemeFills();
			m_boost.Show(glass);
			for (const auto& item : m_restyled)
			{
				try { item.border.Background(glass ? item.ours : item.original); }
				catch (...) {}
			}
		}

		// Publishes where the flyout is on every frame, as XAML does not tell us when a parent moves it.
		// Asking for every frame keeps XAML drawing them, about 7% of a core in each process, so it is asked only
		// while the flyout is open or moving: the host wakes us when it opens (and so do the window and the tree),
		// and we rest once it has stood still for a second with the glass hidden.
		void Start()
		{
			if (m_publishing) return;
			m_publishing = true;
			m_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(StartShare), g_search ? SearchShareName : StartShareName);
			m_share = m_mapping ? static_cast<StartShare*>(MapViewOfFile(m_mapping, FILE_MAP_WRITE, 0, 0, sizeof(StartShare))) : nullptr;
			// The host waits on this rather than polling once a frame, which left the glass a frame behind the slide.
			m_moved = CreateEventW(nullptr, FALSE, FALSE, g_search ? SearchMovedName : StartMovedName);
			const HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, g_search ? SearchWakeName : StartWakeName);
			if (const auto core = winrt::Windows::UI::Core::CoreWindow::GetForCurrentThread())
			{
				HWND window{};
				if (const auto interop = core.try_as<ICoreWindowInterop>()) interop->get_WindowHandle(&window);
				m_window = window;
				// The host knows the window at once, even while the outline is held back (see Publish).
				if (m_share) m_share->window = reinterpret_cast<UINT64>(window);
				core.VisibilityChanged([this](auto&&, auto&&) { Wake(L"visibility"); });
				core.Activated([this](auto&&, const winrt::Windows::UI::Core::WindowActivatedEventArgs& args)
				{
					// On deactivation to another window/desktop (not taskbar right-click), hide Start's Composition
					// Visual before Windows' native slide-down shows, so it never ghosts behind our Close overlay.
					if (!g_search && args.WindowActivationState() == winrt::Windows::UI::Core::CoreWindowActivationState::Deactivated
						&& m_outline && m_glassVisible && !m_hiddenByLens && !m_lensPlaying && CanPreHideClose() && MotionSetting())
					{
						const HWND fg = GetForegroundWindow();
						wchar_t cls[32]{};
						const bool isTray = fg && GetClassNameW(fg, cls, ARRAYSIZE(cls))
							&& (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd"));
						// Going over to Search is not a close: Start stays up until Windows swaps the two.
						if (fg && fg != m_window && !isTray && !IsSearch(fg))
						{
							try
							{
								AwaitPicture();
								const ULONGLONG now = GetTickCount64();
								SetMenuOpacity(0.0);
								m_preHidden = true;
								m_preHiddenClose = true;
								m_preHiddenAt = now;
								m_hiddenByLens = true;
								m_hiddenSince = now;
							}
							catch (...) {}
						}
					}
					Wake(L"activated");
					// Announced to the host, but no close came of it.
					if (!g_search && !m_closeToken) PublishCloseAck(0);
				});
				const auto dispatcher = core.Dispatcher();
				if (wake) std::thread([this, wake, dispatcher]
				{
					while (WaitForSingleObject(wake, INFINITE) == WAIT_OBJECT_0)
					{
						dispatcher.RunAsync(winrt::Windows::UI::Core::CoreDispatcherPriority::High, [this] { Wake(L"host"); });
					}
				}).detach();
			}
			Log(L"publishing, window 0x" + Hex(reinterpret_cast<UINT64>(m_window)) + (m_share ? L"" : L", but no share") + (wake ? L"" : L", no wake event"));
			Wake(L"start");
		}

		// Whether the window is Search's. Clicked in Start's search box, Search takes the foreground 250 ms before Start gives
		// way to it. A menu hidden at once left the glass empty for all of that.
		static bool IsSearch(HWND window)
		{
			DWORD pid{};
			GetWindowThreadProcessId(window, &pid);
			const HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
			if (!process) return false;
			wchar_t path[MAX_PATH];
			DWORD size = ARRAYSIZE(path);
			const bool named = QueryFullProcessImageNameW(process, 0, path, &size) != FALSE;
			CloseHandle(process);
			const wchar_t* name = named ? wcsrchr(path, L'\\') : nullptr;
			return name && !_wcsicmp(name + 1, L"SearchHost.exe");
		}

		// Highest ancestor sharing MainMenu's exact box (the same root RoundCorners walks), so any outer border
		// drawn on a parent container is hidden and clipped together with MainMenu.
		wux::FrameworkElement LensRoot()
		{
			if (!m_outline) return nullptr;
			wux::FrameworkElement top = m_outline;
			try
			{
				const double width = m_outline.ActualWidth(), height = m_outline.ActualHeight();
				if (width > 0 && height > 0)
				{
					for (int up = 0; up < 4; ++up)
					{
						const auto parent = wux::Media::VisualTreeHelper::GetParent(top).try_as<wux::FrameworkElement>();
						double inset[4];
						if (!parent || CornersTouched(parent, width, height, inset) != 0xF) break;
						top = parent;
					}
				}
			}
			catch (...) {}
			return top;
		}

		void PublishCloseAck(LONG token)
		{
			if (!m_share || m_share->closeAck == token) return;
			InterlockedIncrement(&m_share->sequence);
			m_share->closeAck = token;
			InterlockedIncrement(&m_share->sequence);
			if (m_moved) SetEvent(m_moved);
		}

		// Tells the host that the menu is about to hide, and gives it a moment to put the menu's picture up first. Hidden
		// at once, the icons were gone for a frame or more before the picture came. The host needs a few ms, and sets the
		// hide bit once the picture is up. The menu does not visibly slide before 24 ms, so this never waits that long.
		void AwaitPicture()
		{
			const auto answered = [this]() { return (GetWindowLongPtrW(m_glassHwnd, GWLP_USERDATA) & StartGlassHideBit) != 0; };
			const LONG token = StartCloseToken(GetWindowLongPtrW(m_glassHwnd, GWLP_USERDATA));
			if (!token || !m_moved || answered()) return;
			const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
			if (!timer) return;
			PublishCloseAck(-token);
			LARGE_INTEGER due{};
			due.QuadPart = -5000;	// half a millisecond
			const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(StartPictureWait);
			while (!answered() && std::chrono::steady_clock::now() < until)
			{
				if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) || WaitForSingleObject(timer, 5) != WAIT_OBJECT_0) break;
			}
			CloseHandle(timer);
		}

		void EndCloseCommit()
		{
			if (!m_closeToken) return;
			m_closeToken = 0;
			m_closeCommit = nullptr;
			PublishCloseAck(0);
			if (m_closeRoot)
			{
				try { m_closeRoot.IsVisible(true); } catch (...) {}
				m_closeRoot = nullptr;
			}
		}

		// The close storyboard can move a container above MainMenu. Hide the Start
		// content visual while the host keeps the original glass in place.
		// Never change Search or take ownership of an already invisible root.
		void SyncCloseCommit(LONG token)
		{
			if (token != m_closeToken) EndCloseCommit();
			if (!token || !m_share) return;
			try
			{
				if (!m_closeToken)
				{
					m_closeToken = token;
					const auto root = m_outline.XamlRoot();
					const auto content = root ? root.Content() : nullptr;
					if (!content) return;
					const auto visual = wux::Hosting::ElementCompositionPreview::GetElementVisual(content);
					if (visual.IsVisible())
					{
						visual.IsVisible(false);
						m_closeRoot = visual;
					}
					m_closeCommit = visual.Compositor().RequestCommitAsync();
					PublishCloseAck(-token);
				}
				// Poll from the existing rendering loop. No blocking on the XAML
				// thread and no callbacks that could outlive a close or a new menu.
				if (m_closeCommit && m_closeCommit.Status() == winrt::Windows::Foundation::AsyncStatus::Completed)
				{
					m_closeCommit = nullptr;
					PublishCloseAck(token);
				}
			}
			catch (...) { m_closeCommit = nullptr; }	// host can still follow the native slide
		}

		void SetMenuOpacity(double opacity)
		{
			if (opacity > 0.01) EndCloseCommit();
			if (!m_lensTarget) m_lensTarget = LensRoot();
			const bool visible = opacity > 0.01;
			if (m_lensTarget)
			{
				m_lensTarget.Opacity(opacity);
				try { wux::Hosting::ElementCompositionPreview::GetElementVisual(m_lensTarget).IsVisible(visible); }
				catch (...) {}
			}
			if (m_outline && m_outline != m_lensTarget)
			{
				m_outline.Opacity(opacity);
				try { wux::Hosting::ElementCompositionPreview::GetElementVisual(m_outline).IsVisible(visible); }
				catch (...) {}
			}
		}

		void Wake(const wchar_t* by)
		{
			m_movedAt = GetTickCount64();
			m_lensWoken = true;	// an opening may follow: the lens gets ready while the menu is still parked
			// Pre-hide MainMenu as soon as Start activates while parked (80-100 ms before uncloak),
			// so Windows' native slide-up never flashes even a single frame before pillhost sets StartGlassHideBit.
			if (!g_search && m_parked && m_outline && m_glassSeen && !m_hiddenByLens && !m_lensPlaying && MotionSetting())
			{
				MONITORINFO mi{ sizeof(mi) };
				if (!IsRectEmpty(&m_last) && GetMonitorInfoW(MonitorFromRect(&m_last, MONITOR_DEFAULTTONEAREST), &mi) && m_last.top >= mi.rcWork.bottom)
				{
					try
					{
						SetMenuOpacity(0.0);
						m_preHidden = true;
						m_preHiddenClose = false;
						m_preHiddenAt = m_movedAt;
					}
					catch (...) {}
				}
			}
			SyncLensHost(m_movedAt, false);
			if (m_rendering) return;
			try { m_rendering = wux::Media::CompositionTarget::Rendering([this](auto&&, auto&&) { Publish(); }); }
			catch (...) { return; }
			m_wokeBy = by;
		}

		void Rest()
		{
			// Resting, we would not see the next opening in time: the menu goes back to Windows' own.
			if ((m_hiddenByLens || m_preHidden) && m_outline)
			{
				try { SetMenuOpacity(1.0); }
				catch (...) {}
				m_hiddenByLens = false;
				m_preHidden = false;
			}
			if (m_lensPlaying || m_lens != Lens::None) { LensOff(); m_lensPlaying = false; m_lens = Lens::None; }
			try { wux::Media::CompositionTarget::Rendering(m_rendering); }
			catch (...) {}
			m_rendering = {};
		}

		// Syncs MainMenu visibility and the expanding elliptical lens clip with pillhost's StartGlass window.
		// While Start slides invisibly (Open or Close), StartGlassHideBit holds MainMenu Opacity at 0
		// (with a 450 ms safety watchdog). Once Start arrives stationary at rest on Open, StartGlassLensOpenBit
		// drives MainMenu's clip directly on every CompositionTarget::Rendering tick and publishes the exact
		// phase (0..10000) to pillhost so OpenGlass.dll's StartLens shader stays in 1:1 lockstep even if XAML stalls.
		void PublishLensPhase(LONG phaseInt)
		{
			m_lensPhase = phaseInt;
			++m_lensSeq;
			if (!m_share) return;
			InterlockedIncrement(&m_share->sequence);
			m_share->lensSeq = m_lensSeq;
			m_share->lensPhase = m_lensPhase;
			InterlockedIncrement(&m_share->sequence);
			if (m_moved) SetEvent(m_moved);
		}

		void SyncLensHost(ULONGLONG now, bool onRenderFrame)
		{
			if (g_search || !m_outline) return;
			if (!m_glassHwnd || !IsWindow(m_glassHwnd)) m_glassHwnd = FindWindowW(StartGlassClass, nullptr);
			const LONG_PTR raw = m_glassHwnd ? GetWindowLongPtrW(m_glassHwnd, GWLP_USERDATA) : 0;
			const bool wantHide = (raw & StartGlassHideBit) != 0;
			const bool wantLensOpen = !m_lensBroken && (raw & StartGlassLensOpenBit) != 0;
			if (m_preHidden && (wantHide || wantLensOpen || !m_glassHwnd ||
				(m_preHiddenClose && !(raw & StartGlassCloseReadyBit)) || now - m_preHiddenAt >= 280))
				m_preHidden = false;
			const bool preClosing = m_preHidden && m_preHiddenClose && (raw & StartGlassCloseReadyBit);
			const LONG closeToken = (wantHide || preClosing) ? StartCloseToken(raw) : 0;
			if (!closeToken) EndCloseCommit();
			try
			{
				if (wantHide || m_preHidden)
				{
					if (!m_hiddenByLens)
					{
						m_hiddenByLens = true;
						m_hiddenSince = m_preHidden ? m_preHiddenAt : now;
						SetMenuOpacity(0.0);
					}
					else if (now - m_hiddenSince >= 750)
					{
						// Safety watchdog: never leave Start invisible if pillhost stalled or exited.
						SetMenuOpacity(1.0);
						m_preHidden = false;
					}
					else
					{
						// Re-assert Visual.IsVisible(false) against any XAML close storyboard touching Opacity.
						SetMenuOpacity(0.0);
					}
				}
				else if (m_hiddenByLens && !wantLensOpen)
				{
					m_hiddenByLens = false;
					SetMenuOpacity(1.0);
				}

				if (closeToken && m_hiddenByLens && now - m_hiddenSince < 750) SyncCloseCommit(closeToken);

				if (wantLensOpen && !m_lensPlaying)
				{
					const float width = static_cast<float>(m_outline.ActualWidth());
					const float height = static_cast<float>(m_outline.ActualHeight());
					if (width > 16.f && height > 16.f)
					{
						LensEnsure();
						const auto axRaw = static_cast<int16_t>(static_cast<uint16_t>((static_cast<uint64_t>(raw) >> StartGlassAnchorShift) & 0xFFFFull));
						float x = axRaw ? static_cast<float>(axRaw) * 0.25f : width * 0.5f;
						x = std::clamp(x, 0.f, width);
						const float y = height + 8.f;
						const float across = (std::max)(x, width - x) * 0.82f;
						const float rad = std::sqrt(across * across + y * y) + 10.f;
						m_lensFull = { rad / 0.82f, rad };
						m_lensShape.Center({ x, y });
						m_lensShape.StopAnimation(L"Radius");
						m_lensShape.Radius({ 0.f, 0.f });
						if (m_lensRing)
						{
							m_lensRing.Center({ x, y });
							m_lensRimVisual.Size({ width, height });
							m_lensRing.StopAnimation(L"Radius");
							m_lensRing.Radius({ 0.f, 0.f });
							m_lensRim.StopAnimation(L"Color");
							m_lensRim.Color(winrt::Windows::UI::Color{ 0, 215, 234, 255 });
							m_lensRimVisual.IsVisible(true);
						}
						// Unhide MainMenu while clipped to radius 0 so XAML completes its heavy post-open layout/raster pass
						// during the 2-frame warmup while StartGlass is still cloaked.
						SetMenuOpacity(1.0);
						m_hiddenByLens = false;
						m_preHidden = false;
						m_lensPlaying = true;
						m_lensWarmup = 2;
						m_lensStartQpc = 0;
						m_lensPhase = 0;
						m_lensAt = now;
						m_movedAt = now;
						Log(L"lens: lockstep open reveal armed (warmup)");
					}
				}
				else if (m_lensPlaying && wantLensOpen && now - m_lensAt < 650)
				{
					m_movedAt = now;
					if (onRenderFrame)
					{
						if (m_lensWarmup > 0)
						{
							--m_lensWarmup;
							if (m_lensWarmup == 0)
							{
								LARGE_INTEGER qpc{};
								QueryPerformanceCounter(&qpc);
								m_lensStartQpc = static_cast<UINT64>(qpc.QuadPart);
								const float phase = 0.02f;
								const float eased = phase * phase * (3.f - 2.f * phase);
								m_lensShape.Radius({ m_lensFull.x * eased, m_lensFull.y * eased });
								if (m_lensRing)
								{
									m_lensRing.Radius({ m_lensFull.x * eased, m_lensFull.y * eased });
									m_lensRim.Color(winrt::Windows::UI::Color{ 8, 215, 234, 255 });
								}
								PublishLensPhase(static_cast<LONG>(std::lround(phase * 10000.f)));
								Log(L"lens: lockstep open reveal started");
							}
						}
						else
						{
							LARGE_INTEGER qpc{}, freq{};
							QueryPerformanceCounter(&qpc);
							QueryPerformanceFrequency(&freq);
							const double elapsedMs = static_cast<double>(qpc.QuadPart - m_lensStartQpc) * 1000.0 / (std::max)(1LL, freq.QuadPart);
							const float phase = std::clamp(static_cast<float>(elapsedMs / 260.0), 0.02f, 1.f);
							const float eased = phase * phase * (3.f - 2.f * phase);
							m_lensShape.Radius({ m_lensFull.x * eased, m_lensFull.y * eased });
							if (m_lensRing)
							{
								m_lensRing.Radius({ m_lensFull.x * eased, m_lensFull.y * eased });
								const uint8_t alpha = static_cast<uint8_t>(std::lround(96.f * std::sin(3.14159265f * phase)));
								m_lensRim.Color(winrt::Windows::UI::Color{ alpha, 215, 234, 255 });
							}
							const LONG phaseInt = static_cast<LONG>(std::lround(phase * 10000.f));
							if (phaseInt != m_lensPhase) PublishLensPhase(phaseInt);
						}
					}
				}
				else if (m_lensPlaying && (!wantLensOpen || now - m_lensAt >= 650))
				{
					LensOff();
					m_lensPlaying = false;
					m_lensWarmup = 0;
				}
			}
			catch (...)
			{
				m_lensBroken = true;
				LensOff();
				m_lensPlaying = false;
				m_lensWarmup = 0;
				try { SetMenuOpacity(1.0); } catch (...) {}
				m_hiddenByLens = false;
				m_preHidden = false;
			}
		}

		// The glass lens (FluidGlassMotion, on by default): Start's menu opens as an ellipse that widens from just under
		// the Start button, a light rim on its edge, and closes back into it. Composition animations draw it, so a busy UI
		// thread does not stall it. The opening is the menu leaving its parked place below the screen while we are awake,
		// the closing is the menu sliding down at its full size. Anything unexpected leaves the menu as Windows draws it.
		// Hidden: parked, lens shut, ready for an opening that should follow within LensReadyMs. Parked: parked, no lens.
		enum class Lens { None, Parked, Hidden, Opening, Open, Closing };
		static constexpr ULONGLONG LensReadyMs = 300;
		// Off until Start's own slide can be stopped: the lens cut only the content while the menu slid, which looked
		// like a glitch. SlideTrace logs what carries the slide.
		static constexpr bool LensShown = false;
		using float2 = winrt::Windows::Foundation::Numerics::float2;

		bool CanPreHideClose() const
		{
			return m_glassHwnd && (GetWindowLongPtrW(m_glassHwnd, GWLP_USERDATA) & StartGlassCloseReadyBit);
		}

		static bool MotionSetting()
		{
			DWORD value = 1, size = sizeof(value);
			if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassMotion", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
			{
				value = 1;
				size = sizeof(value);
				if (RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassMotion", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) value = 1;
			}
			BOOL animate = TRUE;
			SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
			return value && animate;
		}

		// The Start button's middle on screen, from the taskbar pills' share: the first button of the apps group.
		// LONG_MIN when unknown.
		LONG StartButtonX(double scale)
		{
			if (!m_pills)
			{
				if (const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, PillShareName))
				{
					m_pills = static_cast<const PillShare*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, sizeof(PillShare)));
					if (m_pills) m_pillMapping = mapping;
					else CloseHandle(mapping);
				}
			}
			const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
			RECT taskbar{};
			if (!m_pills || !tray || !GetWindowRect(tray, &taskbar)) return LONG_MIN;
			for (int attempt = 0; attempt < 4; ++attempt)
			{
				const LONG before = m_pills->sequence;
				if (before & 1) continue;
				const RECT apps = m_pills->groups[0];
				if (m_pills->sequence != before) continue;
				if (IsRectEmpty(&apps)) return LONG_MIN;
				return taskbar.left + apps.left + std::lround(22 * scale);
			}
			return LONG_MIN;
		}

		void LensEnsure()
		{
			namespace hosting = wux::Hosting;
			m_lensTarget = LensRoot();
			const auto target = m_lensTarget ? m_lensTarget : m_outline;
			const auto visual = hosting::ElementCompositionPreview::GetElementVisual(target);
			if (!m_lensClip)
			{
				const auto compositor = visual.Compositor();
				m_lensShape = compositor.CreateEllipseGeometry();
				m_lensClip = compositor.CreateGeometricClip(m_lensShape);
				m_lensEase = compositor.CreateCubicBezierEasingFunction({ 0.333f, 0.f }, { 0.667f, 1.f });
				// The rim only where Start keeps no child visual of its own on the menu.
				if (!hosting::ElementCompositionPreview::GetElementChildVisual(target))
				{
					m_lensRing = compositor.CreateEllipseGeometry();
					m_lensRim = compositor.CreateColorBrush(winrt::Windows::UI::Color{ 0, 189, 222, 255 });
					const auto ring = compositor.CreateSpriteShape(m_lensRing);
					ring.StrokeBrush(m_lensRim);
					ring.StrokeThickness(3.f);	// subtle inner rim merged with StartGlass's shader rim
					m_lensRimVisual = compositor.CreateShapeVisual();
					m_lensRimVisual.Shapes().Append(ring);
					m_lensRimVisual.Clip(compositor.CreateInsetClip());
					m_lensRimVisual.IsVisible(false);
					hosting::ElementCompositionPreview::SetElementChildVisual(target, m_lensRimVisual);
				}
			}
			if (!m_lensAttached)
			{
				visual.Clip(m_lensClip);
				m_lensAttached = true;
				if (!m_lensLogged)
				{
					m_lensLogged = true;
					Log(std::wstring(L"lens: clip ") + (visual.Clip() ? L"attached" : L"refused") + (m_lensRimVisual ? L", rim on" : L", no rim"));
				}
			}
		}

		// The lens middle sits 8 DIPs under the menu, below the Start button (the menu's middle if that is elsewhere).
		// Its full size reaches the farthest corner, wider than tall as in GlassMotion.hlsl. Menu DIPs.
		float2 LensPlace(const RECT& menu, double scale)
		{
			const float width = static_cast<float>(m_outline.ActualWidth()), height = static_cast<float>(m_outline.ActualHeight());
			float x = width / 2;
			const LONG button = StartButtonX(scale);
			if (button != LONG_MIN && button >= menu.left && button <= menu.right) x = static_cast<float>((button - menu.left) / scale);
			const float y = height + 8;
			const float across = (std::max)(x, width - x) * 0.82f;
			const float radius = std::sqrt(across * across + y * y) + 8;
			m_lensShape.Center({ x, y });
			if (m_lensRing)
			{
				m_lensRing.Center({ x, y });
				m_lensRimVisual.Size({ width, height });
			}
			return { radius / 0.82f, radius };
		}

		void LensHide(const RECT& menu, double scale)
		{
			LensEnsure();
			LensPlace(menu, scale);
			m_lensShape.StopAnimation(L"Radius");
			m_lensShape.Radius({ 0, 0 });
			if (m_lensRing)
			{
				m_lensRing.StopAnimation(L"Radius");
				m_lensRim.StopAnimation(L"Color");
				m_lensRimVisual.IsVisible(false);
			}
			m_lens = Lens::Hidden;
		}

		void LensPlay(bool open, const RECT& menu, double scale, ULONGLONG now)
		{
			LensEnsure();
			const float2 full = LensPlace(menu, scale);
			const auto compositor = m_lensShape.Compositor();
			const auto duration = std::chrono::milliseconds(open ? 240 : 180);
			const auto radius = compositor.CreateVector2KeyFrameAnimation();
			radius.InsertKeyFrame(0.f, open ? float2{} : full);
			radius.InsertKeyFrame(1.f, open ? full : float2{}, m_lensEase);
			radius.Duration(duration);
			m_lensShape.StartAnimation(L"Radius", radius);
			if (m_lensRing)
			{
				m_lensRing.StartAnimation(L"Radius", radius);
				const auto rim = compositor.CreateColorKeyFrameAnimation();
				rim.InsertKeyFrame(0.f, winrt::Windows::UI::Color{ 0, 189, 222, 255 });
				rim.InsertKeyFrame(0.5f, winrt::Windows::UI::Color{ 150, 189, 222, 255 });
				rim.InsertKeyFrame(1.f, winrt::Windows::UI::Color{ 0, 189, 222, 255 });
				rim.Duration(duration);
				m_lensRim.StartAnimation(L"Color", rim);
				m_lensRimVisual.IsVisible(true);
			}
			m_lens = open ? Lens::Opening : Lens::Closing;
			m_lensAt = now;
		}

		void LensOff()
		{
			if (!m_lensClip) return;
			try
			{
				const auto target = m_lensTarget ? m_lensTarget : m_outline;
				if (m_lensAttached && target) wux::Hosting::ElementCompositionPreview::GetElementVisual(target).Clip(nullptr);
				m_lensAttached = false;
				m_lensShape.StopAnimation(L"Radius");
				if (m_lensRing)
				{
					m_lensRing.StopAnimation(L"Radius");
					m_lensRim.StopAnimation(L"Color");
					m_lensRimVisual.IsVisible(false);
				}
			}
			catch (...) {}
		}

		// Once a frame while awake, before the menu's place goes out. last is where it was the frame before.
		void LensFrame(const RECT& menu, double scale, ULONGLONG now)
		{
			if (g_search || m_lensBroken || !m_outline) return;
			try
			{
				if (!m_lensOn)
				{
					if (m_lens != Lens::None) { LensOff(); m_lens = Lens::None; }
					return;
				}
				MONITORINFO monitor{ sizeof(monitor) };
				if (IsRectEmpty(&menu) || !GetMonitorInfoW(MonitorFromRect(&menu, MONITOR_DEFAULTTONEAREST), &monitor)) return;
				const bool woken = m_lensWoken;
				m_lensWoken = false;
				if (menu.top >= monitor.rcWork.bottom)
				{
					// Shut the lens when the menu has just parked or Start has just woken us. An opening that does not come
					// soon (or one XAML never shows as a move) must not find the menu shut.
					const bool rewake = woken && (m_lens == Lens::None || (m_lens == Lens::Parked && now - m_lensAt >= 1000));
					if (rewake || (m_lens != Lens::Hidden && m_lens != Lens::Parked))
					{
						LensHide(menu, scale);
						m_lensAt = now;
					}
					else if (m_lens == Lens::Hidden && now - m_lensAt >= LensReadyMs)
					{
						LensOff();
						m_lens = Lens::Parked;
						// Start up front while XAML still has its menu parked: its opening does not show here as a move.
						if (GetForegroundWindow() == m_window)
						{
							m_lensBroken = true;
							Log(L"lens: Start is up while its menu shows parked, no lens until Start restarts");
						}
					}
					return;
				}
				const bool sameSize = menu.right - menu.left == m_last.right - m_last.left && menu.bottom - menu.top == m_last.bottom - m_last.top;
				switch (m_lens)
				{
				case Lens::None:
				case Lens::Parked:
					// Already on its way when we looked: this opening goes without the lens, its closing may still have it.
					m_lens = Lens::Open;
					break;
				case Lens::Hidden:
					LensPlay(true, menu, scale, now);
					Log(L"lens: opening");
					break;
				case Lens::Opening:
					if (now - m_lensAt >= 300) { LensOff(); m_lens = Lens::Open; }
					break;
				case Lens::Open:
					if (!IsRectEmpty(&m_last) && sameSize && menu.top > m_last.top + 2)
					{
						LensPlay(false, menu, scale, now);
						Log(L"lens: closing");
					}
					break;
				case Lens::Closing:
					// Still on screen well after: Start stayed up after all.
					if (now - m_lensAt >= 400)
					{
						LensOff();
						m_lens = Lens::Open;
						Log(L"lens: Start stayed up, menu shown again");
					}
					break;
				default:
					break;
				}
			}
			catch (...)
			{
				m_lensBroken = true;
				Log(L"lens: composition failed, the menu keeps Windows' own opening");
				LensOff();
				m_lens = Lens::None;
			}
		}

#ifdef FLUIDGLASS_LOGS
		// Diagnostic, -dev only: which element of Start's tree carries its slide. The tree from the menu up is logged
		// parked, on the first three frames of an opening, and at rest, for the first three openings.
		static std::wstring Number(double value)
		{
			wchar_t text[32];
			swprintf_s(text, L"%.1f", value);
			return text;
		}

		void LogSlide(const wchar_t* when)
		{
			try
			{
				std::wstring line = std::wstring(L"slide ") + when + L":";
				wux::DependencyObject node = m_outline;
				for (int depth = 0; node && depth < 24; ++depth)
				{
					const auto parent = wux::Media::VisualTreeHelper::GetParent(node);
					std::wstring type{ winrt::get_class_name(node) };
					const size_t dot = type.rfind(L'.');
					if (dot != std::wstring::npos) type.erase(0, dot + 1);
					line += L" | " + type;
					if (const auto named = node.try_as<wux::FrameworkElement>())
					{
						if (!named.Name().empty()) line += L"#" + std::wstring(named.Name());
						if (const auto margin = named.Margin(); margin.Top || margin.Bottom) line += L" m" + Number(margin.Top) + L"," + Number(margin.Bottom);
					}
					if (const auto element = node.try_as<wux::UIElement>())
					{
						wux::UIElement above{ nullptr };
						if (parent) above = parent.try_as<wux::UIElement>();
						if (above)
						{
							const auto at = element.TransformToVisual(above).TransformPoint({ 0, 0 });
							if (at.X || at.Y) line += L" @" + Number(at.X) + L"," + Number(at.Y);
						}
						const auto shift = element.Translation();
						if (shift.x || shift.y) line += L" T" + Number(shift.x) + L"," + Number(shift.y);
						if (const auto transform = element.RenderTransform())
						{
							if (const auto move = transform.try_as<wux::Media::TranslateTransform>())
							{
								if (move.X() || move.Y()) line += L" RT" + Number(move.X()) + L"," + Number(move.Y());
							}
							else if (const auto mixed = transform.try_as<wux::Media::CompositeTransform>())
								line += L" CT" + Number(mixed.TranslateX()) + L"," + Number(mixed.TranslateY()) + L" s" + Number(mixed.ScaleY());
							else if (const auto matrix = transform.try_as<wux::Media::MatrixTransform>())
							{
								const auto m = matrix.Matrix();
								if (m.OffsetX || m.OffsetY || m.M22 != 1) line += L" MT" + Number(m.OffsetX) + L"," + Number(m.OffsetY) + L" s" + Number(m.M22);
							}
							else line += L" RT:" + std::wstring(winrt::get_class_name(transform));
						}
						if (element.Opacity() != 1) line += L" o" + Number(element.Opacity());
						if (element.Visibility() != wux::Visibility::Visible) line += L" hidden";
					}
					node = parent;
				}
				Log(line);
			}
			catch (...)
			{
				Log(std::wstring(L"slide ") + when + L": tree walk failed");
			}
		}

		// What could move FrameRoot: the margins, visual states and storyboard resources of each element from the menu
		// up, with what each animation targets. Logged parked and at rest, once each.
		static std::wstring ShortType(const winrt::Windows::Foundation::IInspectable& object)
		{
			std::wstring type{ winrt::get_class_name(object) };
			const size_t dot = type.rfind(L'.');
			if (dot != std::wstring::npos) type.erase(0, dot + 1);
			return type;
		}

		static std::wstring Describe(const wux::Media::Animation::Storyboard& board)
		{
			namespace animation = wux::Media::Animation;
			std::wstring text;
			int count = 0;
			for (const auto& timeline : board.Children())
			{
				if (++count > 10) { text += L" ..."; break; }
				text += L" [" + ShortType(timeline) + L" " + std::wstring(animation::Storyboard::GetTargetName(timeline)) + L"." +
					std::wstring(animation::Storyboard::GetTargetProperty(timeline)) + L"]";
			}
			return text;
		}

		void LogSlideStates(const wchar_t* when)
		{
			try
			{
				wux::DependencyObject node = m_outline;
				for (int depth = 0; node && depth < 24; ++depth)
				{
					if (const auto element = node.try_as<wux::FrameworkElement>())
					{
						std::wstring line;
						const auto margin = element.Margin();
						if (margin.Top || margin.Bottom || margin.Left) line += L" margin " + Number(margin.Left) + L"," + Number(margin.Top) + L"," + Number(margin.Bottom);
						for (const auto& group : wux::VisualStateManager::GetVisualStateGroups(element))
						{
							line += L" group " + std::wstring(group.Name()) + L"=" + (group.CurrentState() ? std::wstring(group.CurrentState().Name()) : std::wstring(L"-"));
							for (const auto& state : group.States())
								if (const auto board = state.Storyboard()) line += L" {" + std::wstring(state.Name()) + L":" + Describe(board) + L"}";
						}
						for (const auto& entry : element.Resources())
						{
							if (const auto board = entry.Value().try_as<wux::Media::Animation::Storyboard>())
								line += L" res " + std::wstring(winrt::unbox_value_or<winrt::hstring>(entry.Key(), L"?")) + Describe(board);
						}
						if (!line.empty()) Log(std::wstring(L"slide states ") + when + L" " + ShortType(element) + L"#" + std::wstring(element.Name()) + L":" + line);
					}
					node = wux::Media::VisualTreeHelper::GetParent(node);
				}
				Log(std::wstring(L"slide states ") + when + L" done");
			}
			catch (...)
			{
				Log(std::wstring(L"slide states ") + when + L": walk failed");
			}
		}

		void SlideTrace(const RECT& menu, ULONGLONG now)
		{
			if (g_search || m_slideLogs >= 3 || IsRectEmpty(&menu) || !m_outline) return;
			MONITORINFO monitor{ sizeof(monitor) };
			if (!GetMonitorInfoW(MonitorFromRect(&menu, MONITOR_DEFAULTTONEAREST), &monitor)) return;
			if (menu.top >= monitor.rcWork.bottom)
			{
				if (!m_slideArmed)
				{
					m_slideArmed = true;
					LogSlide(L"parked");
					if (m_statesLogged == 0) { ++m_statesLogged; LogSlideStates(L"parked"); }
				}
				m_slideRestAt = 0;
				return;
			}
			if (m_slideArmed)
			{
				m_slideArmed = false;
				m_slideFrames = 3;
				m_slideRestAt = now + 700;
			}
			if (m_slideFrames)
			{
				--m_slideFrames;
				LogSlide(L"moving");
			}
			else if (m_slideRestAt && now >= m_slideRestAt)
			{
				m_slideRestAt = 0;
				++m_slideLogs;
				LogSlide(L"rest");
				if (m_statesLogged == 1) { ++m_statesLogged; LogSlideStates(L"rest"); }
			}
		}
#endif

		void Publish()
		{
			const ULONGLONG now = GetTickCount64();
			// Until the glass has shown once, the flyout keeps its own acrylic, looked at on every frame. A Start opened
			// just after we got in does not park its menu, so the glass does not follow it, and with clear fills it showed
			// nothing at all.
			if (now - m_glassChecked >= 250 || !m_glassSeen)
			{
				m_glassChecked = now;
				const HWND glass = FindWindowW(StartGlassClass, nullptr);
				m_glassHwnd = glass;
				// The host keeps the glass out and cloaks it while unneeded, so it says in the window's user data
				// whether the glass shows, and its corner radius. The radius is kept while the glass rests.
				const LONG_PTR raw = glass ? GetWindowLongPtrW(glass, GWLP_USERDATA) : 0;
				const LONG_PTR data = raw & StartGlassRadiusMask;
				m_glassVisible = data != 0;
				if (m_glassVisible) m_glassSeen = true;
				if (data) m_radius = data;
				else if (!glass) m_radius = 0;
				Restyle(glass && m_glassSeen);
				RoundCorners();
				m_lensOn = false;
			}
			SyncLensHost(now, true);
			RECT menu{};
			double scale = 1;
			try
			{
				if (m_outline && m_outline.ActualWidth() > 0 && m_outline.XamlRoot())
				{
					scale = m_outline.XamlRoot().RasterizationScale();
					const auto origin = m_outline.TransformToVisual(nullptr).TransformPoint({ 0, 0 });
					RECT frame{};
					GetWindowRect(m_window, &frame);
					menu.left = frame.left + static_cast<LONG>(std::lround(origin.X * scale));
					menu.top = frame.top + static_cast<LONG>(std::lround(origin.Y * scale));
					menu.right = menu.left + static_cast<LONG>(std::lround(m_outline.ActualWidth() * scale));
					menu.bottom = menu.top + static_cast<LONG>(std::lround(m_outline.ActualHeight() * scale));
				}
			}
			catch (...) {}
			if (m_wokeBy)
			{
				// Once per opening: a menu top still below the screen means we woke before the slide.
				Log(std::wstring(L"awake by ") + m_wokeBy + L", menu top " + std::to_wstring(menu.top));
				m_wokeBy = nullptr;
				if (m_glass) BoostThemeFills();
			}
			// A fresh Start keeps its menu where it laid it out, on screen, until its first opening is under way, then
			// mostly drops it below the screen and slides it up from there. Followed before that, the glass came out at the
			// top before the menu did. Opened soon after sign-in, it sometimes slides the menu up without ever moving it
			// in XAML, so the outline goes out marked, and the host slides the glass up on its own.
			bool unparked = false;
			if (!g_search && !m_parked)
			{
				MONITORINFO monitor{ sizeof(monitor) };
				if (!IsRectEmpty(&menu) && GetMonitorInfoW(MonitorFromRect(&menu, MONITOR_DEFAULTTONEAREST), &monitor) && menu.top >= monitor.rcWork.bottom)
				{
					m_parked = true;
					Log(L"menu parked, the glass follows it from here");
				}
				else unparked = !IsRectEmpty(&menu);
			}
#ifdef FLUIDGLASS_LOGS
			SlideTrace(menu, now);
#endif
			// If Start begins sliding down to close while open, hide MainMenu immediately so it never doubles behind the shrinking lens overlay.
			if (!g_search && m_outline && (m_glassVisible || m_glassSeen) && !m_hiddenByLens && !m_lensPlaying && !IsRectEmpty(&menu) && !IsRectEmpty(&m_last)
				&& menu.right - menu.left == m_last.right - m_last.left
				&& menu.bottom - menu.top == m_last.bottom - m_last.top
				&& menu.top > m_last.top && CanPreHideClose() && MotionSetting())
			{
				try
				{
					SetMenuOpacity(0.0);
					m_preHidden = true;
					m_preHiddenClose = true;
					m_preHiddenAt = now;
					m_hiddenByLens = true;
					m_hiddenSince = now;
					SyncLensHost(now, false);
				}
				catch (...) {}
			}
			// SyncLensHost handles the Start lens reveal clip directly above.
			if ((EqualRect(&menu, &m_last) && unparked == m_lastUnparked) || !m_share)
			{
				if (now - m_movedAt >= 1000 && !m_glassVisible) Rest();
				return;
			}
			m_movedAt = now;
			const bool resized = menu.right - menu.left != m_last.right - m_last.left || menu.bottom - menu.top != m_last.bottom - m_last.top;
			m_last = menu;
			m_lastUnparked = unparked;
			InterlockedIncrement(&m_share->sequence);
			m_share->window = reinterpret_cast<UINT64>(m_window);
			m_share->menu = menu;
			m_share->unparked = unparked;
			m_share->lensSeq = m_lensSeq;
			m_share->lensPhase = m_lensPhase;
			InterlockedIncrement(&m_share->sequence);
			if (m_moved) SetEvent(m_moved);
			// After the outline went out, so the glass never waits for this.
			if (resized) RoundCorners();
		}

		// The glass under the flyout takes the Corner radius setting, while the flyout's own fill and outline keep Windows'
		// 8 px, which showed past the glass in its corners. So under our glass every part that sits in a corner of the
		// outline is rounded there like the glass, less how far in it sits, and gets its own corners back without it.
		// Only corners Windows rounds are touched, and only parts within CornerSlack DIPs of a corner of the outline.
		static constexpr double CornerSlack = 2.5;

		static double Corner(const wux::CornerRadius& corners, int at)
		{
			return at == 0 ? corners.TopLeft : at == 1 ? corners.TopRight : at == 2 ? corners.BottomRight : corners.BottomLeft;
		}

		static void SetCorner(wux::CornerRadius& corners, int at, double value)
		{
			(at == 0 ? corners.TopLeft : at == 1 ? corners.TopRight : at == 2 ? corners.BottomRight : corners.BottomLeft) = value;
		}

		static std::optional<wux::CornerRadius> CornersOf(const wux::DependencyObject& node)
		{
			namespace controls = wux::Controls;
			if (const auto border = node.try_as<controls::Border>()) return border.CornerRadius();
			if (const auto grid = node.try_as<controls::Grid>()) return grid.CornerRadius();
			if (const auto stack = node.try_as<controls::StackPanel>()) return stack.CornerRadius();
			if (const auto relative = node.try_as<controls::RelativePanel>()) return relative.CornerRadius();
			if (const auto presenter = node.try_as<controls::ContentPresenter>()) return presenter.CornerRadius();
			if (const auto control = node.try_as<controls::Control>()) return control.CornerRadius();
			return std::nullopt;
		}

		static void SetCorners(const wux::DependencyObject& node, const wux::CornerRadius& corners)
		{
			namespace controls = wux::Controls;
			if (const auto border = node.try_as<controls::Border>()) border.CornerRadius(corners);
			else if (const auto grid = node.try_as<controls::Grid>()) grid.CornerRadius(corners);
			else if (const auto stack = node.try_as<controls::StackPanel>()) stack.CornerRadius(corners);
			else if (const auto relative = node.try_as<controls::RelativePanel>()) relative.CornerRadius(corners);
			else if (const auto presenter = node.try_as<controls::ContentPresenter>()) presenter.CornerRadius(corners);
			else if (const auto control = node.try_as<controls::Control>()) control.CornerRadius(corners);
		}

		// Which corners of the outline the element sits in, and how far in it sits at each (TopLeft, TopRight,
		// BottomRight, BottomLeft, as in CornerRadius). A bit per corner.
		int CornersTouched(const wux::FrameworkElement& element, double width, double height, double inset[4]) const
		{
			const double ew = element.ActualWidth(), eh = element.ActualHeight();
			if (!(ew > 0 && eh > 0)) return 0;
			const auto box = element.TransformToVisual(m_outline).TransformBounds({ 0, 0, static_cast<float>(ew), static_cast<float>(eh) });
			const double left = box.X, top = box.Y, right = width - (box.X + box.Width), bottom = height - (box.Y + box.Height);
			const double apart[4] = { (std::max)(std::abs(left), std::abs(top)), (std::max)(std::abs(right), std::abs(top)),
				(std::max)(std::abs(right), std::abs(bottom)), (std::max)(std::abs(left), std::abs(bottom)) };
			int touched = 0;
			for (int at = 0; at < 4; ++at)
			{
				inset[at] = apart[at];
				if (apart[at] <= CornerSlack) touched |= 1 << at;
			}
			return touched;
		}

		void RoundCorners()
		{
			if (!m_glass || m_radius <= 0 || !m_outline)
			{
				RestoreCorners();
				return;
			}
			try
			{
				const double width = m_outline.ActualWidth(), height = m_outline.ActualHeight();
				if (!(width > 0 && height > 0)) return;
				const double radius = (m_radius - 1) / 100.0;
				// Parents with the outline's own box may draw part of it too, so the search starts at the highest of them.
				wux::FrameworkElement top = m_outline;
				for (int up = 0; up < 4; ++up)
				{
					const auto parent = wux::Media::VisualTreeHelper::GetParent(top).try_as<wux::FrameworkElement>();
					double inset[4];
					if (!parent || CornersTouched(parent, width, height, inset) != 0xF) break;
					top = parent;
				}
				int changed = 0;
				Visit(top, width, height, radius, 0, changed);
				if (changed && radius != m_radiusLogged)
				{
					m_radiusLogged = radius;
					Log(L"corners rounded to " + std::to_wstring(radius) + L" DIPs, " + std::to_wstring(changed) + L" parts");
				}
				else if (!changed && m_rounded.empty() && !m_noneLogged)
				{
					m_noneLogged = true;
					Log(L"no corners to round under the outline, " + std::to_wstring(width) + L" x " + std::to_wstring(height) + L" DIPs");
				}
			}
			catch (...) {}
			// Search adds its parts again at each opening, so the ones that went away are let go now and then.
			if (m_rounded.size() > 64)
			{
				for (auto it = m_rounded.begin(); it != m_rounded.end();) it = it->second.element.get() ? std::next(it) : m_rounded.erase(it);
			}
		}

		// Down the tree only through parts that sit in a corner of the outline: nothing below the others reaches one.
		void Visit(const wux::FrameworkElement& element, double width, double height, double radius, int depth, int& changed)
		{
			if (element.Visibility() != wux::Visibility::Visible) return;
			double inset[4];
			int touched = 0;
			try { touched = CornersTouched(element, width, height, inset); }
			catch (...) { return; }
			if (!touched) return;
			if (const auto current = CornersOf(element))
			{
				auto known = m_rounded.find(winrt::get_abi(element));
				if (known == m_rounded.end() || known->second.element.get() != element)
				{
					known = m_rounded.insert_or_assign(winrt::get_abi(element), Rounded{ winrt::make_weak(element.as<wux::DependencyObject>()), *current }).first;
				}
				wux::CornerRadius wanted = known->second.original;
				for (int at = 0; at < 4; ++at)
				{
					if ((touched & (1 << at)) && Corner(wanted, at) > 0) SetCorner(wanted, at, (std::max)(radius - inset[at], 0.0));
				}
				bool differs = false;
				for (int at = 0; at < 4; ++at) differs |= std::abs(Corner(wanted, at) - Corner(*current, at)) > 0.01;
				if (differs)
				{
					try
					{
						SetCorners(element, wanted);
						++changed;
#ifdef FLUIDGLASS_LOGS
						// Search's page sets these corners from some of its visual states too, which may outrank ours.
						const auto after = CornersOf(element);
						bool held = false;
						for (int at = 0; at < 4; ++at) held |= after && std::abs(Corner(*after, at) - Corner(wanted, at)) > 0.01;
						const std::wstring name(element.Name());
						if (held && m_held.insert(name).second) Log(L"corners of '" + name + L"' stay at " + std::to_wstring(Corner(*after, 0)) + L", something outranks ours");
#endif
					}
					catch (...) {}
				}
			}
			if (depth >= 16) return;
			const int children = wux::Media::VisualTreeHelper::GetChildrenCount(element);
			for (int index = 0; index < children; ++index)
			{
				if (const auto child = wux::Media::VisualTreeHelper::GetChild(element, index).try_as<wux::FrameworkElement>())
					Visit(child, width, height, radius, depth + 1, changed);
			}
		}

		void RestoreCorners()
		{
			if (m_rounded.empty()) return;
			for (const auto& [address, item] : m_rounded)
			{
				try { if (const auto element = item.element.get()) SetCorners(element, item.original); }
				catch (...) {}
			}
			m_rounded.clear();
			m_radiusLogged = -1;
			Log(L"corners back to the flyout's own");
		}

		struct Rounded
		{
			winrt::weak_ref<wux::DependencyObject> element;
			wux::CornerRadius original{};
		};

		std::atomic<ULONG> m_refs{ 1 };
		IUnknown* m_site{};
		IXamlDiagnostics* m_diagnostics{};
		std::vector<Restyled> m_restyled;
		FillBoost m_boost;
		int m_itemsTaken{}, m_cardsTaken{};
		bool m_keysLogged{};
		std::map<void*, winrt::weak_ref<wux::Controls::Border>> m_watched;
#ifdef FLUIDGLASS_LOGS
		std::set<std::wstring> m_types;
		std::set<std::wstring> m_held;	// parts whose rounding something else outranks, logged once
#endif
		bool m_glass{};
		ULONGLONG m_glassChecked{};
		wux::FrameworkElement m_outline{ nullptr };
		wux::FrameworkElement m_lensTarget{ nullptr };
		bool m_publishing{};
		HWND m_window{};
		HANDLE m_mapping{}, m_moved{};
		StartShare* m_share{};
		RECT m_last{};
		winrt::event_token m_rendering{};	// set while we ask for every frame
		ULONGLONG m_movedAt{};	// last move or wake
		bool m_glassVisible{};
		bool m_glassSeen{};	// the glass has shown since we got in
		const wchar_t* m_wokeBy{};
		bool m_parked{};	// Start's menu has been below the screen once
		bool m_lastUnparked{};
		LONG_PTR m_radius{};	// the glass corner radius, as pillhost last gave it in the glass window's user data
		std::map<void*, Rounded> m_rounded;	// the parts rounded like the glass, with their own corners
		double m_radiusLogged{ -1 };
		bool m_noneLogged{};
		// The glass lens, see LensFrame.
		Lens m_lens{};
		bool m_lensOn{};
		bool m_lensBroken{};
		// SlideTrace (logs only).
		int m_slideLogs{}, m_slideFrames{}, m_statesLogged{};
		bool m_slideArmed{};
		ULONGLONG m_slideRestAt{};
		bool m_lensAttached{};
		bool m_lensLogged{};
		bool m_lensWoken{};
		bool m_hiddenByLens{};
		bool m_preHidden{};
		bool m_preHiddenClose{};
		bool m_lensPlaying{};
		int m_lensWarmup{};
		ULONGLONG m_hiddenSince{};
		ULONGLONG m_preHiddenAt{};
		UINT64 m_lensStartQpc{};
		float2 m_lensFull{};
		LONG m_closeToken{};
		winrt::Windows::Foundation::IAsyncAction m_closeCommit{ nullptr };
		winrt::Windows::UI::Composition::Visual m_closeRoot{ nullptr };
		LONG m_lensSeq{};
		LONG m_lensPhase{};
		HWND m_glassHwnd{};
		ULONGLONG m_lensAt{};
		winrt::Windows::UI::Composition::CompositionEllipseGeometry m_lensShape{ nullptr }, m_lensRing{ nullptr };
		winrt::Windows::UI::Composition::CompositionGeometricClip m_lensClip{ nullptr };
		winrt::Windows::UI::Composition::CompositionEasingFunction m_lensEase{ nullptr };
		winrt::Windows::UI::Composition::CompositionColorBrush m_lensRim{ nullptr };
		winrt::Windows::UI::Composition::ShapeVisual m_lensRimVisual{ nullptr };
		HANDLE m_pillMapping{};
		const PillShare* m_pills{};
	};

	class Factory : public IClassFactory
	{
	public:
		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
		{
			if (riid == IID_IUnknown || riid == IID_IClassFactory) { *out = this; return S_OK; }
			*out = nullptr;
			return E_NOINTERFACE;
		}
		ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
		ULONG STDMETHODCALLTYPE Release() override { return 1; }
		HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) override
		{
			if (outer) return CLASS_E_NOAGGREGATION;
			auto* tap = new Tap();
			const HRESULT hr = tap->QueryInterface(riid, out);
			tap->Release();
			return hr;
		}
		HRESULT STDMETHODCALLTYPE LockServer(BOOL) override { return S_OK; }
	};
	Factory g_factory;

	// Both processes run one XAML thread, listening on VisualDiagConnection1. At sign-in the host may load us
	// before that thread starts, and 0x80070490 means nothing listens yet, so this keeps trying for a minute.
	DWORD WINAPI Attach(void*)
	{
		wchar_t location[MAX_PATH];
		GetModuleFileNameW(g_module, location, MAX_PATH);
		const HMODULE xaml = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		const auto initialize = xaml ? reinterpret_cast<InitializeXamlDiagnosticsEx_t>(GetProcAddress(xaml, "InitializeXamlDiagnosticsEx")) : nullptr;
		if (!initialize) { Log(L"no InitializeXamlDiagnosticsEx"); return 1; }
		const ULONGLONG start = GetTickCount64();
		HRESULT hr{};
		do
		{
			// Diagnostics initialize once per thread, hence a new thread per call.
			std::thread([&] { hr = initialize(L"VisualDiagConnection1", GetCurrentProcessId(), nullptr, location, CLSID_StartTap, nullptr); }).join();
			if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) break;
			Sleep(250);
		} while (GetTickCount64() - start < StartListenLimit);
		Log(SUCCEEDED(hr) ? L"attached after " + std::to_wstring(GetTickCount64() - start) + L" ms" : L"could not attach, error 0x" + Hex(static_cast<unsigned long>(hr)));
		return SUCCEEDED(hr) ? 0 : 1;
	}
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** out)
{
	if (clsid != CLSID_StartTap) return CLASS_E_CLASSNOTAVAILABLE;
	return g_factory.QueryInterface(riid, out);
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return S_FALSE; }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, void*)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		g_module = module;
		wchar_t exe[MAX_PATH];
		GetModuleFileNameW(nullptr, exe, MAX_PATH);
		const wchar_t* name = wcsrchr(exe, L'\\');
		g_search = name && _wcsicmp(name + 1, L"SearchHost.exe") == 0;
		if (name && (g_search || _wcsicmp(name + 1, L"StartMenuExperienceHost.exe") == 0))
		{
			// Pinned: XAML holds the TAP for the life of the process, and pillhost checks for this module before loading another.
			HMODULE pinned{};
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
			if (const HANDLE thread = CreateThread(nullptr, 0, Attach, nullptr, 0, nullptr)) CloseHandle(thread);
		}
	}
	return TRUE;
}
