/*
 * AUDIONT Control Panel applet (audiont.cpl, in system32): "AUDIONT" opens the driver's
 * settings (audset.c), as audmix.exe's Settings button does.
 */
#include "ucrt.h"
#include <cpl.h>
#include "audset.h"

static HINSTANCE g_Inst;

LONG APIENTRY CPlApplet(HWND h, UINT msg, LPARAM l1, LPARAM l2)
{
    (void)l1;
    switch (msg) {
    case CPL_INIT:
        return 1;
    case CPL_GETCOUNT:
        return 1;
    case CPL_INQUIRE: {
        /* icon and names from the resources (audcpl.rc) */
        LPCPLINFO c = (LPCPLINFO)l2;
        c->idIcon = 1;
        c->idName = 1;
        c->idInfo = 2;
        c->lData = 0;
        return 0;
    }
    case CPL_NEWINQUIRE: {
        /* the ANSI form: NT 3.1's Control Panel passes room for it only (the wide one
           is larger), later ones tell the two apart by dwSize */
        LPNEWCPLINFOA n = (LPNEWCPLINFOA)l2;
        memset(n, 0, sizeof(*n));
        n->dwSize = sizeof(*n);
        n->hIcon = LoadIconW(g_Inst, MAKEINTRESOURCEW(1));
        lstrcpyA(n->szName, "AUDIONT");
        lstrcpyA(n->szInfo, "Settings of the AUDIONT sound driver");
        return 0;
    }
    case CPL_DBLCLK:
        SettingsRun(h, g_Inst, TRUE);
        return 0;
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) g_Inst = h;
    return TRUE;
}
