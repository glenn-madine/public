@echo off
rem build.cmd -- release build of AwkIDE.exe (optimised, no debug symbols).
rem Run it from an "x64 Native Tools Command Prompt for VS" in this folder.
rem Put mawk.exe next to the resulting AwkIDE.exe (or on the PATH).

setlocal
if not exist build mkdir build

rc /nologo /fo build\AwkIDE.res AwkIDE.rc
if errorlevel 1 goto fail

cl /nologo /std:c++17 /EHsc /O2 /GL /Gy /DNDEBUG /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /MT /W4 ^
   /Fo:build\ ^
   AwkIDE.cpp Editor.cpp Runner.cpp Settings.cpp Util.cpp Reference.cpp build\AwkIDE.res ^
   /Fe:AwkIDE.exe ^
   /link /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO /SUBSYSTEM:WINDOWS /MANIFEST:NO ^
   user32.lib gdi32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib uuid.lib
if errorlevel 1 goto fail

echo.
echo Built AwkIDE.exe
exit /b 0

:fail
echo.
echo Build failed.
exit /b 1
