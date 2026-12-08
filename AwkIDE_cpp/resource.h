// resource.h -- resource and command identifiers for AwkIDE.
#pragma once

#define IDI_APP              101
#define IDR_MAINMENU         102
#define IDR_ACCEL            103
#define IDD_RUNOPTS          110
#define IDD_SETTINGS         111
#define IDD_GOTO             112
#define IDD_ABOUT            113

// Child windows of the main window
#define IDC_EDITOR           2001
#define IDC_INPUT            2002
#define IDC_OUTPUT           2003
#define IDC_MESSAGES         2004
#define IDC_TOOLBAR          2005
#define IDC_STATUS           2006
#define IDC_GUTTER           2007

// Run Options dialog
#define IDC_FS               1001
#define IDC_VARS             1002
#define IDC_OPTS             1003
#define IDC_OPERANDS         1004
#define IDC_IN_PANE          1005
#define IDC_IN_FILES         1006
#define IDC_IN_NONE          1007
#define IDC_FILES            1008
#define IDC_ADDFILES         1009
#define IDC_WORKDIR          1010
#define IDC_BROWSEDIR        1011

// Settings dialog
#define IDC_INTERP           1020
#define IDC_BROWSEINTERP     1021
#define IDC_DETECT           1022
#define IDC_INTERPINFO       1023
#define IDC_FONTNAME         1024
#define IDC_CHOOSEFONT       1025
#define IDC_TABWIDTH         1026
#define IDC_USESPACES        1027
#define IDC_CLEAROUT         1028
#define IDC_SAVEBEFORE       1029
#define IDC_AUTOJUMP         1030

// Go To Line and About dialogs
#define IDC_LINE             1040
#define IDC_ABOUTTEXT        1041

// Commands
#define IDM_NEW              40001
#define IDM_OPEN             40002
#define IDM_SAVE             40003
#define IDM_SAVEAS           40004
#define IDM_OPENINPUT        40005
#define IDM_SAVEINPUT        40006
#define IDM_SAVEOUTPUT       40007
#define IDM_EXIT             40008

#define IDM_UNDO             40020
#define IDM_REDO             40021
#define IDM_CUT              40022
#define IDM_COPY             40023
#define IDM_PASTE            40024
#define IDM_SELECTALL        40025
#define IDM_FIND             40026
#define IDM_FINDNEXT         40027
#define IDM_REPLACE          40028
#define IDM_GOTO             40029
#define IDM_COMMENT          40030

#define IDM_RUN              40040
#define IDM_STOP             40041
#define IDM_RUNOPTS          40042
#define IDM_CLEAROUTPUT      40043
#define IDM_CLEARMESSAGES    40044
#define IDM_INTERPVERSION    40045
#define IDM_INTERPHELP       40046

#define IDM_SETTINGS         40060
#define IDM_STORAGE          40061
#define IDM_FOCUSEDITOR      40062
#define IDM_FOCUSINPUT       40063
#define IDM_FOCUSOUTPUT      40064

#define IDM_REFERENCE        40080
#define IDM_ABOUT            40081

#define IDM_MSGCOPY          40090
#define IDM_MSGCOPYALL       40091

// Insert menu snippets: IDM_SNIPPET_FIRST + index into the snippet table
#define IDM_SNIPPET_FIRST    40100
#define IDM_SNIPPET_LAST     40139

// Recent files: IDM_MRU_FIRST + index
#define IDM_MRU_FIRST        40200
#define IDM_MRU_LAST         40209
