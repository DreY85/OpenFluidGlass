// Fluid Glass taskbar, explorer side. Hides the taskbar's own background while pillhost.exe runs
// and publishes where the groups are (apps, tray, clock) so the host can draw a glass pill under each.
// Loaded into explorer by a short WH_CALLWNDPROC hook, then attaches itself as a XAML diagnostics TAP.
// It never touches an element while it is being added, only its parent, which is already in the tree.
// The approach follows TranslucentTB's ExplorerTAP (GPL-3.0, https://github.com/TranslucentTB/TranslucentTB).
#include <windows.h>
#include <ocidl.h>
#include <xamlOM.h>
#undef GetCurrentTime	// windows.h macro clashes with C++/WinRT
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Automation.Peers.h>
#include <cwchar>
#include <cwctype>
#include "pilllog.h"
#include "pilllayout.h"
#include "engraving.h"
#include "fillboost.h"

namespace wux = winrt::Windows::UI::Xaml;

// {5E0C2A37-7F3B-4B7C-9A3D-0B6F2F6E1B02}
static const CLSID CLSID_PillTap = { 0x5e0c2a37, 0x7f3b, 0x4b7c, { 0x9a, 0x3d, 0x0b, 0x6f, 0x2f, 0x6e, 0x1b, 0x02 } };
using InitializeXamlDiagnosticsEx_t = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);

namespace
{
	HMODULE g_module{};
	std::mutex g_logLock;
	// The endpoint Attach is loading the TAP through, read by SetSite on the XAML thread while Attach waits for the site.
	std::atomic<int> g_connection{ 1 };
	// Set by the TAP that found the taskbar. Every TAP of this copy shares it, whatever XAML thread it runs on.
	std::atomic<bool> g_found{};

