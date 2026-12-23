#pragma once
// zombies: the client half of an SP save game (memory file 1 of SPSaveGame, game_sp/g_sp_savegame.h).

// Server commands '5' (SP 0x0078E28B) and ':' (SP 0x0078E2A0): asked for here, done by the next drawn frame.
void CG_SP_SaveGameCommand(int localClientNum);
void CG_SP_CommitSaveCommand(int localClientNum);
void CG_SP_ClearSaveCommands(int localClientNum);
// SP 0x005C381F, in CG_DrawActiveFrame after the client scripts ran.
void CG_SP_ProcessSaveCommands(int localClientNum);
// Is there a client half to restore? No when no client was drawing yet at the save, or when it did not fit.
bool CG_SP_HasClientSave(int localClientNum);
// SP 0x0054C430, at the end of CG_MapRestart for a restart that loads the save.
void CG_SP_RestoreClientSave(int localClientNum);
