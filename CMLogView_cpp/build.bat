@echo off
rem Build from a "x64 Native Tools Command Prompt for VS 2022"
rc /nologo CMLogView.rc || exit /b 1
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE CMLogView.cpp CMLogView.res /link /SUBSYSTEM:WINDOWS comctl32.lib comdlg32.lib shell32.lib uxtheme.lib ws2_32.lib user32.lib gdi32.lib
