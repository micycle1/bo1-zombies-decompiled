#include "cg_sp_savegame.h"
#include "cg_sp_client_ext.h"
#include "cg_local.h"
#include "cg_camerashake.h"
#include "cg_scr_main.h"
#include "cg_spawn.h"
#include <cgame_mp/cg_local_mp.h>
#include <cgame_mp/cg_main_mp.h>
#include <client/client.h>
#include <clientscript/cscr_save.h>
#include <clientscript/cscr_variable.h>
#include <clientscript/cscr_vm.h>
#include <DynEntity/DynEntity_client.h>
#include <EffectsCore/fx_archive.h>
#include <game_sp/g_sp_savegame.h>
#include <gfx_d3d/r_material.h>
#include <physics/destructible.h>
#include <qcommon/common.h>
#include <universal/dvar.h>
#include <universal/memfile.h>
#include <type_traits>

extern CameraShakeSet s_cameraShakeSet[1]; // cg_camerashake.cpp
extern centity_s *g_BoltEnt[1][10];        // cg_bolt.cpp (SP 0x00BE3B94)

// SP writes one of these ints before every part and skips it when reading. The reader here checks it.
enum SPClientSavePart
{
    SP_CLIENTSAVE_FX = 0,
    SP_CLIENTSAVE_DESTRUCTIBLES = 1,
    SP_CLIENTSAVE_ENTITIES = 2,
    SP_CLIENTSAVE_DYNENTS = 3,
    SP_CLIENTSAVE_FAKE_ENTITIES = 4,
    SP_CLIENTSAVE_SCRIPT = 5,
    SP_CLIENTSAVE_EMPTY_6 = 6,      // its writer and reader are an empty function (SP 0x00651A30)
    SP_CLIENTSAVE_BOLTS = 7,
    SP_CLIENTSAVE_EMPTY_9 = 9,      // the same
    SP_CLIENTSAVE_STANCE = 10,
    SP_CLIENTSAVE_CAMERA = 11,
    SP_CLIENTSAVE_CGAME = 12,
};

static void CG_BeginPart(MemoryFile *memFile, int part)
{
    if (memFile->is_writing)
    {
        MemFile_WriteInt(memFile, part);
        return;
    }
    int saved;
    MemFile_ReadData(memFile, 4, (unsigned __int8 *)&saved);
    if (saved != part)
        Com_Error(ERR_DROP, "\x15The save file has become corrupted.\n");
}

static void CG_ArchiveData(MemoryFile *memFile, void *data, int size)
{
    // zombies: SP 0x0061BAC0.
    if (memFile->is_writing)
        MemFile_WriteData(memFile, size, (unsigned __int8 *)data);
    else
        MemFile_ReadData(memFile, size, (unsigned __int8 *)data);
}

template <typename T> static void CG_Archive(MemoryFile *memFile, T &value)
{
    static_assert(!std::is_pointer<T>::value, "a pointer must not go into a save");
    CG_ArchiveData(memFile, &value, sizeof(value));
}

static void CG_ArchiveMaterial(MemoryFile *memFile, Material *&material)
{
    if (memFile->is_writing)
    {
        MemFile_WriteCString(memFile, material ? (char *)material->info.name : (char *)"");
        return;
    }
    char *name = MemFile_ReadCString(memFile);
    if (name[0]) // as SP: no name leaves the slot alone (CG_MapRestart cleared it)
        material = Material_RegisterHandle(name, 0);
}

static void CG_SaveEntityEvents(int localClientNum, MemoryFile *memFile)
{
    // zombies: SP 0x00543820 / 0x007769F0.
    for (int i = 0; i < (1 << g_entNumBits); i = EntNum_NextNet(i))
    {
        const centity_s *cent = CG_GetEntity(localClientNum, i);
        if (!cent->nextValid)
            continue;
        MemFile_WriteInt(memFile, i);
        MemFile_WriteData(memFile, 2, (unsigned __int8 *)&cent->previousEventSequence);
        MemFile_WriteInt(memFile, cent->currentState.useCount);
    }
    MemFile_WriteInt(memFile, -1);
}

static void CG_RestoreEntityEvents(int localClientNum, MemoryFile *memFile)
{
    // zombies: SP 0x0047F230. The event sequence is read and then set to 0.
    for (;;)
    {
        int entNum;
        MemFile_ReadData(memFile, 4, (unsigned __int8 *)&entNum);
        if (entNum < 0)
            return;
        if (!EntNum_IsNetworked(entNum) || entNum >= (1 << g_entNumBits))
            Com_Error(ERR_DROP, "\x15The save file has become corrupted.\n");
        centity_s *cent = CG_GetEntity(localClientNum, entNum);
        MemFile_ReadData(memFile, 2, (unsigned __int8 *)&cent->previousEventSequence);
        cent->previousEventSequence = 0;
        MemFile_ReadData(memFile, 4, (unsigned __int8 *)&cent->currentState.useCount);
    }
}

