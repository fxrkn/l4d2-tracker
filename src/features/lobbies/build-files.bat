@echo off
rem Called by build.bat: build-files.bat <VS folder> <output folder> <obj folder>
rem l4d2-lobbies.exe is 32-bit, because it loads the game's own 32-bit steam_api.dll.
setlocal
set "VS=%~1"
set "OUT=%~2"
set "OBJ=%~3\x86"
if not exist "%OBJ%" mkdir "%OBJ%"
cmd /c ""%VS%\VC\Auxiliary\Build\vcvars32.bat" >nul 2>&1 && cl /nologo /O1 /EHsc /std:c++17 /utf-8 /MT /W3 /Fo"%OBJ%\\" /Fe"%OUT%\l4d2-lobbies.exe" "%~dp0helper\l4d2-lobbies.cpp"" || exit /b 1
