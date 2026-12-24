@echo off
rem Run from an "x64 Native Tools Command Prompt for VS".
cd /d "%~dp0"
rc /nologo FolderSize.rc || exit /b 1
cl /nologo /std:c++17 /utf-8 /W4 /O2 /MT /EHsc /DUNICODE /D_UNICODE FolderSize.cpp FolderSize.res ^
   /Fe:FolderSize.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO || exit /b 1
del FolderSize.obj FolderSize.res
echo Built FolderSize.exe