static void CG_ArchiveBolts(int localClientNum, MemoryFile *memFile)
{
    // zombies: SP 0x0068F390 / 0x005A0E70.
    for (int i = 0; i < 10; ++i)
    {
        centity_s *&bolt = g_BoltEnt[localClientNum][i];
        int entNum = memFile->is_writing && bolt ? bolt->nextState.number : -1;
        CG_Archive(memFile, entNum);
        // SP keeps the old pointer for -1, but its entity was freed with the other client-side ones.
        if (!memFile->is_writing)
            bolt = entNum == -1 ? nullptr : CG_GetEntity(localClientNum, entNum);
    }
}

static void CG_ArchiveGenericFilters(cg_s *cgameGlob, MemoryFile *memFile)
{
    // zombies: SP 0x0057C820 / 0x0065A8A0. SP has 32 material slots, KB 64.
    for (Material *&material : cgameGlob->genericMaterialMap)
        CG_ArchiveMaterial(memFile, material);
    for (int filter = 0; filter < 3; ++filter)
    {
        for (int pass = 0; pass < 16; ++pass)
            CG_ArchiveMaterial(memFile, cgameGlob->genericFilterPassMaterial[filter][pass]);
    }
    CG_Archive(memFile, cgameGlob->genericFilterPassEnabled);
    CG_Archive(memFile, cgameGlob->genericFilterPassTarget);
    CG_Archive(memFile, cgameGlob->genericFilterPassSampler0);
    CG_Archive(memFile, cgameGlob->genericFilterPassSampler1);
    CG_Archive(memFile, cgameGlob->genericFilterPassQuads);
    CG_Archive(memFile, cgameGlob->genericFilterPassFlareOcclusion);
    CG_Archive(memFile, cgameGlob->genericFilterPassParam);
    for (Material *&material : cgameGlob->genericOverlayMaterial)
        CG_ArchiveMaterial(memFile, material);
    CG_Archive(memFile, cgameGlob->genericOverlayEnabled);
    CG_Archive(memFile, cgameGlob->genericOverlaySortIndex);
    CG_Archive(memFile, cgameGlob->genericOverlayParam);
    CG_Archive(memFile, cgameGlob->genericOverlayParamADS);
    CG_Archive(memFile, cgameGlob->genericOverlayEnableADS);
}

static void CG_ArchiveState(int localClientNum, cg_s *cgameGlob, MemoryFile *memFile)
{
    // zombies: SP 0x005E5BF0, one function for both directions.
    CgSPClientExt *ext = CG_SP_GetClientExt(localClientNum);
    // Weapons (SP 0x00466DD0). SP also writes the weapon count and ignores it when reading.
    ViewModelInfo *viewModel = CG_GetLocalClientViewModelInfo(localClientNum);
    CG_Archive(memFile, viewModel->hasAnimTree);
    CG_Archive(memFile, viewModel->hand);
    CG_Archive(memFile, cgameGlob->prevViewmodelWeapon);
    CG_Archive(memFile, cgameGlob->weaponSelect);
    CG_Archive(memFile, cgameGlob->weaponSelectTime);
    CG_Archive(memFile, cgameGlob->equippedOffHand);
    CG_Archive(memFile, cgameGlob->viewDamage);
    CG_Archive(memFile, cgameGlob->holdBreathTime);
    CG_Archive(memFile, cgameGlob->holdBreathInTime);
    CG_Archive(memFile, cgameGlob->holdBreathDelay);
    CG_Archive(memFile, cgameGlob->holdBreathFrac);
    // Vehicle view (SP 0x0052A0F0) and camera shakes (SP 0x004A2840).
    CG_Archive(memFile, cgameGlob->vehicleInitView);
    CG_Archive(memFile, cgameGlob->prevVehicleInvAxis);
    CG_Archive(memFile, cgameGlob->vehicleViewLocked);
    CG_Archive(memFile, cgameGlob->vehicleViewLockedAngles);
    CG_Archive(memFile, s_cameraShakeSet[localClientNum]);
    CG_Archive(memFile, cgameGlob->healthFadeTime);
    CG_Archive(memFile, cgameGlob->ammoFadeTime);
    CG_Archive(memFile, cgameGlob->stanceFadeTime);
    CG_Archive(memFile, cgameGlob->compassFadeTime);
    CG_Archive(memFile, cgameGlob->offhandFadeTime);
    CG_Archive(memFile, cgameGlob->sprintFadeTime);
    CG_Archive(memFile, ext->hideViewModel);
    // Not ported: SP cg+0xC5DE8..0xC5E00, the locked target of the lock-on reticle (server command at SP 0x0078E12B ->
    // 0x004F38B0). KB has neither that command nor the state.
    // Vision sets: SP keeps ten channels in one array, KB six in cg_s and four in CgSPClientExt.
    CG_Archive(memFile, cgameGlob->visionSetFrom);
    CG_Archive(memFile, ext->visionSetFrom);
    CG_Archive(memFile, cgameGlob->visionSetTo);
    CG_Archive(memFile, ext->visionSetTo);
    CG_Archive(memFile, cgameGlob->visionSetCurrent);
    CG_Archive(memFile, ext->visionSetCurrent);
    CG_Archive(memFile, cgameGlob->visionSetLerpData);
    CG_Archive(memFile, ext->visionSetLerpData);
    CG_Archive(memFile, cgameGlob->visionNameNaked);
    CG_Archive(memFile, cgameGlob->visionNameNight);
    CG_Archive(memFile, ext->visionName);
    CG_Archive(memFile, cgameGlob->hudElemSound);
    CG_Archive(memFile, cgameGlob->lastWeaponForAlt);
    CG_Archive(memFile, cgameGlob->refdef.waterFog); // SP cg+0xA4584
}

