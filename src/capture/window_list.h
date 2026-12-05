/* Windows the user can pick for window capture, and finding that window again
 * at record time by its program (e.g. BlueStacks' HD-Player.exe). */
#pragma once
#include "../common/common.h"

struct WinInfo {
    HWND hwnd;
    WCHAR title[256];
    WCHAR exe[MAX_PATH];   /* file name only, e.g. HD-Player.exe */
};

int ListWindows(WinInfo *out, int max);
/* largest visible window of that program; title breaks ties. null if none */
HWND FindTargetWindow(const WCHAR *exe, const WCHAR *title);
void ProcessNameOf(HWND h, WCHAR *out, int cch);
