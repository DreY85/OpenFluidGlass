#include "pch.h"
#include "MainFrame.hpp"
#include "ModernTheme.hpp"

namespace OpenGlass
{
	// The update check is per user and saved right away. It is not part of Save and Revert,
	// because it changes nothing in DWM.
	void MainFrame::CreateUpdatesCard(wxWindow* panel, wxSizer* sizer)
	{
		const auto state = UpdateCheck::LoadState(m_targetUserSid.ToStdWstring());
		auto* card = ModernTheme::MakeCard(panel, L"Updates");

		m_chkCheckUpdates = new wxCheckBox(panel, wxID_ANY, L"Check for updates daily");
		m_chkCheckUpdates->SetValue(state.daily);
		m_chkCheckUpdates->SetToolTip(
			L"Once a day and at sign-in, Fluid Glass asks GitHub for the latest release and shows a notice when it is newer.\n"
			L"Nothing is downloaded or installed. GitHub sees your IP address, as with any visit to a website.\n"
			L"This is saved right away, for your account only.");
		m_chkCheckUpdates->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& event)
		{
			UpdateCheck::SaveDaily(m_targetUserSid.ToStdWstring(), event.IsChecked());
			SetStatusText(event.IsChecked() ? L"Daily update check turned on." : L"Daily update check turned off.");
		});
		card->Add(m_chkCheckUpdates, 0, wxALL, 2);

		wxBoxSizer* row = new wxBoxSizer(wxHORIZONTAL);
		m_btnCheckUpdates = new wxButton(panel, wxID_ANY, L"Check now");
		m_btnCheckUpdates->SetToolTip(L"Ask GitHub for the latest release now. Nothing is downloaded.");
		ModernTheme::StyleButton(m_btnCheckUpdates);
		m_btnCheckUpdates->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { CheckForUpdatesNow(); });
		row->Add(m_btnCheckUpdates, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		m_updateStatus = new wxStaticText(panel, wxID_ANY, wxEmptyString);
		row->Add(m_updateStatus, 1, wxALIGN_CENTER_VERTICAL);
		card->Add(row, 0, wxEXPAND | wxALL, 2);

		sizer->Add(card, 0, wxEXPAND | wxALL, 2);
	}

	// Shows what the last stored check found. It reads the registry only and never goes online.
	void MainFrame::RefreshUpdateNotice()
	{
		const auto state = UpdateCheck::LoadState(m_targetUserSid.ToStdWstring());
		m_pendingUpdate = UpdateCheck::PendingUpdate(state);
		if (m_updateStatus)
		{
			const auto installed = UpdateCheck::InstalledVersion();
			std::wstring text = installed.empty() ? std::wstring{} : std::format(L"You have {}.", installed);
			const auto latest = UpdateCheck::ReleaseFromTag(state.latestTag);
			if (m_pendingUpdate) text += std::format(L" Version {} is available.", m_pendingUpdate->version);
			else if (latest && latest->version == state.skipped && UpdateCheck::CompareVersions(latest->version, installed) > 0)
				text += std::format(L" Version {} is out, and you skipped it.", latest->version);
			m_updateStatus->SetLabel(text);
			m_updateStatus->GetParent()->Layout();
		}
		if (m_btnUpdate)
		{
			if (m_pendingUpdate)
			{
				m_btnUpdate->SetLabel(std::format(L"Update to {} ▴", m_pendingUpdate->version));
				m_btnUpdate->SetToolTip(L"A newer Open Fluid Glass release is out. Open its page or skip it.");
			}
			m_btnUpdate->Show(m_pendingUpdate.has_value());
			if (GetSizer()) Layout();
		}
	}

	void MainFrame::CheckForUpdatesNow()
	{
		m_btnCheckUpdates->Enable(false);
		m_updateStatus->SetLabel(L"Asking GitHub...");
		std::thread([]
		{
			auto result = UpdateCheck::FetchLatest();
			if (!wxTheApp) return;
			wxTheApp->CallAfter([result = std::move(result)]
			{
				if (auto* frame = dynamic_cast<MainFrame*>(wxTheApp->GetTopWindow())) frame->ApplyUpdateCheckResult(result);
			});
		}).detach();
	}

	void MainFrame::ApplyUpdateCheckResult(const UpdateCheck::FetchResult& result)
	{
		if (m_btnCheckUpdates) m_btnCheckUpdates->Enable(true);
		if (!result.latest)
		{
			if (m_updateStatus)
			{
				m_updateStatus->SetLabel(std::format(L"The check failed: {}.", result.error));
				m_updateStatus->GetParent()->Layout();
			}
			return;
		}
		UpdateCheck::SaveLatest(m_targetUserSid.ToStdWstring(), *result.latest);
		RefreshUpdateNotice();
		if (m_pendingUpdate) SetStatusText(std::format(L"Version {} is available.", m_pendingUpdate->version));
		else if (UpdateCheck::CompareVersions(result.latest->version, UpdateCheck::InstalledVersion()) > 0)
			SetStatusText(std::format(L"Version {} is out, and you skipped it.", result.latest->version));
		else SetStatusText(L"You have the latest release.");
	}
}