static void CG_SP_WriteClientSave(int localClientNum)
{
    // zombies: SP 0x00447730. The server made this save a moment ago in the same process, or is on another machine, and
    // then the client keeps its half in its own write buffer.
    if (localClientNum)
        return;
    SPSaveGame *save = Dvar_GetBool("sv_running") ? SP_GetNewestSave() : SP_GetSaveBuffer(0);
    MemoryFile *memFile = &save->memFile[1];
    cg_s *cgameGlob = CG_GetLocalClientGlobals(localClientNum);
    save->header.pad = 0;
    MemFile_InitForWriting(memFile, 0x140000, memFile->buffer, false, true);

    CG_BeginPart(memFile, SP_CLIENTSAVE_FX);
    FX_Save(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_DESTRUCTIBLES);
    CG_SaveDestructibles(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_ENTITIES);
    CG_SaveEntityEvents(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_DYNENTS);
    DynEntCl_Save(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_FAKE_ENTITIES);
    CG_SaveFakeEntities(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_BOLTS);
    CG_ArchiveBolts(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_EMPTY_6);
    CG_BeginPart(memFile, SP_CLIENTSAVE_STANCE);
    CG_Archive(memFile, CL_GetLocalClientGlobals(localClientNum)->stance);
    CG_BeginPart(memFile, SP_CLIENTSAVE_CAMERA);
    CG_Archive(memFile, cgameGlob->cameraData);
    CG_BeginPart(memFile, SP_CLIENTSAVE_CGAME);
    CG_ArchiveGenericFilters(cgameGlob, memFile);
    CG_ArchiveState(localClientNum, cgameGlob, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_EMPTY_9);
    CG_BeginPart(memFile, SP_CLIENTSAVE_SCRIPT);
    Scr_SavePre(SCRIPTINSTANCE_CLIENT);
    Scr_Save(SCRIPTINSTANCE_CLIENT, memFile);
    if (!memFile->memoryOverflow)
        MemFile_StartSegment(memFile, -1);
    if (memFile->memoryOverflow)
    {
        // SP stores the size anyway. Without one a restart keeps the fresh client (CG_SP_HasClientSave).
        Com_PrintWarning(14, "save game: the client half does not fit in %i bytes, not saved\n", 0x140000);
        return;
    }
    save->header.pad = memFile->bytesUsed;
    save->callbackNow = true;
    // KB diagnostic line (not in SP), like the server's.
    Com_Printf(14, "SaveGame: client half written (%i bytes, %i client script objects)\n", save->header.pad,
        gScrVarPub[SCRIPTINSTANCE_CLIENT].savecount);
}

static void CG_SP_CommitClientSave(int localClientNum)
{
    // zombies: SP 0x00464530. With the server in this process the save is already committed.
    if (!localClientNum && !Dvar_GetBool("sv_running"))
        SP_CommitClientSave();
}

void CG_SP_SaveGameCommand(int localClientNum)
{
    CG_SP_GetClientExt(localClientNum)->saveRequested = true;
}

