@ECHO OFF
REM Builds the 32-bit netplay app and packs everything a player needs into
REM Package\Project64-Netplay.zip: Project64.exe, its Config and Lang files,
REM GLideN64, Project64-Audio, Project64-RSP and an input plugin.
REM
REM Needs Visual Studio 2022 (or later) with C++, and Git for the submodules.
REM Usage: package_netplay.cmd [zip name without .zip]
SETLOCAL ENABLEDELAYEDEXPANSION

set ZipName=Project64-Netplay
if not "%~1" == "" set ZipName=%~1

set current_dir=%cd%
cd /d %~dp0..\..\
set base_dir=%cd%
cd /d %current_dir%

set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
if not exist "%VSWHERE%" (
    echo Can not find vswhere.exe, is Visual Studio installed?
    goto :EndErr
)
set MSBUILD=
for /f "usebackq delims=" %%a in (`"%VSWHERE%" -latest -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do set "MSBUILD=%%a"
if "%MSBUILD%" == "" (
    echo Can not find MSBuild.exe
    goto :EndErr
)

REM GLideN64 and SDL (for Project64-Input) come from git submodules
if exist "%base_dir%\.git" (
    git -C "%base_dir%" submodule update --init Source/GLideN64/Source external/sdl
    if !ERRORLEVEL! NEQ 0 echo Warning: could not update the submodules, using what is there
)

echo Building Project64 (Release, Win32)
"%MSBUILD%" "%base_dir%\Project64.sln" /m /nologo /v:minimal /p:Configuration=Release /p:Platform=Win32
if %ERRORLEVEL% NEQ 0 goto :EndErr

echo Building GLideN64 (Release, Win32)
"%MSBUILD%" "%base_dir%\Project64.sln" /m /nologo /v:minimal /t:GlideN64\GLideN64 /p:Configuration=Release /p:Platform=Win32
if %ERRORLEVEL% NEQ 0 goto :EndErr

set plugin_dir=%base_dir%\Plugin\Win32
set pkg=%base_dir%\Bin\NetplayPackage\%ZipName%
rd "%base_dir%\Bin\NetplayPackage" /Q /S > NUL 2>&1
md "%pkg%\Config\Cheats"
md "%pkg%\Config\Enhancements"
md "%pkg%\Lang"
md "%pkg%\Plugin\Audio"
md "%pkg%\Plugin\GFX\GLideN64"
md "%pkg%\Plugin\Input"
md "%pkg%\Plugin\RSP"

call :CopyFile "%base_dir%\Bin\Win32\Release\Project64.exe" "%pkg%" || goto :EndErr
copy /Y "%base_dir%\Docs\netplay-readme.txt" "%pkg%\Read me.txt" > NUL
call :CopyFile "%base_dir%\Config\Project64.rdb" "%pkg%\Config" || goto :EndErr
call :CopyFile "%base_dir%\Config\Project64.rdx" "%pkg%\Config" || goto :EndErr
call :CopyFile "%base_dir%\Config\Audio.rdb" "%pkg%\Config" || goto :EndErr
call :CopyFile "%base_dir%\Config\Video.rdb" "%pkg%\Config" || goto :EndErr
copy /Y "%base_dir%\Config\Cheats\*.cht" "%pkg%\Config\Cheats" > NUL
copy /Y "%base_dir%\Config\Enhancements\*.enh" "%pkg%\Config\Enhancements" > NUL
copy /Y "%base_dir%\Lang\*.pj.Lang" "%pkg%\Lang" > NUL
call :CopyFile "%plugin_dir%\Audio\Project64-Audio.dll" "%pkg%\Plugin\Audio" || goto :EndErr
call :CopyFile "%plugin_dir%\RSP\Project64-RSP.dll" "%pkg%\Plugin\RSP" || goto :EndErr
call :CopyFile "%plugin_dir%\GFX\GLideN64\GLideN64.dll" "%pkg%\Plugin\GFX\GLideN64" || goto :EndErr
REM Per-game GLideN64 settings: Stadium 2 turns frame buffer copies off (the app does it for Stadium 1),
REM which netplay needs (lobby check GfxSync)
call :CopyFile "%base_dir%\Source\GLideN64\Source\ini\GLideN64.custom.ini" "%pkg%\Plugin\GFX\GLideN64" || goto :EndErr
if exist "%plugin_dir%\GFX\GLideN64\translations" (
    md "%pkg%\Plugin\GFX\GLideN64\translations"
    copy /Y "%plugin_dir%\GFX\GLideN64\translations\*.Lang" "%pkg%\Plugin\GFX\GLideN64\translations" > NUL
)

REM Input: Project64-Input (the default) when it built, else N-Rage
set InputDll=
if exist "%plugin_dir%\Input\Project64-Input.dll" (
    copy /Y "%plugin_dir%\Input\Project64-Input.dll" "%pkg%\Plugin\Input" > NUL
    set InputDll=Input\Project64-Input.dll
)
if exist "%plugin_dir%\Input\PJ64_NRage.dll" (
    copy /Y "%plugin_dir%\Input\PJ64_NRage.dll" "%pkg%\Plugin\Input" > NUL
    if "!InputDll!" == "" set InputDll=Input\PJ64_NRage.dll
)
if "%InputDll%" == "" (
    echo No input plugin was built
    goto :EndErr
)

REM First-run choices: English (skips Project64's welcome screen, so the
REM app opens straight to the netplay start screen), GLideN64 (netplay locks
REM it) and the input above
(
    echo [Settings]
    echo Current Language=English
    echo [Plugin]
    echo Graphics Dll=GFX\GLideN64\GLideN64.dll
    echo Controller Dll=%InputDll%
) > "%pkg%\Config\Project64.cfg"

if not exist "%base_dir%\Package" md "%base_dir%\Package"
if exist "%base_dir%\Package\%ZipName%.zip" del /Q "%base_dir%\Package\%ZipName%.zip"
powershell -NoProfile -Command "Compress-Archive -Path '%pkg%' -DestinationPath '%base_dir%\Package\%ZipName%.zip'"
if %ERRORLEVEL% NEQ 0 goto :EndErr

echo Package created: %base_dir%\Package\%ZipName%.zip
goto :End

:CopyFile
if not exist "%~1" (
    echo Missing %~1
    exit /B 1
)
copy /Y "%~1" "%~2" > NUL
exit /B %ERRORLEVEL%

:EndErr
ENDLOCAL
echo Package failed
exit /B 1

:End
ENDLOCAL
exit /B 0
