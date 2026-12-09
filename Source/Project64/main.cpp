#include "stdafx.h"

#include "Settings/UISettings.h"
#include "UserInterface/Netplay/NetplayUI.h"
#include "UserInterface/WelcomeScreen.h"
#include <Project64-core/AppInit.h>

// Starts this program again with no game, so it opens the netplay start
// screen. The new copy waits for this one to exit first (AppInit), so it
// doesn't ask to close it.
static void RelaunchToStartScreen()
{
    wchar_t Path[MAX_PATH];
    if (GetModuleFileNameW(nullptr, Path, MAX_PATH) == 0)
    {
        return;
    }
    SetEnvironmentVariableW(L"PJ64_NETPLAY_WAIT_PID", stdstr_f("%u", GetCurrentProcessId()).ToUTF16().c_str());
    std::wstring CommandLine = std::wstring(L"\"") + Path + L"\"";
    STARTUPINFOW Startup = {sizeof(Startup)};
    PROCESS_INFORMATION Process = {};
    if (CreateProcessW(Path, &CommandLine[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &Startup, &Process))
    {
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);
    }
}

int WINAPI WinMain(HINSTANCE /*hInstance*/, HINSTANCE /*hPrevInstance*/, LPSTR /*lpszArgs*/, int /*nWinMode*/)
{
    // An online match ended (its window closed): back to the start screen
    bool BackToStartScreen = false;
    try
    {
        CoInitialize(nullptr);
        AppInit(&Notify(), CPath(CPath::MODULE_DIRECTORY), __argc, __argv);
        // Rollback N64: a folder it can't write to (often: started from
        // inside the zip) loses settings, nickname and logs. Say so before
        // anything else, then stop.
        std::string FolderProblem = NetplayFolderProblem();
        if (!FolderProblem.empty() && NetplayAutoMode().empty())
        {
            MessageBoxW(nullptr, stdstr(FolderProblem).ToUTF16().c_str(), L"Rollback N64", MB_OK | MB_ICONWARNING);
            AppCleanup();
            CoUninitialize();
            return 0;
        }
        if (!g_Lang->IsLanguageLoaded())
        {
            WelcomeScreen().DoModal();
        }

        // Create the main window with menu

        WriteTrace(TraceUserInterface, TraceDebug, "Create main window");
        CMainGui MainWindow(true, stdstr_f("Project64 %s", VER_FILE_VERSION_STR).c_str()), HiddenWindow(false);
        CMainMenu MainMenu(&MainWindow);
        CDebuggerUI Debugger;
        g_Debugger = &Debugger;
        g_Plugins->SetRenderWindows(&MainWindow, &HiddenWindow);
        Notify().SetMainWindow(&MainWindow);
        bool isROMLoaded = false;

        if (g_DebugSettings.haveDebugger)
        {
            Debugger.StartAutorunScripts();
        }

        if (g_Settings->LoadStringVal(Cmd_RomFile).length() > 0 && g_Settings->LoadStringVal(Cmd_ComboDiskFile).length() > 0)
        {
            // Handle combo loading (N64 ROM and 64DD Disk)

            MainWindow.Show(true);

            stdstr extcombo = CPath(g_Settings->LoadStringVal(Cmd_ComboDiskFile)).GetExtension();
            stdstr ext = CPath(g_Settings->LoadStringVal(Cmd_RomFile)).GetExtension();

            if (g_Settings->LoadStringVal(Cmd_ComboDiskFile).length() > 0 && ((_stricmp(extcombo.c_str(), "ndd") == 0) || (_stricmp(extcombo.c_str(), "d64") == 0)))
            {
                if ((!(_stricmp(ext.c_str(), "ndd") == 0)) && (!(_stricmp(ext.c_str(), "d64") == 0)))
                {
                    // Cmd_ComboDiskFile must be a 64DD disk image
                    // Cmd_RomFile must be an N64 ROM image
                    isROMLoaded = CN64System::RunDiskComboImage(g_Settings->LoadStringVal(Cmd_RomFile).c_str(), g_Settings->LoadStringVal(Cmd_ComboDiskFile).c_str());
                }
            }
        }
        else if (g_Settings->LoadStringVal(Cmd_RomFile).length() > 0)
        {
            // Handle single game (N64 ROM or 64DD Disk)

            MainWindow.Show(true);

            stdstr ext = CPath(g_Settings->LoadStringVal(Cmd_RomFile)).GetExtension();
            if ((!(_stricmp(ext.c_str(), "ndd") == 0)) && (!(_stricmp(ext.c_str(), "d64") == 0)))
            {
                // File extension is not *.ndd/*.d64 so it should be an N64 ROM
                isROMLoaded = CN64System::RunFileImage(g_Settings->LoadStringVal(Cmd_RomFile).c_str());
            }
            else
            {
                // File extension is *.ndd/*.d64, so it should be an N64 disk image
                isROMLoaded = CN64System::RunDiskImage(g_Settings->LoadStringVal(Cmd_RomFile).c_str());
            }
        }

        bool RunMainWindow = true;
        if (!isROMLoaded)
        {
            // Rollback N64: with no game on the command line, open straight into
            // the netplay start screen (Host / Join / Settings) instead of the
            // ROM browser. Passing a game on the command line still starts it
            // directly, which the rollback test launchers rely on.
            WriteTrace(TraceUserInterface, TraceDebug, "Show netplay start screen");
            // Put back a joiner's own game settings if Project64 closed mid-session
            NetplayRestoreSessionSettings();
            CNetplayStartScreen StartScreen;
            NetplayLaunch Launch = StartScreen.Run();
            if (Launch.Play)
            {
                // Unattended test runs (PJ64_NETPLAY_AUTO) just exit
                BackToStartScreen = getenv("PJ64_NETPLAY_AUTO") == nullptr;
                // Netplay plays without Project64's menu bar; its keyboard
                // shortcuts still work.
                MainWindow.HideMenuBar();
                MainWindow.Show(true);
                isROMLoaded = CN64System::RunFileImage(Launch.RomPath.c_str());
            }
            else
            {
                RunMainWindow = false;
            }
        }

        if (RunMainWindow)
        {
            WriteTrace(TraceUserInterface, TraceDebug, "Entering message loop");
            MainWindow.ProcessAllMessages();
            WriteTrace(TraceUserInterface, TraceDebug, "Message loop finished");
        }

        if (g_BaseSystem)
        {
            g_BaseSystem->CloseCpu();
            delete g_BaseSystem;
            g_BaseSystem = nullptr;
        }
        WriteTrace(TraceUserInterface, TraceDebug, "System closed");
        // The joiner's own game settings come back once the online session ends
        NetplayRestoreSessionSettings();
    }
    catch (...)
    {
        WriteTrace(TraceUserInterface, TraceError, "Exception caught (File: \"%s\" Line: %d)", __FILE__, __LINE__);
        MessageBox(nullptr, stdstr_f("Exception caught\nFile: %s\nLine: %d", __FILE__, __LINE__).ToUTF16().c_str(), L"Exception", MB_OK);
    }
    AppCleanup();
    CoUninitialize();
    if (BackToStartScreen)
    {
        RelaunchToStartScreen();
    }
    return true;
}