void CG_SP_CommitSaveCommand(int localClientNum)
{
    CG_SP_GetClientExt(localClientNum)->saveCommitRequested = true;
}

void CG_SP_ClearSaveCommands(int localClientNum)
{
    CG_SP_GetClientExt(localClientNum)->saveRequested = false;
    CG_SP_GetClientExt(localClientNum)->saveCommitRequested = false;
}

void CG_SP_ProcessSaveCommands(int localClientNum)
{
    CgSPClientExt *ext = CG_SP_GetClientExt(localClientNum);
    if (ext->saveRequested)
    {
        ext->saveRequested = false;
        CG_SP_WriteClientSave(localClientNum);
    }
    if (ext->saveCommitRequested)
    {
        ext->saveCommitRequested = false;
        CG_SP_CommitClientSave(localClientNum);
    }
}

bool CG_SP_HasClientSave(int localClientNum)
{
    return !localClientNum && SP_GetSaveBuffer(1)->header.pad > 0;
}

void CG_SP_RestoreClientSave(int localClientNum)
{
    // zombies: SP 0x0054C430. SP takes the save the server is loading; that is the committed one here.
    if (localClientNum)
        return;
    SPSaveGame *save = SP_GetSaveBuffer(1);
    MemoryFile *memFile = &save->memFile[1];
    cg_s *cgameGlob = CG_GetLocalClientGlobals(localClientNum);
    MemFile_InitForReading(memFile, save->header.pad, memFile->buffer, true);
    CG_ShutdownFakeEntities(localClientNum); // SP 0x004948C0; releases their script entities in the old VM

    CG_BeginPart(memFile, SP_CLIENTSAVE_FX);
    FX_Restore(localClientNum, memFile, cgameGlob->time);
    CG_BeginPart(memFile, SP_CLIENTSAVE_DESTRUCTIBLES);
    CG_RestoreDestructibles(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_ENTITIES);
    CG_RestoreEntityEvents(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_DYNENTS);
    DynEntCl_Restore(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_FAKE_ENTITIES);
    CG_RestoreFakeEntities(localClientNum, memFile);
    // Not ported: SP 0x00689150 drops entries of the SP compass ping table (0x00BF3D28) that are newer than the save.
    // KB's compass is the MP one and has no such table.
    CG_BeginPart(memFile, SP_CLIENTSAVE_BOLTS);
    CG_ArchiveBolts(localClientNum, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_EMPTY_6);
    CG_BeginPart(memFile, SP_CLIENTSAVE_STANCE);
    CG_Archive(memFile, CL_GetLocalClientGlobals(localClientNum)->stance);
    cgameGlob->renderScreen = 1;
    CG_BeginPart(memFile, SP_CLIENTSAVE_CAMERA);
    CG_Archive(memFile, cgameGlob->cameraData);
    if (cgameGlob->cameraData.lastCamMode == CAM_VEHICLE || cgameGlob->cameraData.lastCamMode == CAM_VEHICLE_GUNNER)
        cgameGlob->cameraData.lastCamMode = CAM_NORMAL;
    CG_BeginPart(memFile, SP_CLIENTSAVE_CGAME);
    CG_ArchiveGenericFilters(cgameGlob, memFile);
    CG_ArchiveState(localClientNum, cgameGlob, memFile);
    CG_BeginPart(memFile, SP_CLIENTSAVE_EMPTY_9);

    CG_BeginPart(memFile, SP_CLIENTSAVE_SCRIPT);
    Scr_ShutdownSystem(SCRIPTINSTANCE_CLIENT, 1, 1);
    CScr_FreeScripts(); // SP 0x00449150: the class maps, before the saved ones are installed
    Scr_Load(SCRIPTINSTANCE_CLIENT, memFile);
    Scr_LoadPost(SCRIPTINSTANCE_CLIENT);
    Scr_AddString((char *)"save_restore", SCRIPTINSTANCE_CLIENT); // SP 0x004C0D90
    Scr_FreeThread(Scr_ExecThread(SCRIPTINSTANCE_CLIENT, cg_scr_data.levelnotify, 1u), SCRIPTINSTANCE_CLIENT);
    Scr_RunCurrentThreads(SCRIPTINSTANCE_CLIENT);
    Dvar_SetIntByName("cl_paused", 0);
    MemFile_MoveToSegment(memFile, -1);
    // KB diagnostic line (not in SP), like the server's.
    Com_Printf(14, "loadgame: client half restored (%i bytes, %i client script objects)\n", save->header.pad,
        gScrVarPub[SCRIPTINSTANCE_CLIENT].savecount);
}
