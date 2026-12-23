#include "fx_archive.h"
#include "fx_random.h"
#include "fx_system.h"
#include "fx_load_obj.h"
#include <qcommon/common.h>
#include <qcommon/threads.h>
#include <win32/win_common.h>
#include <universal/memfile.h>
#include <physics/phys_main.h>
#include <physics/phys_colgeom.h>
#include <physics/phys_gjk.h>

FxEffectContainer *__cdecl FX_EffectFromHandle(FxSystem *system, unsigned __int16 handle)
{
    const char *v2; // eax

    if ( !system
        && !Assert_MyHandler("c:\\projects_pc\\cod\\codsrc\\src\\effectscore\\fx_system.h", 399, 0, "%s", "system") )
    {
        __debugbreak();
    }
    if ( handle >= 0xD000u || handle % 0x34u )
    {
        v2 = va("%p %i", system->effects, handle);
        if ( !Assert_MyHandler(
                        "c:\\projects_pc\\cod\\codsrc\\src\\effectscore\\fx_system.h",
                        400,
                        0,
                        "%s\n\t%s",
                        "handle < FX_EFFECT_LIMIT * sizeof( FxEffectContainer ) / FxEffect::HANDLE_SCALE && handle % (sizeof( FxEffec"
                        "tContainer ) / FxEffect::HANDLE_SCALE) == 0",
                        v2) )
            __debugbreak();
    }
    return (FxEffectContainer *)((char *)system->effects + 4 * handle);
}

FxPool<FxElem,FxElemContainer> *__cdecl FX_ElemFromHandle(FxSystem *system, unsigned __int16 handle)
{
    if ( !system
        && !Assert_MyHandler("c:\\projects_pc\\cod\\codsrc\\src\\effectscore\\fx_system.h", 479, 0, "%s", "system") )
    {
        __debugbreak();
    }
    return FX_PoolFromHandle_Generic<FxElem,FxElemContainer,FX_ELEM_POOL_MAX>(system->elems, handle);
}

FxElemVisuals __cdecl FX_GetElemVisuals(const FxElemDef *elemDef, int randomSeed)
{
    if ( !elemDef->visualCount
        && !Assert_MyHandler(
                    "c:\\projects_pc\\cod\\codsrc\\src\\effectscore\\fx_draw.h",
                    92,
                    0,
                    "%s\n\t(elemDef->visualCount) = %i",
                    "(elemDef->visualCount > 0)",
                    elemDef->visualCount) )
    {
        __debugbreak();
    }
    if ( elemDef->visualCount == 1 )
        return elemDef->visuals.instance;
    else
        return (FxElemVisuals)elemDef->visuals.array[(elemDef->visualCount * LOWORD(fx_randomTable[randomSeed + 21])) >> 16];
}

// zombies: the effects part of the client half of an SP save game (SP 0x00507920 / 0x004DEF90). SP dumps FxSystem and
// its buffers raw and keys the effect definitions by address in a name table. Here no pointer is written: the reader
// relinks the system's, and every active effect carries its definition's name. Marks are not saved, as in SP.

static FxEffectContainer *FX_ActiveEffect(FxSystem *system, unsigned int activeIndex)
{
    return FX_EffectFromHandle(system, system->shared->allEffectHandles[activeIndex & 0x3FF]);
}

static bool FX_IsPhysicsModel(const FxElemDef *elemDef)
{
    return elemDef->elemType == 7 && (elemDef->flags & 0x8000000) != 0;
}

void FX_Save(int localClientNum, MemoryFile *memFile)
{
    // The frame's non-dependent update may still be running on a worker; it must not change the pools meanwhile.
    if (sys_smp_allowed->current.enabled)
        Sys_WaitUpdateNonDependentEffectsCompleted();
    FxSystemContainer *container = FX_GetSystem(localClientNum);
    FxSystemBuffers *buffers = FX_GetSystemBuffers(localClientNum);
    FxSystem *system = &container->system;
    iassert(system->shared->iteratorCount == 0);

    static FxSystemContainer saved;
    memcpy(&saved, container, sizeof(saved));
    memset(&saved.system.sprite, 0, sizeof(saved.system.sprite));
    saved.system.effects = nullptr;
    saved.system.elems = nullptr;
    saved.system.trails = nullptr;
    saved.system.trailElems = nullptr;
    saved.system.visState = nullptr;
    saved.system.visStateBufferRead = nullptr;
    saved.system.visStateBufferWrite = nullptr;
    saved.system.uniqueHandleDb = nullptr;
    saved.system.shared = nullptr;
    MemFile_WriteData(memFile, sizeof(saved), (unsigned __int8 *)&saved);
    MemFile_WriteInt(memFile, fx_elemLimit); // mod (L43): the saved free list was built for this many elems
    MemFile_WriteInt(memFile, system->visStateBufferRead - system->visState);

    for (int i = 0; i < 1024; ++i)
    {
        FxEffectContainer effect;
        memcpy(&effect, &buffers->effects[i], sizeof(effect));
        effect.effect.def = nullptr;
        MemFile_WriteData(memFile, sizeof(effect), (unsigned __int8 *)&effect);
    }
    MemFile_WriteData(memFile, sizeof(buffers->elems), (unsigned __int8 *)buffers->elems);
    MemFile_WriteData(memFile, sizeof(buffers->trails), (unsigned __int8 *)buffers->trails);
    MemFile_WriteData(memFile, sizeof(buffers->trailElems), (unsigned __int8 *)buffers->trailElems);
    MemFile_WriteData(memFile, sizeof(buffers->visState), (unsigned __int8 *)buffers->visState);
    MemFile_WriteData(memFile, sizeof(buffers->uniqueHandleDb), (unsigned __int8 *)&buffers->uniqueHandleDb);

    for (unsigned int i = system->shared->firstActiveEffect; i != system->shared->firstNewEffect; ++i)
    {
        const FxEffectDef *def = FX_ActiveEffect(system, i)->effect.def;
        MemFile_WriteCString(memFile, def ? (char *)def->name : (char *)"");
    }

    // SP 0x007A9A30: the bodies of the physics models. SP has no flag for an elem whose body could not be created.
    Sys_EnterCriticalSection(CRITSECT_PHYSICS);
    for (unsigned int i = system->shared->firstActiveEffect; i != system->shared->firstNewEffect; ++i)
    {
        const FxEffect *effect = &FX_ActiveEffect(system, i)->effect;
        if (!effect->def)
            continue;
        for (unsigned __int16 handle = effect->firstElemHandle[1]; handle != 0xFFFF;)
        {
            const FxElemContainer *elem = &FX_ElemFromHandle(system, handle)->item;
            handle = elem->shared.nextElemHandleInEffect;
            if (!FX_IsPhysicsModel(&effect->def->elemDefsEA[elem->elem.defIndex]))
                continue;
            bool hasBody = elem->elem.physObjId != 0;
            MemFile_WriteData(memFile, 1, (unsigned __int8 *)&hasBody);
            if (hasBody)
                Phys_ObjSave(elem->elem.physObjId, memFile);
        }
    }
    Sys_LeaveCriticalSection(CRITSECT_PHYSICS);
}

