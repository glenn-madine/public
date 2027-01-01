@echo off
rem Run from an "x64 Native Tools Command Prompt for VS".
setlocal
cd /d "%~dp0"
where cl >nul 2>nul || (echo cl.exe not found. Open an x64 Native Tools Command Prompt first. & exit /b 1)
rc /nologo PCToolkit.rc || exit /b 1
cl /nologo /MP /std:c++17 /permissive- /utf-8 /EHsc /W4 /O2 /MT /DNDEBUG /DUNICODE /D_UNICODE ^
   main.cpp settings.cpp common.cpp ui.cpp cmlog.cpp ready.cpp stage.cpp doctor.cpp logs.cpp folders.cpp media.cpp package.cpp inspector.cpp PCToolkit.res ^
   /link /SUBSYSTEM:WINDOWS /MANIFEST:NO /OUT:PCToolkit.exe || exit /b 1
del *.obj PCToolkit.res 2>nul
echo Built PCToolkit.exe