#pragma comment(lib, "Version.lib")

namespace OpenGlass
{
	namespace
	{
		// The service (GlassService.cpp) counts DWM crashes right after the glass loads, per uDWM and dwmcore version.
		// At c_crashGuardLimit in a row it stops loading the glass until that version changes or the key is deleted.
		constexpr PCWSTR c_crashGuardKey{ L"SOFTWARE\\OpenGlass\\CrashGuard" };
		constexpr DWORD c_crashGuardLimit{ 2 };

		// A DWM module's file version, written as the service writes it (GlassService::GetSystemFileVersion).
		std::wstring GetSystemFileVersion(PCWSTR fileName)
		{
			WCHAR systemDirectory[MAX_PATH]{};
			const UINT length = GetSystemDirectoryW(systemDirectory, MAX_PATH);
			if (!length || length >= MAX_PATH)
			{
				return L"unknown";
			}
			const std::wstring path = std::wstring{ systemDirectory } + L"\\" + fileName;
			const DWORD size = GetFileVersionInfoSizeW(path.c_str(), nullptr);
			if (!size)
			{
				return L"unknown";
			}
			std::vector<BYTE> data(size);
			VS_FIXEDFILEINFO* info{ nullptr };
			UINT infoSize{ 0 };
			if (
				!GetFileVersionInfoW(path.c_str(), 0, size, data.data()) ||
				!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &infoSize) ||
				!infoSize ||
				!info ||
				info->dwSignature != VS_FFI_SIGNATURE
			)
			{
				return L"unknown";
			}
			return std::format(L"{}.{}.{}.{}", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
				HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
		}

		struct CrashGuardState
		{
			bool tripped{ false };
			std::wstring udwm;	// the uDWM version the crashes were counted on
		};

		CrashGuardState ReadCrashGuard()
		{
			CrashGuardState state{};
			WCHAR saved[128]{};
			DWORD size{ sizeof(saved) };
			if (RegGetValueW(HKEY_LOCAL_MACHINE, c_crashGuardKey, L"DwmBuild", RRF_RT_REG_SZ, nullptr, saved, &size) != ERROR_SUCCESS)
			{
				return state;
			}
			// Crashes counted on another DWM version no longer count: the service starts clean on a new one.
			const std::wstring udwm = GetSystemFileVersion(L"uDWM.dll");
			if (udwm + L"|" + GetSystemFileVersion(L"dwmcore.dll") != saved)
			{
				return state;
			}
			DWORD strikes{ 0 };
			size = sizeof(strikes);
			if (RegGetValueW(HKEY_LOCAL_MACHINE, c_crashGuardKey, L"Strikes", RRF_RT_REG_DWORD, nullptr, &strikes, &size) == ERROR_SUCCESS)
			{
				state.tripped = strikes >= c_crashGuardLimit;
			}
			state.udwm = udwm;
			return state;
		}

		// Deletes the crash count and restarts the service, which reads the count when it starts. Needs administrator
		// rights. Waits up to 15 s for the service to stop.
		DWORD ResetCrashGuardAndRestartService()
		{
			const LSTATUS deleted = RegDeleteTreeW(HKEY_LOCAL_MACHINE, c_crashGuardKey);
			if (deleted != ERROR_SUCCESS && deleted != ERROR_FILE_NOT_FOUND)
			{
				return static_cast<DWORD>(deleted);
			}
			const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
			if (!manager)
			{
				return GetLastError();
			}
			DWORD result = ERROR_SUCCESS;
			const SC_HANDLE service = OpenServiceW(manager, L"OpenGlassHost", SERVICE_STOP | SERVICE_START | SERVICE_QUERY_STATUS);
			if (!service)
			{
				result = GetLastError();
			}
			else
			{
				SERVICE_STATUS status{};
				if (!ControlService(service, SERVICE_CONTROL_STOP, &status))
				{
					const DWORD error = GetLastError();
					if (error != ERROR_SERVICE_NOT_ACTIVE)
					{
						result = error;
					}
				}
				for (int i = 0; result == ERROR_SUCCESS && i < 150; ++i)
				{
					if (!QueryServiceStatus(service, &status))
					{
						result = GetLastError();
					}
					else if (status.dwCurrentState == SERVICE_STOPPED)
					{
						break;
					}
					else
					{
						Sleep(100);
					}
				}
				if (result == ERROR_SUCCESS && status.dwCurrentState != SERVICE_STOPPED)
				{
					result = ERROR_SERVICE_REQUEST_TIMEOUT;
				}
				if (result == ERROR_SUCCESS && !StartServiceW(service, 0, nullptr))
				{
					result = GetLastError();
				}
				CloseServiceHandle(service);
			}
			CloseServiceHandle(manager);
			return result;
		}
	}