void FX_Restore(int localClientNum, MemoryFile *memFile, int time)
{
    FxSystemContainer *container = FX_GetSystem(localClientNum);
    FxSystemBuffers *buffers = FX_GetSystemBuffers(localClientNum);
    FxSystem *system = &container->system;
    FX_KillAllEffects(localClientNum); // releases the physics bodies of anything started since the restart

    MemFile_ReadData(memFile, sizeof(*container), (unsigned __int8 *)container);
    system->shared = &container->shared;
    if (time < (int)system->msecDraw)
        system->msecDraw = time;
    if (system->shared->iteratorCount)
        Com_Error(ERR_DROP, "\x15Invalid save file"); // SP 0x00A37B68
    FX_LinkSystemBuffers(system, buffers);
    MemFile_ReadData(memFile, 4, (unsigned __int8 *)&fx_elemLimit);
    int visStateRead;
    MemFile_ReadData(memFile, 4, (unsigned __int8 *)&visStateRead);
    system->visStateBufferRead = &system->visState[visStateRead & 1];   // SP 0x004CF4B0 rebases both pointers
    system->visStateBufferWrite = &system->visState[(visStateRead & 1) ^ 1];

    // A MemoryFile must be read in the pieces it was written in: a write that does not fit starts a new block.
    for (int i = 0; i < 1024; ++i)
        MemFile_ReadData(memFile, sizeof(buffers->effects[i]), (unsigned __int8 *)&buffers->effects[i]);
    MemFile_ReadData(memFile, sizeof(buffers->elems), (unsigned __int8 *)buffers->elems);
    MemFile_ReadData(memFile, sizeof(buffers->trails), (unsigned __int8 *)buffers->trails);
    MemFile_ReadData(memFile, sizeof(buffers->trailElems), (unsigned __int8 *)buffers->trailElems);
    MemFile_ReadData(memFile, sizeof(buffers->visState), (unsigned __int8 *)buffers->visState);
    MemFile_ReadData(memFile, sizeof(buffers->uniqueHandleDb), (unsigned __int8 *)&buffers->uniqueHandleDb);

    for (unsigned int i = system->shared->firstActiveEffect; i != system->shared->firstNewEffect; ++i)
    {
        char *name = MemFile_ReadCString(memFile);
        FX_ActiveEffect(system, i)->effect.def = name[0] ? FX_Register(name) : nullptr;
    }

    // SP 0x007A9AF0.
    Sys_EnterCriticalSection(CRITSECT_PHYSICS);
    for (unsigned int i = system->shared->firstActiveEffect; i != system->shared->firstNewEffect; ++i)
    {
        const FxEffect *effect = &FX_ActiveEffect(system, i)->effect;
        if (!effect->def)
            continue;
        for (unsigned __int16 handle = effect->firstElemHandle[1]; handle != 0xFFFF;)
        {
            FxElemContainer *elem = &FX_ElemFromHandle(system, handle)->item;
            handle = elem->shared.nextElemHandleInEffect;
            const FxElemDef *elemDef = &effect->def->elemDefsEA[elem->elem.defIndex];
            if (elemDef->elemType == 7)
                elem->elem.u.s.lightingHandle = 0; // the model lighting cache was reset; ask for a new entry
            if (!FX_IsPhysicsModel(elemDef))
                continue;
            elem->elem.physObjId = 0;
            bool hasBody;
            MemFile_ReadData(memFile, 1, (unsigned __int8 *)&hasBody);
            if (!hasBody)
                continue;
            const int seed = (296 * elem->elem.sequence + elem->elem.msecBegin + (unsigned int)effect->randomSeed) % 0x1DF;
            gjk_geom_list_t geomList;
            geomList.m_first_geom = nullptr;
            geomList.m_geom_count = 0;
            create_gjk_geom_collision_visitor visitor;
            visitor.gjk_geom_list = &geomList;
            create_xmodel_gjk_geom(FX_GetElemVisuals(elemDef, seed).model, &visitor, -1, 0x280EC93, 1, 0, 0);
            elem->elem.physObjId = (int)Phys_ObjLoad(1, memFile, &geomList);
        }
    }
    Sys_LeaveCriticalSection(CRITSECT_PHYSICS);
}
