/* AUDIONT Settings window (audset.c): audmix.exe and the Control Panel applet audiont.cpl */
#ifndef AUDIONT_AUDSET_H
#define AUDIONT_AUDSET_H
/* shows the settings until they are saved or the window is closed; owner (may be 0) is
   disabled meanwhile; mixerButton: a Mixer button (not when the mixer opened it); returns
   TRUE when something was saved */
BOOL SettingsRun(HWND owner, HINSTANCE inst, BOOL mixerButton);
#endif
