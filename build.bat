@echo off
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set VS=
"%VSWHERE%" -latest -property installationPath > "%TEMP%\l4d2tracker_vs.txt"
set /p VS=<"%TEMP%\l4d2tracker_vs.txt"
del "%TEMP%\l4d2tracker_vs.txt" >nul 2>&1
if not defined VS (
    echo Visual Studio 2022 with the C++ desktop workload is needed.
    exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1

if not exist obj mkdir obj
if not exist bin mkdir bin

set IM=third_party\imgui
if not exist %IM%\imgui.cpp (
    echo Dear ImGui is missing: run  git submodule update --init
    exit /b 1
)
cl /nologo /MP /O2 /EHsc /std:c++17 /utf-8 /MT /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
   /I%IM% /I%IM%\backends /Ithird_party\json /Fo"obj\\" /c ^
   src\*.cpp %IM%\imgui.cpp %IM%\imgui_draw.cpp %IM%\imgui_tables.cpp %IM%\imgui_widgets.cpp ^
   %IM%\backends\imgui_impl_win32.cpp %IM%\backends\imgui_impl_dx11.cpp || exit /b 1

rc /nologo /fo obj\app.res src\app.rc || exit /b 1

link /nologo /OUT:bin\l4d2-tracker.exe /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup obj\*.obj obj\app.res ^
   d3d11.lib dxgi.lib d3dcompiler.lib ws2_32.lib winhttp.lib winsqlite3.lib windowscodecs.lib ^
   ole32.lib shell32.lib user32.lib gdi32.lib advapi32.lib dwmapi.lib comdlg32.lib || exit /b 1

rem Themes, languages and features are read from folders next to the exe
xcopy /y /q /i themes bin\themes >nul || exit /b 1
xcopy /y /q /i locales bin\locales >nul || exit /b 1
xcopy /y /q /i /e features bin\features >nul || exit /b 1

rem Server tools' lobby helper: 32-bit, because it loads the game's own 32-bit steam_api.dll
if not exist obj\x86 mkdir obj\x86
cmd /c ""%VS%\VC\Auxiliary\Build\vcvars32.bat" >nul 2>&1 && cl /nologo /O1 /EHsc /std:c++17 /utf-8 /MT /W3 /Fo"obj\\x86\\" /Fe"bin\\features\\server-tools\\l4d2-lobbies.exe" src\helper\lobbies.cpp" || exit /b 1
if exist bin\l4d2-lobbies.exe del bin\l4d2-lobbies.exe

echo.
echo Built: bin\l4d2-tracker.exe with bin\themes, bin\locales and bin\features
