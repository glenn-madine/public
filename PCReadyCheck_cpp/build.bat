@echo off
rem Run from an "x64 Native Tools Command Prompt for VS".
setlocal
cd /d "%~dp0"
where cl >nul 2>nul || (echo cl.exe not found. Open an x64 Native Tools Command Prompt first. & exit /b 1)
rc /nologo PCReadyCheck.rc || exit /b 1
cl /nologo /std:c++17 /permissive- /utf-8 /EHsc /W4 /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE PCReadyCheck.cpp PCReadyCheck.res ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:NO /OUT:PCReadyCheck.exe || exit /b 1
del PCReadyCheck.obj PCReadyCheck.res 2>nul
echo Built PCReadyCheck.exe
