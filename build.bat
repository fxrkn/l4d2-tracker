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

rem Fresh object files: a moved or deleted source must not be linked from an old build
if exist obj rmdir /s /q obj
mkdir obj
if not exist bin mkdir bin

set IM=third_party\imgui
if not exist %IM%\imgui.cpp (
    echo Dear ImGui is missing: run  git submodule update --init
    exit /b 1
)
set CFLAGS=/nologo /MP /O2 /EHsc /std:c++17 /utf-8 /MT /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
   /I%IM% /I%IM%\backends /Ithird_party\json /Isrc
cl %CFLAGS% /Fo"obj\\" /c ^
   src\*.cpp %IM%\imgui.cpp %IM%\imgui_draw.cpp %IM%\imgui_tables.cpp %IM%\imgui_widgets.cpp ^
   %IM%\backends\imgui_impl_win32.cpp %IM%\backends\imgui_impl_dx11.cpp || exit /b 1

rem Optional features: every folder in src\features is built into the exe (its own obj folder, so
rem file names can repeat between features)
for /d %%F in (src\features\*) do (
    mkdir "obj\features\%%~nxF"
    cl %CFLAGS% /Fo"obj\\features\\%%~nxF\\" /c "%%F\*.cpp" || exit /b 1
)

rem Version info (src\version.h), and the app icon when assets\icon.ico exists
set RCFLAGS=
if exist assets\icon.ico set RCFLAGS=/dHAVE_ICON
rc /nologo %RCFLAGS% /fo obj\app.res src\app.rc || exit /b 1
set RES=obj\app.res

setlocal enabledelayedexpansion
set OBJS=obj\*.obj
for /d %%F in (obj\features\*) do set OBJS=!OBJS! %%F\*.obj
link /nologo /OUT:bin\l4d2-tracker.exe /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup !OBJS! %RES% ^
   d3d11.lib dxgi.lib d3dcompiler.lib ws2_32.lib winhttp.lib winsqlite3.lib windowscodecs.lib ^
   ole32.lib shell32.lib user32.lib gdi32.lib advapi32.lib dwmapi.lib comdlg32.lib || exit /b 1
endlocal

rem Themes, languages and features are read from folders next to the exe
xcopy /y /q /i themes bin\themes >nul || exit /b 1
xcopy /y /q /i locales bin\locales >nul || exit /b 1
if exist bin\features rmdir /s /q bin\features
xcopy /y /q /i /e features bin\features >nul || exit /b 1

rem A feature's extra files (helper programs...): src\features\<id>\build-files.bat <VS folder> <output folder> <obj folder>
for /d %%F in (src\features\*) do (
    if exist "%%F\build-files.bat" (
        call "%%F\build-files.bat" "%VS%" "bin\features\%%~nxF" "obj\features\%%~nxF" || exit /b 1
    )
)

echo.
echo Built: bin\l4d2-tracker.exe with bin\themes, bin\locales and bin\features
