@echo off
rem  Builds the COBOL compiler (COB64.exe) and the IDE (COBIDE.exe).
rem  Run it from the "x64 Native Tools Command Prompt for VS".
cd /d "%~dp0"
cl /nologo /EHsc /std:c++17 /O2 COB64.cpp
if errorlevel 1 goto failed
cl /nologo /EHsc /std:c++17 /O2 COBIDE.cpp
if errorlevel 1 goto failed
del *.obj
echo.
echo Built COB64.exe and COBIDE.exe. Keep them in the same folder, and start COBIDE.
goto done
:failed
echo.
echo The build stopped. See the message above.
:done