	// The crash guard used to work unseen: the glass simply stayed off. This card says what it did and lets an
	// administrator try the glass again.
	void MainFrame::CreateCrashGuardCard(wxWindow* panel, wxSizer* sizer)
	{
		auto* card = ModernTheme::MakeCard(panel, L"Crash guard");
		m_crashGuardStatus = new wxStaticText(panel, wxID_ANY, wxEmptyString);
		card->Add(m_crashGuardStatus, 0, wxEXPAND | wxALL, 2);
		m_btnResetCrashGuard = new wxButton(panel, wxID_ANY, L"Try the glass again");
		m_btnResetCrashGuard->SetToolTip(
			L"Clears the crash count and restarts the Open Fluid Glass service, which then loads the glass again.\n"
			L"If DWM crashes twice more right after the glass loads, the guard turns it off again.");
		ModernTheme::StyleButton(m_btnResetCrashGuard);
		m_btnResetCrashGuard->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ResetCrashGuard(true); });
		card->Add(m_btnResetCrashGuard, 0, wxALL, 2);
		sizer->Add(card, 0, wxEXPAND | wxALL, 2);
		RefreshCrashGuard();
	}

	void MainFrame::RefreshCrashGuard()
	{
		const auto state = ReadCrashGuard();
		if (m_crashGuardStatus)
		{
			m_crashGuardStatus->SetLabel(state.tripped ?
				std::format(L"The glass is off. DWM crashed twice in a row right after the glass loaded on this version of Windows (uDWM {}), so the service stopped loading it.", state.udwm) :
				std::wstring{ L"The glass is not held back. If DWM crashes twice in a row right after the glass loads, the service stops loading it until Windows updates DWM." });
			m_crashGuardStatus->Wrap(FromDIP(520));
			m_crashGuardStatus->GetParent()->Layout();
		}
		if (m_btnResetCrashGuard)
		{
			m_btnResetCrashGuard->Enable(state.tripped && m_isAdmin);
		}
	}

	// A tripped guard leaves the glass off with no other sign, so the settings say so when they open.
	void MainFrame::PromptCrashGuard()
	{
		if (!ReadCrashGuard().tripped)
		{
			return;
		}
		const wxString text =
			L"Open Fluid Glass turned the glass off. DWM crashed twice in a row right after the glass loaded on this "
			L"version of Windows, so the service stopped loading it. This usually follows a Windows update.";
		if (!m_isAdmin)
		{
			wxMessageBox(text + L"\n\nOpen Fluid Glass as administrator to try the glass again.", L"Crash guard", wxOK | wxICON_WARNING, this);
			return;
		}
		if (wxMessageBox(text + L"\n\nTry the glass again now? If DWM crashes twice more, the guard turns it off again. "
			L"You can also do this later on the System tab.", L"Crash guard", wxYES_NO | wxICON_WARNING, this) == wxYES)
		{
			ResetCrashGuard(false);
		}
	}

	void MainFrame::ResetCrashGuard(bool confirm)
	{
		if (confirm && wxMessageBox(L"The service restarts and loads the glass again. If DWM crashes twice more right after "
			L"the glass loads, the guard turns it off again. Continue?", L"Crash guard", wxYES_NO | wxICON_QUESTION, this) != wxYES)
		{
			return;
		}
		if (m_btnResetCrashGuard)
		{
			m_btnResetCrashGuard->Enable(false);
		}
		SetStatusText(L"Restarting the Open Fluid Glass service...");
		std::thread([]
		{
			const DWORD result = ResetCrashGuardAndRestartService();
			if (!wxTheApp) return;
			wxTheApp->CallAfter([result]
			{
				if (auto* frame = dynamic_cast<MainFrame*>(wxTheApp->GetTopWindow()))
				{
					frame->RefreshCrashGuard();
					frame->SetStatusText(result == ERROR_SUCCESS ?
						std::wstring{ L"The service restarted and loads the glass again." } :
						std::format(L"Could not restart the service (error {}).", result));
				}
			});
		}).detach();
	}
}
