@echo off
rem Build RoboCopyGUI.exe - run from an "x64 Native Tools Command Prompt for VS"
rem Needs in this folder: RoboCopyGUI.cpp, RoboCopyGUI_version.h, RoboCopyGUI.rc,
rem                       RoboCopyGUI.manifest, RoboCopyGUI.ico
setlocal
where cl >nul 2>&1 || (echo cl.exe not found - open an x64 Native Tools Command Prompt for VS first.& exit /b 1)
rc /nologo /fo RoboCopyGUI.res RoboCopyGUI.rc
if errorlevel 1 exit /b 1
rem /MANIFEST:NO - the manifest is embedded from RoboCopyGUI.rc; a linker-generated one would clash.
cl /nologo /std:c++17 /EHsc /O2 /W4 /MT /DUNICODE /D_UNICODE RoboCopyGUI.cpp RoboCopyGUI.res /Fe:RoboCopyGUI.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO
if errorlevel 1 exit /b 1
del /q RoboCopyGUI.obj RoboCopyGUI.res >nul 2>&1
echo.
echo Built RoboCopyGUI.exe
