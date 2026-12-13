// RoboCopyGUI_version.h - single source of truth for the version and product strings.
// Included by RoboCopyGUI.cpp (About box) and RoboCopyGUI.rc (VERSIONINFO resource),
// so bumping the numbers here updates both the app and the exe's Properties > Details.
// Plain ANSI strings: usable by rc.exe, windres and the C++ compiler alike.
#ifndef ROBOCOPYGUI_VERSION_H
#define ROBOCOPYGUI_VERSION_H

#define APP_VER_MAJOR 1
#define APP_VER_MINOR 6
#define APP_VER_PATCH 3
#define APP_VER_BUILD 0

#define APP_STR2(x) #x
#define APP_STR(x)  APP_STR2(x)
#define APP_VER_STRING      APP_STR(APP_VER_MAJOR.APP_VER_MINOR.APP_VER_PATCH)                // "1.6.0"
#define APP_VER_STRING_FULL APP_STR(APP_VER_MAJOR.APP_VER_MINOR.APP_VER_PATCH.APP_VER_BUILD)  // "1.6.0.0"

#define APP_NAME_A        "RoboCopyGUI"
#define APP_AUTHOR_A      "Glenn Madine"
#define APP_DESCRIPTION_A "RoboCopyGUI - Robocopy front-end"
#define APP_COPYRIGHT_A   "Copyright (C) 2026 Glenn Madine"
#define APP_EXE_A         "RoboCopyGUI.exe"

#endif
