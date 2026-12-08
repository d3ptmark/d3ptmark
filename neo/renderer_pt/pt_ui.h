#ifndef __PT_UI_H__
#define __PT_UI_H__

void R_PT_InitUI();
void R_PT_ShutdownUI();

#ifndef IMGUI_DISABLE
class idCVar;
void R_PT_UpdateUI();
void R_PT_DrawUI();
void R_PT_OpenUI( const char *tab );
bool R_PT_DrawCVarReset( idCVar &var );
#endif

#endif
