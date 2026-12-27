@echo off
rem Run from an "x64 Native Tools Command Prompt for VS".
setlocal
cd /d "%~dp0"
where cl >nul 2>nul || (echo cl.exe not found. Open an x64 Native Tools Command Prompt first. & exit /b 1)
rc /nologo MECMClientDoctor.rc || exit /b 1
cl /nologo /std:c++17 /permissive- /utf-8 /EHsc /W4 /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE MECMClientDoctor.cpp MECMClientDoctor.res ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:NO /OUT:MECMClientDoctor.exe || exit /b 1
del MECMClientDoctor.obj MECMClientDoctor.res 2>nul
echo Built MECMClientDoctor.exe
