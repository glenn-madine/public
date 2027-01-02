@echo off
rem Run this from the "x64 Native Tools Command Prompt for VS"
cd /d "%~dp0"
cl /nologo /EHsc /std:c++17 /O2 /W4 TPC64.cpp || exit /b 1
cl /nologo /EHsc /std:c++17 /O2 /W4 TPIDE.cpp || exit /b 1
del *.obj
echo.
echo Built TPC64.exe and TPIDE.exe. Start TPIDE.exe.
