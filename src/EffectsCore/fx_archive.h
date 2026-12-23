#pragma once
#include <gfx_d3d/fxprimitives.h>

FxEffectContainer *__cdecl FX_EffectFromHandle(FxSystem *system, unsigned __int16 handle);
FxPool<FxElem,FxElemContainer> *__cdecl FX_ElemFromHandle(FxSystem *system, unsigned __int16 handle);
FxElemVisuals __cdecl FX_GetElemVisuals(const FxElemDef *elemDef, int randomSeed);

// zombies: the effects part of the client half of an SP save game (SP 0x00507920 / 0x004DEF90).
void FX_Save(int localClientNum, struct MemoryFile *memFile);
void FX_Restore(int localClientNum, struct MemoryFile *memFile, int time);