	// Rare events only (attach, found, errors), so writing straight to the file is fine.
	void Log(const std::wstring& line)
	{
		std::lock_guard guard{ g_logLock };
		FILE* file = OpenLog(L"pilltap.txt");
		if (!file) return;
		SYSTEMTIME now{};
		GetLocalTime(&now);
		fwprintf(file, L"%02u:%02u:%02u.%03u explorer %lu: %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentProcessId(), line.c_str());
		fclose(file);
	}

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
			m_connection = g_connection;
			Log(L"site set in module 0x" + std::to_wstring(reinterpret_cast<ULONG_PTR>(g_module)) + L", connection " + std::to_wstring(m_connection) + L", thread " + std::to_wstring(GetCurrentThreadId()));
			wchar_t name[96];
			PillEventName(name, GetCurrentProcessId(), L"Site");
			if (const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, name)) { SetEvent(event); CloseHandle(event); }
			site->AddRef();
			m_site = site;
			// Lives as long as explorer: the handlers below keep using it.
			AddRef();
			std::thread([this]
			{
				IVisualTreeService3* tree{};
				if (SUCCEEDED(m_site->QueryInterface(__uuidof(IVisualTreeService3), reinterpret_cast<void**>(&tree))))
				{
					const HRESULT hr = tree->AdviseVisualTreeChange(this);
					Log(L"advise 0x" + std::to_wstring(static_cast<unsigned long>(hr)));
				}
			}).detach();
			return S_OK;
		}
		HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** out) override { return m_site ? m_site->QueryInterface(riid, out) : E_FAIL; }

		// Runs on the UI thread of the XAML endpoint this TAP came through, the taskbar's for the one that finds it.
		// Once any TAP of this copy has the taskbar, the others stop looking.
		HRESULT STDMETHODCALLTYPE OnVisualTreeChange(ParentChildRelation relation, VisualElement element, VisualMutationType mutation) override
		{
			if (mutation == Add)
			{
				// Only mark new backgrounds here. Measure after XAML has laid them out.
				if (m_started && element.Name && std::wcscmp(element.Name, L"BackgroundBorder") == 0) m_trayDirty = true;
				// Diagnostics for a TAP that never finds the taskbar: do additions reach it at all, and does it still look?
				const unsigned adds = ++m_adds;
				if (adds == 1 || adds == 10 || adds == 100 || adds == 1000 || adds == 10000)
					Log(Who() + std::to_wstring(adds) + L" additions, " + std::to_wstring(m_checked.size()) + L" parents checked" + (g_found ? L", taskbar already found" : L""));
				if (!m_started && !g_found && relation.Parent && m_checked.size() >= 4000 && !m_limitLogged)
				{
					m_limitLogged = true;
					Log(Who() + L"4000 parents checked, this TAP stops looking");
				}
			}
			if (mutation == Add && !m_started && !g_found && relation.Parent && m_checked.size() < 4000 && m_checked.insert(relation.Parent).second)
			{
				Find(relation.Parent);
			}
			// The strings are ours to free.
			SysFreeString(element.Type);
			SysFreeString(element.Name);
			SysFreeString(element.SrcInfo.FileName);
			SysFreeString(element.SrcInfo.Hash);
			return S_OK;
		}

	private:
		std::wstring Who() const
		{
			return L"connection " + std::to_wstring(m_connection) + L", thread " + std::to_wstring(GetCurrentThreadId()) + L": ";
		}
		// Logs the first time each way out of Find is taken, so a silent stop shows in the log.
		void Missed(int reason, const wchar_t* what)
		{
			if (!m_missed[reason]++) Log(Who() + L"find stopped, " + what);
		}

		// Climbs from a parent that just gained a child; if it sits in the taskbar, reads the taskbar's parts.
		void Find(InstanceHandle handle)
		{
			try
			{
				IXamlDiagnostics* diagnostics{};
				if (FAILED(m_site->QueryInterface(__uuidof(IXamlDiagnostics), reinterpret_cast<void**>(&diagnostics)))) { Missed(0, L"no IXamlDiagnostics"); return; }
				winrt::Windows::Foundation::IInspectable object;
				const HRESULT hr = diagnostics->GetIInspectableFromHandle(handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(object)));
				diagnostics->Release();
				if (FAILED(hr) || !object) { Missed(1, L"no object for the handle"); return; }
				auto current = object.try_as<wux::DependencyObject>();
				wux::DependencyObject top{ nullptr };
				bool taskbar = false;
				for (int depth = 0; current && depth < 60; ++depth)
				{
					const std::wstring name(winrt::get_class_name(current));
					if (name == L"Taskbar.TaskbarFrame" || name.rfind(L"SystemTray.", 0) == 0) taskbar = true;
					top = current;
					current = wux::Media::VisualTreeHelper::GetParent(current);
				}
				if (!top) { Missed(2, L"not a DependencyObject"); return; }
				// The roots XAML lists when the TAP attaches are already in place, not being added, so each
				// new root is searched downwards once in case it holds the taskbar. On build 26200 the
				// taskbar's island is not among them, and the host's nudge brings an addition inside it,
				// which names the taskbar on the way up.
				if (!taskbar && !m_roots.insert(winrt::get_abi(top)).second) { Missed(3, L"root already searched"); return; }
				m_frame = m_fill = m_stroke = m_repeater = m_trayGrid = nullptr;
				m_nodes = 0;
				Collect(top, 0);
				if (m_frame && m_fill && m_repeater && m_trayGrid) { if (!g_found.exchange(true)) Start(); }
				else if (taskbar) Log(L"taskbar found but parts missing");
				else if (m_rootsLogged < 8)
				{
					++m_rootsLogged;
					Log(Who() + L"searched root " + std::wstring(winrt::get_class_name(top)) + L" (" + std::to_wstring(m_nodes) + L" nodes), no taskbar");
				}
			}
			catch (...) { Log(L"find threw"); }
		}

		void Collect(const wux::DependencyObject& node, int depth)
		{
			if (depth > 30 || ++m_nodes > 4000) return;
			if (const auto element = node.try_as<wux::FrameworkElement>())
			{
				const std::wstring name(element.Name());
				if (!m_frame && winrt::get_class_name(node) == L"Taskbar.TaskbarFrame") m_frame = element;
				else if (!m_fill && name == L"BackgroundFill") m_fill = element;
				else if (!m_stroke && name == L"BackgroundStroke") m_stroke = element;
				else if (!m_repeater && name == L"TaskbarFrameRepeater") { m_repeater = element; return; }
				else if (!m_trayGrid && name == L"SystemTrayFrameGrid") { m_trayGrid = element; return; }
			}
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int index = 0; index < count; ++index)
				Collect(wux::Media::VisualTreeHelper::GetChild(node, index), depth + 1);
		}

		void Start()
		{
			m_started = true;
			// A TAP copy loaded earlier into this explorer (the host restarted) may publish already. The first copy to
			// publish takes this explorer's single token and keeps it, so a later copy stays idle instead of writing the
			// same memory and styling the same taskbar twice. A semaphore, not a mutex: a mutex lets the thread that owns
			// it take it again, and every copy finds the taskbar on the taskbar's own thread.
			wchar_t publisher[96];
			PillEventName(publisher, GetCurrentProcessId(), L"Publisher");
			m_publisher = CreateSemaphoreW(nullptr, 1, 1, publisher);
			if (!m_publisher || WaitForSingleObject(m_publisher, 0) != WAIT_OBJECT_0)
			{
				Log(L"taskbar found, but another TAP copy publishes it, this one stays idle (" + Who().substr(0, Who().size() - 2) + L")");
				return;
			}
			m_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(PillShare), PillShareName);
			m_share = m_mapping ? static_cast<PillShare*>(MapViewOfFile(m_mapping, FILE_MAP_WRITE, 0, 0, sizeof(PillShare))) : nullptr;
			Log(std::wstring(m_share ? L"taskbar found, publishing" : L"taskbar found, shared memory failed") + L" (connection " + std::to_wstring(m_connection) + L", thread " + std::to_wstring(GetCurrentThreadId()) + L")");
			// After every layout pass (an app opens, an icon appears) and twice a second to notice the host.
			m_frame.LayoutUpdated([this](auto&&, auto&&) { Update(); });
			m_timer = wux::DispatcherTimer();
			m_timer.Interval(std::chrono::milliseconds(500));
			m_iconSize = static_cast<int>(ReadPillSetting(PillIconSize));
			m_style = ReadStyle();
			m_haloSettings = ReadHaloSettings();
			m_timer.Tick([this](auto&&, auto&&)
			{
				if (SettingsChanged())
				{
					m_iconSize = static_cast<int>(ReadPillSetting(PillIconSize));
					m_haloSettings = ReadHaloSettings();
					// A new pill size or radius changes no button, so it would not republish on its own: force it.
					if (const auto style = ReadStyle(); style != m_style)
					{
						m_style = style;
						m_published = false;
					}
				}
				Update();
				ScanHalos(m_published);
			});
			m_timer.Start();
			Update();
			ScanHalos(m_published);
		}

		static constexpr int DefaultIconSize = 24;

		static wux::FrameworkElement FindNamed(const wux::DependencyObject& node, std::wstring_view name, int depth)
		{
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int index = 0; index < count; ++index)
			{
				const auto child = wux::Media::VisualTreeHelper::GetChild(node, index);
				const auto element = child.try_as<wux::FrameworkElement>();
				if (element && element.Name() == name) return element;
				if (depth > 0)
					if (auto found = FindNamed(child, name, depth - 1)) return found;
			}
			return nullptr;
		}

		// App icons at the size the Taskbar tab asks for; the taskbar's own is 24. Each button is a fixed-width
		// panel (44 for a task, 45 for Start) holding the icon, so the panel grows by as much as the icon does.
		// Recycled buttons keep the size; buttons that appear later get it on the next layout pass.
		void SizeIcons(int size)
		{
			if (size == DefaultIconSize && !m_iconsSized) return;
			m_iconsSized = size != DefaultIconSize;
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(m_repeater);
			for (int index = 0; index < count; ++index)
			{
				const auto button = wux::Media::VisualTreeHelper::GetChild(m_repeater, index);
				if (wux::Media::VisualTreeHelper::GetChildrenCount(button) == 0) continue;
				const auto panel = wux::Media::VisualTreeHelper::GetChild(button, 0).try_as<wux::FrameworkElement>();
				const auto icon = panel ? FindNamed(panel, L"Icon", 2) : nullptr;
				if (!icon) continue;
				// The panel has grown exactly as much as its icon, so its own width follows from the two.
				const double iconWidth = std::isnan(icon.Width()) ? DefaultIconSize : icon.Width();
				const double width = panel.Width() - iconWidth + size;
				if (iconWidth != size) { icon.Width(size); icon.Height(size); }
				if (!std::isnan(width) && panel.Width() != width) panel.Width(width);
			}
		}

		static void Hide(const wux::FrameworkElement& element, bool hide)
		{
			if (!element) return;
			const double opacity = hide ? 0.0 : 1.0;
			if (element.Opacity() != opacity) element.Opacity(opacity);
		}

		// Windows draws a square-cornered hover background behind each tray button. On the light glass it showed as a
		// grey block over the pill. While our pills are up, the tall layers of the tray and app buttons (their
		// backgrounds, never the icons) get the pill's rounding, and the empty ones, which only paint a background,
		// are also fitted inside their pill: the buttons are as tall as the taskbar and reach into the gap
		// between pills. They follow the pill size and radius settings live.
		// Everything gets its own corners and size back when the pills go away.
		struct Rounded
		{
			winrt::weak_ref<wux::DependencyObject> node;
			wux::DependencyProperty property{ nullptr };
			winrt::Windows::Foundation::IInspectable original, originalTransform;
			void* key{};
			int64_t fillToken{ -1 };	// watches the fill of a hover background
		};

		enum class HoverFit { Clip, TrayHorizontal, TrayVertical };
		static constexpr float HoverInset = 2;	// DIPs between a hover background and the edge of its pill

		static wux::DependencyProperty CornerProperty(const wux::DependencyObject& node)
		{
			namespace controls = wux::Controls;
			if (node.try_as<controls::Border>()) return controls::Border::CornerRadiusProperty();
			if (node.try_as<controls::ContentPresenter>()) return controls::ContentPresenter::CornerRadiusProperty();
			if (node.try_as<controls::Control>()) return controls::Control::CornerRadiusProperty();
			return nullptr;
		}

		static void Restore(const wux::DependencyObject& node, const wux::DependencyProperty& property, const winrt::Windows::Foundation::IInspectable& original)
		{
			if (original == wux::DependencyProperty::UnsetValue()) node.ClearValue(property);
			else node.SetValue(property, original);
		}

		// The pill look the hovers follow. The Taskbar tab writes the sizes, the Fluid Glass tab the pill corner radius.
		struct PillStyle
		{
			DWORD height{}, padding{}, gap{}, join{}, radius{};
			bool operator==(const PillStyle&) const = default;
		};

		static PillStyle ReadStyle()
		{
			// Hundredths of a pixel, like every Fluid Glass value; the default is more than any pill holds, so round ends.
			DWORD radius = 100000, size = sizeof(radius);
			// The user's own value first, then the standard one the installer wrote for the machine.
			if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassPillRadius", RRF_RT_REG_DWORD, nullptr, &radius, &size) != ERROR_SUCCESS)
			{
				size = sizeof(radius);
				RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", L"FluidGlassPillRadius", RRF_RT_REG_DWORD, nullptr, &radius, &size);
			}
			return { ReadPillSetting(PillHeight), ReadPillSetting(PillPadding), ReadPillSetting(PillGap), ReadPillSetting(PillJoin), radius };
		}

		// The light mode text halo, the same settings File Explorer's halo uses (itemglass.cpp).
		struct HaloStyle
		{
			DWORD mode{}, strength{}, size{};
			DWORD textStyle{};
			bool lightTheme{};
			float pixel{ 1.f };
			bool operator==(const HaloStyle&) const = default;
		};

		static DWORD ReadDwm(const wchar_t* name, DWORD fallback)
		{
			DWORD value = fallback, size = sizeof(value);
			if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
			{
				value = fallback;
				size = sizeof(value);
				if (RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\DWM", name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) value = fallback;
			}
			return value;
		}

		// The halo's registry values. The tick reads them again only after a change (SettingsChanged).
		struct HaloSettings
		{
			DWORD textStyle{}, mode{}, strength{}, size{};
		};

		static HaloSettings ReadHaloSettings()
		{
			const DWORD size = ReadDwm(L"FluidGlassGrayTextSize", 300);
			return { ReadPillSetting(PillTrayTextStyle), (std::min<DWORD>)(ReadDwm(L"FluidGlassGrayText", 1), 2),
				(std::min<DWORD>)(ReadDwm(L"FluidGlassGrayTextStrength", 60), 100), std::clamp<DWORD>(((std::min<DWORD>)(size, 100000) + 50) / 100, 1, 10) };
		}

		// Windows sets a watch's event when its key changes. A key that cannot be watched counts as changed on every tick,
		// so its settings are read twice a second as before.
		struct KeyWatch
		{
			explicit KeyWatch(const wchar_t* keyPath) : path(keyPath) {}
			KeyWatch(const KeyWatch&) = delete;
			KeyWatch& operator=(const KeyWatch&) = delete;
			~KeyWatch()
			{
				if (key) RegCloseKey(key);
				if (changed) CloseHandle(changed);
			}

			// True when the key changed or is not watched. The next change is asked for before the settings are read, so a
			// change made while they are read still sets the event.
			bool Changed()
			{
				if (watching && WaitForSingleObject(changed, 0) != WAIT_OBJECT_0) return false;
				if (!changed) changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
				if (changed && !key && RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_NOTIFY, &key) != ERROR_SUCCESS) key = nullptr;
				watching = changed && key &&
					RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_THREAD_AGNOSTIC, changed, TRUE) == ERROR_SUCCESS;
				if (!watching && key)
				{
					RegCloseKey(key);
					key = nullptr;
				}
				return true;
			}

			const wchar_t* path{};
			HKEY key{};
			HANDLE changed{};
			bool watching{};
		};

		// The pill settings and the DWM key (pill radius, halo) are read again after a change of either key, and every 5 s
		// anyway, for the machine's values in HKLM, which are not watched.
		bool SettingsChanged()
		{
			const bool pills = m_pillsWatch.Changed();
			const bool dwm = m_dwmWatch.Changed();
			return pills || dwm || ++m_settingsTicks % 10 == 0;
		}

		HaloStyle ReadHalo() const
		{
			const DWORD style = m_haloSettings.textStyle;
			if (style)
			{
				HIGHCONTRASTW contrast{ sizeof(contrast) };
				if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) && (contrast.dwFlags & HCF_HIGHCONTRASTON)) return {};
				const auto root = m_trayGrid.XamlRoot();
				const double scale = root ? root.RasterizationScale() : 1.0;
				return { 0, 0, 0, style, m_trayGrid.ActualTheme() == wux::ElementTheme::Light, static_cast<float>(scale > 0 ? 1.0 / scale : 1.0) };
			}
			return { m_haloSettings.mode, m_haloSettings.strength, m_haloSettings.size };
		}

		// The tray's text and glyph icons (network, volume, battery, language, clock) are XAML TextBlocks, so the GDI halo
		// in itemglass never reaches them. Each dark TextBlock gets a composition child visual: white drop shadows cut from
		// its own alpha mask, with the letters drawn again on top in the text's colour. A child visual paints above the
		// element's content, so the letters have to be part of it, or the glow would cover them. They land exactly on the
		// original letters, which the glow under them hides.
		struct Halo
		{
			// What the last paint saw. A switch between light and dark mode recolours the tray without a Foreground
			// change on the TextBlock, so the scan compares the colour itself.
			winrt::Windows::UI::Color inkSeen{};
			winrt::weak_ref<wux::Controls::TextBlock> text;
			winrt::Windows::UI::Composition::ContainerVisual root{ nullptr };
			std::vector<winrt::Windows::UI::Composition::SpriteVisual> sprites;	// the glows, then the four letter copies
			winrt::Windows::UI::Composition::CompositionColorBrush ink{ nullptr };
			winrt::Windows::UI::Composition::CompositionMaskBrush letters{ nullptr };
			winrt::Windows::UI::Composition::CompositionMaskBrush edges[2]{ nullptr, nullptr }; // black, white
			HaloStyle style{};
			bool masked{};
			bool sizeBound{ false };	// the sprites follow the element visual's size through an expression
			int64_t textToken{ -1 }, foregroundToken{ -1 };
			winrt::event_token sizeToken{};
		};

		static constexpr int HaloCores = 2;	// tight glows stacked for a solid edge, then one wide soft glow
		static constexpr size_t HaloGlows = HaloCores + 1;
		// The tray's text and glyphs are small and thin. The letters are drawn four times, one pixel apart, so every
		// stroke gains a pixel and reads as bold without touching the taskbar's layout.
		static constexpr float LetterShifts[4][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } };

		// XAML's mask brush stretches its surface over the sprite. The clock's surface can be bigger than its TextBlock,
		// with the text at its normal place inside it, so the stretch drew the time at half size in the top left corner.
		// The same surface drawn 1:1 from the top left lines up whatever the surface's size.
		static winrt::Windows::UI::Composition::CompositionBrush PinMask(const winrt::Windows::UI::Composition::CompositionBrush& mask)
		{
			namespace wuc = winrt::Windows::UI::Composition;
			const auto source = mask ? mask.try_as<wuc::CompositionSurfaceBrush>() : nullptr;
			if (!source) return mask;
			const auto pinned = source.Compositor().CreateSurfaceBrush(source.Surface());
			pinned.Stretch(wuc::CompositionStretch::None);
			pinned.HorizontalAlignmentRatio(0);
			pinned.VerticalAlignmentRatio(0);
			pinned.Offset(source.Offset());
			pinned.Scale(source.Scale());
			pinned.CenterPoint(source.CenterPoint());
			pinned.TransformMatrix(source.TransformMatrix());
			return pinned;
		}

		static winrt::Windows::UI::Color TextInk(const wux::Controls::TextBlock& text)
		{
			const auto brush = text.Foreground().try_as<wux::Media::SolidColorBrush>();
			if (!brush) return {};
			auto ink = brush.Color();
			ink.A = static_cast<uint8_t>(ink.A * std::clamp(brush.Opacity(), 0.0, 1.0));
			return ink;
		}

		static bool VisibleInk(winrt::Windows::UI::Color ink, const HaloStyle& style)
		{
			return ink.A && (style.textStyle || Engraving::LightEdge(ink.R, ink.G, ink.B));
		}

		// The alpha mask covers the element's layout slot, not its ActualWidth. The clock's time is a right-aligned
		// TextBlock whose ActualWidth (29) is half of its slot (59), and its letters sit in the right half of the mask.
		// The element visual carries the slot size, so the sprites follow it through an expression.
		void FitHalo(Halo& halo, const wux::Controls::TextBlock& text)
		{
			if (!halo.sizeBound)
			{
				try
				{
					const auto host = wux::Hosting::ElementCompositionPreview::GetElementVisual(text);
					const auto follow = host.Compositor().CreateExpressionAnimation(L"host.Size");
					follow.SetReferenceParameter(L"host", host);
					for (auto& sprite : halo.sprites) sprite.StartAnimation(L"Size", follow);
					halo.sizeBound = true;
				}
				catch (...) {}
			}
			if (halo.sizeBound) return;
			const winrt::Windows::Foundation::Numerics::float2 size{ static_cast<float>(text.ActualWidth()), static_cast<float>(text.ActualHeight()) };
			for (auto& sprite : halo.sprites) sprite.Size(size);
		}

		// A new text or colour, or new settings.
		void PaintHalo(Halo& halo, const wux::Controls::TextBlock& text, bool newMask)
		{
			namespace wuc = winrt::Windows::UI::Composition;
			const auto ink = TextInk(text);
			halo.inkSeen = ink;
			if (newMask || !halo.masked)
			{
				const auto mask = PinMask(text.GetAlphaMask());
				halo.masked = static_cast<bool>(mask);
				if (mask)
				{
					halo.letters.Mask(mask);
					if (halo.style.textStyle)
						for (auto& edge : halo.edges) edge.Mask(mask);
					else
						for (size_t i = 0; i < HaloGlows; ++i) halo.sprites[i].Shadow().as<wuc::DropShadow>().Mask(mask);
				}
			}
			const bool visible = halo.masked && VisibleInk(ink, halo.style);
			halo.root.IsVisible(visible);
			if (!visible) return;
			halo.ink.Color(ink);
			if (halo.style.textStyle)
			{
				const bool darkInk = Engraving::LightEdge(ink.R, ink.G, ink.B);
				const bool etched = halo.style.textStyle == 2;
				for (int i = 0; i < 2; ++i)
				{
					const bool white = i == 1;
					auto& edge = halo.sprites[i];
					edge.IsVisible(etched || white == darkInk);
					const bool below = etched ? white : halo.style.lightTheme;
					edge.Offset({ 0.f, below ? halo.style.pixel : -halo.style.pixel, 0.f });
					const int strength = etched ? (white ? Engraving::LowerStrength(darkInk, halo.style.lightTheme) : Engraving::UpperStrength(darkInk)) : Engraving::Strength;
					edge.Opacity((strength / 100.f) * (ink.A / 255.f));
				}
				return;
			}
			const float strength = halo.style.strength / 100.f, size = static_cast<float>(halo.style.size);
			for (size_t index = 0; index < HaloGlows; ++index)
			{
				const auto shadow = halo.sprites[index].Shadow().as<wuc::DropShadow>();
				const bool core = index < HaloCores;
				shadow.BlurRadius(core ? (std::max)(1.f, size * 0.75f) : size * 2.f + 1.f);
				shadow.Opacity(core ? strength : strength * 0.8f);
			}
		}

		// Logs builds only: what a tray text and its alpha mask look like, to line the halo up with odd texts (the clock).
		static void DescribeText([[maybe_unused]] const wchar_t* why, [[maybe_unused]] const wux::Controls::TextBlock& text)
		{
#ifdef FLUIDGLASS_LOGS
			namespace wuc = winrt::Windows::UI::Composition;
			try
			{
				wchar_t line[1024];
				const auto desired = text.DesiredSize();
				const auto margin = text.Margin(), padding = text.Padding();
				const auto transform = text.RenderTransform();
				swprintf_s(line, L"halo %s '%s' text '%s' actual %.1fx%.1f desired %.1fx%.1f font %.1f align %d halign %d valign %d flow %d margin %.0f,%.0f,%.0f,%.0f padding %.0f,%.0f,%.0f,%.0f opacity %.2f transform %s",
					why, text.Name().c_str(), text.Text().c_str(), text.ActualWidth(), text.ActualHeight(), desired.Width, desired.Height, text.FontSize(),
					static_cast<int>(text.TextAlignment()), static_cast<int>(text.HorizontalAlignment()), static_cast<int>(text.VerticalAlignment()),
					static_cast<int>(text.FlowDirection()), margin.Left, margin.Top, margin.Right, margin.Bottom, padding.Left, padding.Top, padding.Right,
					padding.Bottom, text.Opacity(), transform ? winrt::get_class_name(transform).c_str() : L"none");
				Log(line);
				const auto visual = wux::Hosting::ElementCompositionPreview::GetElementVisual(text);
				const auto offset = visual.Offset();
				const auto visualSize = visual.Size();
				const auto scale = visual.Scale();
				const auto matrix = visual.TransformMatrix();
				swprintf_s(line, L"  visual offset %.1f,%.1f size %.1fx%.1f scale %.2f,%.2f matrix %.2f,%.2f,%.2f,%.2f,%.1f,%.1f anchor %.2f,%.2f",
					offset.x, offset.y, visualSize.x, visualSize.y, scale.x, scale.y, matrix.m11, matrix.m12, matrix.m21, matrix.m22, matrix.m41, matrix.m42,
					visual.AnchorPoint().x, visual.AnchorPoint().y);
				Log(line);
				const auto mask = text.GetAlphaMask();
				if (!mask) { Log(L"  mask none"); return; }
				std::wstring info = L"  mask " + std::wstring(winrt::get_class_name(mask));
				if (const auto surfaceBrush = mask.try_as<wuc::CompositionSurfaceBrush>())
				{
					const auto brushOffset = surfaceBrush.Offset();
					const auto brushScale = surfaceBrush.Scale();
					const auto brushMatrix = surfaceBrush.TransformMatrix();
					swprintf_s(line, L" stretch %d ratio %.2f,%.2f offset %.1f,%.1f scale %.2f,%.2f matrix %.2f,%.2f,%.2f,%.2f,%.1f,%.1f center %.1f,%.1f anchor %.2f,%.2f inset %d",
						static_cast<int>(surfaceBrush.Stretch()), surfaceBrush.HorizontalAlignmentRatio(), surfaceBrush.VerticalAlignmentRatio(), brushOffset.x,
						brushOffset.y, brushScale.x, brushScale.y, brushMatrix.m11, brushMatrix.m12, brushMatrix.m21, brushMatrix.m22, brushMatrix.m31,
						brushMatrix.m32, surfaceBrush.CenterPoint().x, surfaceBrush.CenterPoint().y, surfaceBrush.AnchorPoint().x, surfaceBrush.AnchorPoint().y,
						surfaceBrush.SnapToPixels() ? 1 : 0);
					info += line;
					const auto surface = surfaceBrush.Surface();
					info += L" surface " + std::wstring(surface ? winrt::get_class_name(surface) : winrt::hstring{ L"none" });
					if (const auto drawing = surface ? surface.try_as<wuc::CompositionDrawingSurface>() : nullptr)
					{
						swprintf_s(line, L" drawing %.1fx%.1f pixels %dx%d", drawing.Size().Width, drawing.Size().Height, drawing.SizeInt32().Width, drawing.SizeInt32().Height);
						info += line;
					}
					if (const auto visualSurface = surface ? surface.try_as<wuc::CompositionVisualSurface>() : nullptr)
					{
						swprintf_s(line, L" visual source %.1f,%.1f size %.1fx%.1f", visualSurface.SourceOffset().x, visualSurface.SourceOffset().y,
							visualSurface.SourceSize().x, visualSurface.SourceSize().y);
						info += line;
					}
				}
				Log(info);
				int depth = 0;
				for (auto node = wux::Media::VisualTreeHelper::GetParent(text); node && depth < 4; node = wux::Media::VisualTreeHelper::GetParent(node), ++depth)
				{
					const auto element = node.try_as<wux::FrameworkElement>();
					if (!element) continue;
					const auto parentTransform = element.RenderTransform();
					swprintf_s(line, L"  parent %d %s '%s' actual %.1fx%.1f transform %s", depth, winrt::get_class_name(node).c_str(), element.Name().c_str(),
						element.ActualWidth(), element.ActualHeight(), parentTransform ? winrt::get_class_name(parentTransform).c_str() : L"none");
					Log(line);
				}
			}
			catch (...) { Log(L"  describe threw"); }
#endif
		}

		void AddHalo(void* key, const wux::Controls::TextBlock& text)
		{
			if (wux::Hosting::ElementCompositionPreview::GetElementChildVisual(text)) return;
			if (!m_halo.textStyle) DescribeText(L"add", text);
			namespace wuc = winrt::Windows::UI::Composition;
			const auto compositor = wux::Hosting::ElementCompositionPreview::GetElementVisual(text).Compositor();
			Halo halo;
			halo.text = winrt::make_weak(text);
			halo.style = m_halo;
			halo.root = compositor.CreateContainerVisual();
			if (m_halo.textStyle)
			{
				for (int i = 0; i < 2; ++i)
				{
					const uint8_t channel = i == 0 ? 0 : 255;
					auto& brush = halo.edges[i];
					brush = compositor.CreateMaskBrush();
					brush.Source(compositor.CreateColorBrush({ 255, channel, channel, channel }));
					const auto edge = compositor.CreateSpriteVisual();
					edge.Brush(brush);
					halo.root.Children().InsertAtTop(edge);
					halo.sprites.push_back(edge);
				}
			}
			else
			{
				for (size_t i = 0; i < HaloGlows; ++i)
				{
					const auto glow = compositor.CreateSpriteVisual();
					const auto shadow = compositor.CreateDropShadow();
					shadow.Color(winrt::Windows::UI::Color{ 255, 255, 255, 255 });
					shadow.Offset({ 0, 0, 0 });
					glow.Shadow(shadow);
					halo.root.Children().InsertAtTop(glow);
					halo.sprites.push_back(glow);
				}
			}
			halo.ink = compositor.CreateColorBrush();
			halo.letters = compositor.CreateMaskBrush();
			halo.letters.Source(halo.ink);
			for (const auto& shift : LetterShifts)
			{
				const auto letters = compositor.CreateSpriteVisual();
				letters.Brush(halo.letters);
				letters.Offset({ shift[0], shift[1], 0 });
				halo.root.Children().InsertAtTop(letters);
				halo.sprites.push_back(letters);
				if (m_halo.textStyle) break; // A single, unshifted face keeps the native stroke width.
			}
			PaintHalo(halo, text, true);
			FitHalo(halo, text);
			wux::Hosting::ElementCompositionPreview::SetElementChildVisual(text, halo.root);
			// The clock's text changes every minute and a pressed icon changes colour: the mask and ink follow.
			halo.textToken = text.RegisterPropertyChangedCallback(wux::Controls::TextBlock::TextProperty(), [this, key](const wux::DependencyObject& node, auto&&)
			{
				if (const auto found = m_halos.find(key); found != m_halos.end())
				{
					if (!found->second.style.textStyle) DescribeText(L"text", node.as<wux::Controls::TextBlock>());
					PaintHalo(found->second, node.as<wux::Controls::TextBlock>(), true);
				}
			});
			halo.foregroundToken = text.RegisterPropertyChangedCallback(wux::Controls::TextBlock::ForegroundProperty(), [this, key](const wux::DependencyObject& node, auto&&)
			{
				if (const auto found = m_halos.find(key); found != m_halos.end()) PaintHalo(found->second, node.as<wux::Controls::TextBlock>(), false);
			});
			halo.sizeToken = text.SizeChanged([this, key](const winrt::Windows::Foundation::IInspectable& sender, auto&&)
			{
				if (const auto found = m_halos.find(key); found != m_halos.end())
				{
					const auto node = sender.as<wux::Controls::TextBlock>();
					FitHalo(found->second, node);
					PaintHalo(found->second, node, true);
				}
			});
			m_halos.emplace(key, std::move(halo));
		}

		static void RemoveHalo(Halo& halo)
		{
			const auto text = halo.text.get();
			if (!text) return;
			if (wux::Hosting::ElementCompositionPreview::GetElementChildVisual(text) == halo.root)
				wux::Hosting::ElementCompositionPreview::SetElementChildVisual(text, nullptr);
			if (halo.textToken >= 0) text.UnregisterPropertyChangedCallback(wux::Controls::TextBlock::TextProperty(), halo.textToken);
			if (halo.foregroundToken >= 0) text.UnregisterPropertyChangedCallback(wux::Controls::TextBlock::ForegroundProperty(), halo.foregroundToken);
			text.SizeChanged(halo.sizeToken);
		}

		void ClearHalos()
		{
			for (auto& [key, halo] : m_halos) RemoveHalo(halo);
			m_halos.clear();
		}

		void CollectTexts(const wux::DependencyObject& node, int depth, std::vector<wux::Controls::TextBlock>& out)
		{
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int index = 0; index < count && out.size() < 200; ++index)
			{
				const auto child = wux::Media::VisualTreeHelper::GetChild(node, index);
				if (const auto text = child.try_as<wux::Controls::TextBlock>()) { out.push_back(text); continue; }
				if (depth > 0) CollectTexts(child, depth - 1, out);
			}
		}

		// Twice a second, with the pills up: new icons get a halo, settings changes reach the old ones.
		void ScanHalos(bool enabled)
		{
			try
			{
				if (enabled)
				{
					const auto next = ReadHalo();
					if ((next.textStyle != 0) != (m_halo.textStyle != 0)) ClearHalos();
					m_halo = next;
				}
				if (!enabled || (!m_halo.textStyle && (m_halo.mode == 0 || m_halo.strength == 0)))
				{
					if (!m_halos.empty()) { ClearHalos(); m_haloCount = 0; Log(L"tray halo off"); }
					return;
				}
				std::vector<wux::Controls::TextBlock> texts;
				CollectTexts(m_trayGrid, 16, texts);
				for (const auto& text : texts)
				{
					void* key = winrt::get_abi(text);
					auto found = m_halos.find(key);
					// A freed TextBlock's address can come back as a new one.
					if (found != m_halos.end() && found->second.text.get() != text) { m_halos.erase(found); found = m_halos.end(); }
					if (found == m_halos.end())
					{
						if (VisibleInk(TextInk(text), m_halo) && !text.Text().empty()) AddHalo(key, text);
					}
					else
					{
						// Without the colour check the halo kept drawing black letters over text that had turned white.
						const auto ink = TextInk(text);
						const bool retryMask = !found->second.masked && VisibleInk(ink, m_halo) && !text.Text().empty();
						if (found->second.style != m_halo || ink != found->second.inkSeen || retryMask)
						{
							found->second.style = m_halo;
							PaintHalo(found->second, text, false);
						}
					}
				}
				std::erase_if(m_halos, [](const auto& entry) { return !entry.second.text.get(); });
				if (m_halos.size() != m_haloCount)
				{
					m_haloCount = m_halos.size();
					Log(L"tray halo on " + std::to_wstring(m_haloCount) + L" of " + std::to_wstring(texts.size()) + L" texts");
				}
			}
			catch (...)
			{
				if (!m_haloFailed) Log(L"tray halo threw");
				m_haloFailed = true;
			}
		}

		void RoundTray(const wux::DependencyObject& node, int depth, const std::vector<winrt::Windows::Foundation::Rect>& pills, double pillRadius, double minHeight, HoverFit fit)
		{
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int index = 0; index < count; ++index)
			{
				const auto child = wux::Media::VisualTreeHelper::GetChild(node, index);
				const auto element = child.try_as<wux::FrameworkElement>();
				const auto property = element && element.ActualHeight() >= minHeight ? CornerProperty(child) : nullptr;
				if (property)
				{
					void* const key = winrt::get_abi(child);
					const bool empty = wux::Media::VisualTreeHelper::GetChildrenCount(child) == 0;
					if (m_roundedNodes.insert(key).second)
						m_rounded.push_back({ winrt::make_weak(child), property, child.ReadLocalValue(property), child.ReadLocalValue(wux::UIElement::RenderTransformProperty()), key, WatchFill(child, empty) });
					const auto& rounded = *std::find_if(m_rounded.begin(), m_rounded.end(), [key](const Rounded& r) { return r.key == key; });
					// Stretch only the tray's decorative border. The control, icon,
					// keyboard focus visual and hit area retain their native layout.
					const bool background = fit != HoverFit::Clip && empty && element.Name() == L"BackgroundBorder"
						&& child.try_as<wux::Controls::Border>();
					FitHover(element, property, rounded, empty, pills, pillRadius, background ? fit : HoverFit::Clip);
				}
				if (depth > 0) RoundTray(child, depth - 1, pills, pillRadius, minHeight, fit);
			}
		}

		// A hover background takes another theme fill with each state of its button (hover, pressed, the active app),
		// so every fill it takes is made stronger while the pills show.
		int64_t WatchFill(const wux::DependencyObject& node, bool empty)
		{
			const auto border = empty ? node.try_as<wux::Controls::Border>() : nullptr;
			if (!border) return -1;
			BoostFill(border);
			return border.RegisterPropertyChangedCallback(wux::Controls::Border::BackgroundProperty(),
				[this](const wux::DependencyObject& sender, const wux::DependencyProperty&) { BoostFill(sender.as<wux::Controls::Border>()); });
		}

		void BoostFill(const wux::Controls::Border& border)
		{
			try
			{
				if (!m_boost.Add(border.Background())) return;
				const auto color = m_boost.Last();
				wchar_t line[160];
				swprintf_s(line, L"fill %02X%02X%02X%02X of '%s' made stronger", color.A, color.R, color.G, color.B, border.Name().c_str());
				Log(line);
			}
			catch (...) {}
		}

		// pillRadius is the corner radius of the pills in DIPs. A hover inside keeps the same distance to the pill edge
		// all around its corners, so it is rounded by that radius less the inset, and never past a capsule.
		static void FitHover(const wux::FrameworkElement& element, const wux::DependencyProperty& property, const Rounded& rounded, bool empty, const std::vector<winrt::Windows::Foundation::Rect>& pills, double pillRadius, HoverFit fit)
		{
			using winrt::Windows::Foundation::Rect;
			// Measured without our own transform, which TransformToVisual would include.
			Restore(element, wux::UIElement::RenderTransformProperty(), rounded.originalTransform);
			Rect own{};
			Rect target{};
			bool fitted = false;
			if (empty && Bounds(element, own))
			{
				const float centerX = own.X + own.Width / 2, centerY = own.Y + own.Height / 2;
				for (const Rect& pill : pills)
				{
					if (centerX < pill.X || centerX > pill.X + pill.Width || centerY < pill.Y || centerY > pill.Y + pill.Height) continue;
					// The native 40 DIP background on a 48 DIP tray must also be able to
					// grow across the bar. Along the bar never cover the next button.
					const float x0 = pill.X + HoverInset, x1 = pill.X + pill.Width - HoverInset;
					const float y0 = pill.Y + HoverInset, y1 = pill.Y + pill.Height - HoverInset;
					const float left = fit == HoverFit::TrayVertical ? x0 : (std::max)(own.X, x0);
					const float right = fit == HoverFit::TrayVertical ? x1 : (std::min)(own.X + own.Width, x1);
					const float top = fit == HoverFit::TrayHorizontal ? y0 : (std::max)(own.Y, y0);
					const float bottom = fit == HoverFit::TrayHorizontal ? y1 : (std::min)(own.Y + own.Height, y1);
					if (right - left < 1 || bottom - top < 1) break;
					target = { left, top, right - left, bottom - top };
					fitted = true;
					break;
				}
			}
			double scaleX = 1, scaleY = 1;
			if (fitted)
			{
				scaleX = target.Width / own.Width;
				scaleY = target.Height / own.Height;
				wux::Media::MatrixTransform transform;
				const auto origin = element.RenderTransformOrigin();
				transform.Matrix({ scaleX, 0, 0, scaleY,
					target.X - own.X + origin.X * element.ActualWidth() * (scaleX - 1.0),
					target.Y - own.Y + origin.Y * element.ActualHeight() * (scaleY - 1.0) });
				element.RenderTransform(transform);
			}
			// The radius applies before scaling, so it is scaled back up along the short side.
			const double width = element.ActualWidth() * scaleX, height = element.ActualHeight() * scaleY;
			const double shown = (std::min)((std::min)(width, height) / 2, (std::max)(0.0, pillRadius - HoverInset));
			const double radius = width < height ? shown / scaleX : shown / scaleY;
			const wux::CornerRadius corners{ radius, radius, radius, radius };
			if (winrt::unbox_value_or<wux::CornerRadius>(element.GetValue(property), {}) != corners)
				element.SetValue(property, winrt::box_value(corners));
		}

		void UnroundTray()
		{
			for (const auto& rounded : m_rounded)
			{
				const auto node = rounded.node.get();
				if (!node) continue;
				Restore(node, rounded.property, rounded.original);
				Restore(node, wux::UIElement::RenderTransformProperty(), rounded.originalTransform);
				if (rounded.fillToken >= 0) node.UnregisterPropertyChangedCallback(wux::Controls::Border::BackgroundProperty(), rounded.fillToken);
			}
			m_rounded.clear();
			m_roundedNodes.clear();
		}

		// Once per TAP: what the tray and the app buttons are made of, to know which layer draws the hover background.
		void DumpTray(const wux::DependencyObject& node, int depth, int indent)
		{
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int index = 0; index < count; ++index)
			{
				const auto child = wux::Media::VisualTreeHelper::GetChild(node, index);
				const auto element = child.try_as<wux::FrameworkElement>();
				wchar_t line[256];
				swprintf_s(line, L"tray %*s%s '%s' %.0fx%.0f children %d", indent * 2, L"", winrt::get_class_name(child).c_str(),
					element ? element.Name().c_str() : L"", element ? element.ActualWidth() : 0.0, element ? element.ActualHeight() : 0.0,
					wux::Media::VisualTreeHelper::GetChildrenCount(child));
				Log(line);
				if (depth > 0) DumpTray(child, depth - 1, indent + 1);
			}
		}

		static constexpr double MinRoundedHeight = 28;	// taller than any tray icon (at most 24), so only backgrounds
		static constexpr int HoverDepth = 10;	// how deep the button templates go below the tray grid and the app list

		// Bounds of an element on the taskbar, in DIPs; empty when it takes no room.
		static bool Bounds(const wux::FrameworkElement& element, winrt::Windows::Foundation::Rect& out)
		{
			if (element.Visibility() != wux::Visibility::Visible || element.ActualWidth() < 1 || element.ActualHeight() < 1) return false;
			out = element.TransformToVisual(nullptr).TransformBounds({ 0, 0, static_cast<float>(element.ActualWidth()), static_cast<float>(element.ActualHeight()) });
			return true;
		}

		// Where a group starts and ends along the taskbar: left to right, or top to bottom when it sits on a side.
		struct Span
		{
			bool vertical = false;
			double start = 1e9, end = -1e9;
			void Add(const winrt::Windows::Foundation::Rect& r)
			{
				start = (std::min)(start, double(vertical ? r.Y : r.X));
				end = (std::max)(end, double(vertical ? r.Y + r.Height : r.X + r.Width));
			}
			bool Empty() const { return end <= start; }
		};

		// XAML uses DIPs. Convert back only after applying the host's pixel rounding.
		static std::vector<winrt::Windows::Foundation::Rect> Pills(const winrt::Windows::Foundation::Rect& frame,
			const RECT (&groups)[PillCount], const PillStyle& style, double scale)
		{
			RECT bounds[PillCount]{};
			TaskbarLayout::Layout(groups, std::lround((frame.X + frame.Width) * scale),
				std::lround((frame.Y + frame.Height) * scale), scale, style, bounds);
			std::vector<winrt::Windows::Foundation::Rect> pills;
			for (const RECT& r : bounds)
			{
				if (IsRectEmpty(&r)) continue;
				pills.push_back({ float(r.left / scale), float(r.top / scale),
					float((r.right - r.left) / scale), float((r.bottom - r.top) / scale) });
			}
			return pills;
		}

		static void CopyLower(const std::wstring& src, wchar_t* dst, size_t cap)
		{
			const size_t n = (std::min)(src.size(), cap - 1);
			for (size_t i = 0; i < n; ++i) dst[i] = static_cast<wchar_t>(towlower(src[i]));
			dst[n] = L'\0';
		}

		// Reads the taskbar button's real AutomationPeer Name & AutomationId directly from the XAML visual tree
		// inside explorer.exe (0 ms, no cross-process UIA RPC).
		static void ReadButtonIdentity(const wux::DependencyObject& node, int depth, std::wstring& outName, std::wstring& outAutoId)
		{
			if (!node) return;
			try
			{
				if (outName.empty())
				{
					const auto n = wux::Automation::AutomationProperties::GetName(node);
					if (!n.empty()) outName = n;
				}
				if (outAutoId.empty())
				{
					const auto a = wux::Automation::AutomationProperties::GetAutomationId(node);
					if (!a.empty()) outAutoId = a;
				}
				if (outName.empty() || outAutoId.empty())
				{
					if (const auto ui = node.try_as<wux::UIElement>())
					{
						auto peer = wux::Automation::Peers::FrameworkElementAutomationPeer::FromElement(ui);
						if (!peer) peer = wux::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(ui);
						if (peer)
						{
							if (outName.empty())
							{
								const auto n = peer.GetName();
								if (!n.empty()) outName = n;
							}
							if (outAutoId.empty())
							{
								const auto a = peer.GetAutomationId();
								if (!a.empty()) outAutoId = a;
							}
						}
					}
				}
			}
			catch (...) {}
			if ((!outName.empty() && !outAutoId.empty()) || depth <= 0) return;
			const int count = wux::Media::VisualTreeHelper::GetChildrenCount(node);
			for (int i = 0; i < count && (outName.empty() || outAutoId.empty()); ++i)
				ReadButtonIdentity(wux::Media::VisualTreeHelper::GetChild(node, i), depth - 1, outName, outAutoId);
		}

		void Update()
		{
			try
			{
				const HWND host = FindWindowW(PillHostClass, nullptr);
				Hide(m_fill, host != nullptr);
				Hide(m_stroke, host != nullptr);
				SizeIcons(host ? m_iconSize : DefaultIconSize);
				m_boost.Show(host && m_share);
				if (!host || !m_share)
				{
					if (!m_rounded.empty()) UnroundTray();
					if (!m_halos.empty()) ScanHalos(false);
					m_published = false;
					return;
				}

				winrt::Windows::Foundation::Rect frame{};
				if (!Bounds(m_frame, frame)) return;
				const double scale = m_frame.XamlRoot() ? m_frame.XamlRoot().RasterizationScale() : 1.0;
				if (!(scale > 0) || !std::isfinite(scale)) return;
				// On the left or right of the screen the taskbar is a tall band and its groups follow each other downwards.
				const bool vertical = frame.Height > frame.Width;

				// Apps: Start and every task button laid out on the taskbar. The repeater keeps
				// recycled buttons around off to the side, so only the ones inside the frame count.
				Span apps{ vertical };
				PillButton nextButtons[PillMaxButtons]{};
				LONG nextButtonCount = 0;
				const int count = wux::Media::VisualTreeHelper::GetChildrenCount(m_repeater);
				for (int index = 0; index < count; ++index)
				{
					const auto child = wux::Media::VisualTreeHelper::GetChild(m_repeater, index).try_as<wux::FrameworkElement>();
					winrt::Windows::Foundation::Rect r{};
					if (child && Bounds(child, r) && r.X >= frame.X - 1 && r.X + r.Width <= frame.X + frame.Width + 1 && r.Y >= frame.Y - 1 && r.Y < frame.Y + frame.Height)
					{
						apps.Add(r);
						if (nextButtonCount < static_cast<LONG>(PillMaxButtons))
						{
							std::wstring bName, bAuto;
							ReadButtonIdentity(child, 3, bName, bAuto);
							if (!bName.empty() || !bAuto.empty())
							{
								PillButton& dst = nextButtons[nextButtonCount++];
								dst.centerX = lround((vertical ? (r.Y + r.Height * 0.5) : (r.X + r.Width * 0.5)) * scale);
								CopyLower(bName, dst.name, ARRAYSIZE(dst.name));
								CopyLower(bAuto, dst.autoId, ARRAYSIZE(dst.autoId));
							}
						}
					}
				}

				// Tray: icons, language, wifi and volume. Clock: the date, time and bell button.
				Span tray{ vertical }, clock{ vertical };
				const int trayCount = wux::Media::VisualTreeHelper::GetChildrenCount(m_trayGrid);
				for (int index = 0; index < trayCount; ++index)
				{
					const auto child = wux::Media::VisualTreeHelper::GetChild(m_trayGrid, index).try_as<wux::FrameworkElement>();
					winrt::Windows::Foundation::Rect r{};
					if (!child || !Bounds(child, r)) continue;
					const std::wstring name(child.Name());
					if (name == L"ShowDesktopStack") continue;
					if (name == L"NotificationCenterButton" || name == L"SecondaryClockStack") clock.Add(r);
					else tray.Add(r);
				}

				auto toPixels = [&](const Span& span) -> RECT
				{
					if (span.Empty()) return {};
					if (vertical) return { lround(frame.X * scale), lround(span.start * scale), lround((frame.X + frame.Width) * scale), lround(span.end * scale) };
					return { lround(span.start * scale), lround(frame.Y * scale), lround(span.end * scale), lround((frame.Y + frame.Height) * scale) };
				};
				const RECT next[PillCount]{ toPixels(apps), toPixels(tray), toPixels(clock) };

				const bool groupsSame = m_published && memcmp(next, m_last, sizeof(next)) == 0;
				const bool buttonsSame = m_published && nextButtonCount == m_lastButtonCount
					&& memcmp(nextButtons, m_lastButtons, sizeof(PillButton) * nextButtonCount) == 0;
				// A theme switch can recreate the background without moving any tray buttons.
				const auto theme = m_trayGrid.ActualTheme();
				const bool refit = !groupsSame || theme != m_hoverTheme || scale != m_hoverScale || m_trayDirty;
				if (refit)
				{
					const auto pills = Pills(frame, next, m_style, scale);
					// The stored value is already in hundredths of a logical pixel.
					const double pillRadius = m_style.radius / 100.0;
					// XAML may recycle a released element's address for a new theme template.
					// Drop expired entries before matching by identity and restoring transforms.
					std::erase_if(m_rounded, [this](const Rounded& entry)
					{
						if (entry.node.get()) return false;
						m_roundedNodes.erase(entry.key);
						return true;
					});
					m_trayDirty = false;
					RoundTray(m_trayGrid, HoverDepth, pills, pillRadius, MinRoundedHeight,
						vertical ? HoverFit::TrayVertical : HoverFit::TrayHorizontal);
					// App icons can be set larger than the tray's, so a layer has to be taller than the icon to count.
					if (!groupsSame || theme != m_hoverTheme || scale != m_hoverScale)
					{
						RoundTray(m_repeater, HoverDepth, pills, pillRadius, (std::max)(MinRoundedHeight, m_iconSize + 4.0), HoverFit::Clip);
					}
					m_hoverTheme = theme;
					m_hoverScale = scale;
					if (!m_trayDumped)
					{
						m_trayDumped = true;
						DumpTray(m_trayGrid, HoverDepth, 0);
						DumpTray(m_repeater, HoverDepth, 0);
					}
				}
				if (groupsSame && buttonsSame) return;
				memcpy(m_last, next, sizeof(next));
				m_lastButtonCount = nextButtonCount;
				if (nextButtonCount > 0) memcpy(m_lastButtons, nextButtons, sizeof(PillButton) * nextButtonCount);
				m_published = true;
				InterlockedIncrement(&m_share->sequence);
				memcpy(const_cast<RECT*>(m_share->groups), next, sizeof(next));
				m_share->buttonCount = nextButtonCount;
				if (nextButtonCount > 0) memcpy(const_cast<PillButton*>(m_share->buttons), nextButtons, sizeof(PillButton) * nextButtonCount);
				InterlockedIncrement(&m_share->sequence);
				if (!groupsSame) PostMessageW(host, PillChanged, 0, 0);
			}
			catch (...)
			{
				if (!m_updateFailed) Log(L"update threw");
				m_updateFailed = true;
			}
		}

		std::atomic<ULONG> m_refs{ 1 };
		IUnknown* m_site{};
		std::set<InstanceHandle> m_checked;
		std::set<void*> m_roots;	// roots already searched downwards
		int m_nodes{};
		bool m_started{};
		int m_connection{};	// the XAML endpoint this TAP came through, for the log
		unsigned m_adds{};	// additions seen, for the log
		unsigned m_missed[4]{};	// how often each way out of Find was taken
		int m_rootsLogged{};
		bool m_limitLogged{};
		HANDLE m_publisher{};	// this explorer's publisher token, taken by the TAP that publishes
		bool m_published{};
		bool m_updateFailed{};
		bool m_iconsSized{};
		int m_iconSize{ DefaultIconSize };
		wux::FrameworkElement m_frame{ nullptr }, m_fill{ nullptr }, m_stroke{ nullptr }, m_repeater{ nullptr }, m_trayGrid{ nullptr };
		wux::DispatcherTimer m_timer{ nullptr };
		HANDLE m_mapping{};
		PillShare* m_share{};
		RECT m_last[PillCount]{};
		LONG m_lastButtonCount{};
		PillButton m_lastButtons[PillMaxButtons]{};
		std::vector<Rounded> m_rounded;
		std::set<void*> m_roundedNodes;
		FillBoost m_boost;
		bool m_trayDumped{};
		bool m_trayDirty{};
		double m_hoverScale{};
		wux::ElementTheme m_hoverTheme{ wux::ElementTheme::Default };
		PillStyle m_style{};
		HaloStyle m_halo{};
		HaloSettings m_haloSettings{};
		KeyWatch m_pillsWatch{ PillSettingsKey }, m_dwmWatch{ L"Software\\Microsoft\\Windows\\DWM" };
		unsigned m_settingsTicks{};
		std::map<void*, Halo> m_halos;
		size_t m_haloCount{};
		bool m_haloFailed{};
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

	// Tells the host how the attempt ended. On success Windows has pinned this DLL, so the host can
	// drop its hook. On failure dropping the hook unloads the DLL, and the host tries again later.
	void Report(bool attached)
	{
		wchar_t name[96];
		const auto set = [&name]
		{
			if (const HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, name)) { SetEvent(event); CloseHandle(event); }
		};
		if (attached) { PillEventName(name, GetCurrentProcessId(), L"Attached"); set(); }
		PillEventName(name, GetCurrentProcessId(), L"Done");
		set();
	}

	// The taskbar's endpoint is not always number 1. When another XAML thread of explorer starts first, it takes
	// VisualDiagConnection1: the TAP lands on that idle thread, gets its site within a tenth of a second (the taskbar's
	// thread, busy building the taskbar, takes most of a second) and never sees the taskbar, so the pills stay frozen.
	// Seen twice in six explorer starts. When the host's first nudges go unseen, the TAP also loads through the
	// other endpoints, and whichever copy sees the taskbar serves it. The others stop looking once it does.
	constexpr DWORD TaskbarWait = 4500;	// two of the host's nudges, as the first one at sign-in can come too early
	constexpr int LastConnection = 8;

	void SearchOtherThreads(InitializeXamlDiagnosticsEx_t initialize, const wchar_t* location, HANDLE site)
	{
		for (DWORD waited = 0; waited < TaskbarWait && !g_found; waited += 100) Sleep(100);
		if (g_found) return;
		std::wstring attachedTo, empty;
		for (int number = 2; number <= LastConnection && !g_found; ++number)
		{
			wchar_t endpoint[40];
			swprintf_s(endpoint, L"VisualDiagConnection%d", number);
			if (site) ResetEvent(site);
			g_connection = number;
			HRESULT hr{};
			std::thread([&] { hr = initialize(endpoint, GetCurrentProcessId(), nullptr, location, CLSID_PillTap, nullptr); }).join();
			const bool attached = SUCCEEDED(hr) && site && WaitForSingleObject(site, 1000) == WAIT_OBJECT_0;
			(attached ? attachedTo : empty) += L" " + std::to_wstring(number);
		}
		Log(L"no taskbar through connection 1 after " + std::to_wstring(TaskbarWait) + L" ms, also attached through" +
			(attachedTo.empty() ? L" none" : attachedTo) + L", nothing on" + (empty.empty() ? L" none" : empty));
	}

	DWORD Attach()
	{
		wchar_t location[MAX_PATH];
		GetModuleFileNameW(g_module, location, MAX_PATH);
		Log(L"attaching from module 0x" + std::to_wstring(reinterpret_cast<ULONG_PTR>(g_module)) + L" " + location);
		const HMODULE xaml = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		const auto initialize = xaml ? reinterpret_cast<InitializeXamlDiagnosticsEx_t>(GetProcAddress(xaml, "InitializeXamlDiagnosticsEx")) : nullptr;
		if (!initialize) { Log(L"no InitializeXamlDiagnosticsEx"); Report(false); return 1; }
		// Diagnostics initialize once per thread, hence a new thread per call.
		// Each XAML thread in explorer listens on VisualDiagConnection<n>, numbered from 1 in the order the threads
		// start, and 0x80070490 means nothing listens yet; the connection fails before XAML ever sees this file.
		// The first endpoint usually opens when the taskbar's XAML thread starts (SearchOtherThreads covers the starts
		// where it does not), so retrying it quickly from here, rather
		// than through the host's hook, catches the taskbar while it is still being built: the hook only loads
		// a copy when the taskbar's thread is free, and that thread is busy for seconds while it builds the taskbar.
		// Right after the endpoint opens, XAML can accept the connection and still never load the TAP,
		// so success only counts once the TAP has its site; until then, connect again.
		wchar_t name[96];
		PillEventName(name, GetCurrentProcessId(), L"Site");
		const HANDLE site = CreateEventW(nullptr, TRUE, FALSE, name);
		if (site) ResetEvent(site);
		HRESULT hr{};
		bool attached{};
		int waits{};
		const ULONGLONG start = GetTickCount64();
		for (int attempt = 1; attempt <= 4 && !attached;)
		{
			std::thread([&] { hr = initialize(L"VisualDiagConnection1", GetCurrentProcessId(), nullptr, location, CLSID_PillTap, nullptr); }).join();
			if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && GetTickCount64() - start < TapListenLimit)
			{
				++waits;
				Sleep(100);
				continue;
			}
			if (waits) { Log(L"endpoint opened after " + std::to_wstring(waits) + L" tries"); waits = 0; }
			if (FAILED(hr)) break;
			++attempt;
			const ULONGLONG connected = GetTickCount64();
			attached = site && WaitForSingleObject(site, 1000) == WAIT_OBJECT_0;
			Log(attached ? L"attached, site after " + std::to_wstring(GetTickCount64() - connected) + L" ms" : L"connected, but no site after attempt " + std::to_wstring(attempt - 1));
		}
		if (FAILED(hr)) Log(L"could not attach, error 0x" + std::to_wstring(static_cast<unsigned long>(hr)));
		// Reported before the search below: the host only nudges the taskbar once it hears of the attach.
		Report(attached);
		if (attached) SearchOtherThreads(initialize, location, site);
		if (site) CloseHandle(site);
		return attached ? 0 : 1;
	}

	// The host's LoadLibraryW holds the reference this thread runs on; ending the attempt drops it,
	// so a failed copy unloads and a successful one stays pinned by XAML.
	DWORD WINAPI Install(void*)
	{
		FreeLibraryAndExitThread(g_module, Attach());
	}
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID riid, void** out)
{
	if (clsid != CLSID_PillTap) return CLASS_E_CLASSNOTAVAILABLE;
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
		// Only explorer installs. No pinning here: a successful attach pins the DLL, and a failed
		// copy must unload, as explorer would otherwise keep it and never take a new one.
		if (name && _wcsicmp(name + 1, L"explorer.exe") == 0)
		{
			// If the thread cannot start, the host's reference only keeps an idle copy loaded.
			if (const HANDLE thread = CreateThread(nullptr, 0, Install, nullptr, 0, nullptr)) CloseHandle(thread);
		}
	}
	return TRUE;
}
