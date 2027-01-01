/********************************************************************************
 * File: plugin_cores.h
 * Description:
 *   Which cores and thread priorities this process may use, and where its threads go.
 *   Everything the projects assume about the signed policy kaiHEN starts its plugins
 *   under (the donor) is in this one file: the same file in every project
 *   (build-aio.sh checks that the copies match the plugin_cores.h beside it).
 *
 *   What is asked from the kernel, not assumed: the cores (InfoType_CoreMask) and the
 *   priorities (InfoType_PriorityMask). So it follows the donor by itself:
 *     - bsdsocket's policy (cores 0-7: every plugin, with kaihen-pr84-multicore and its
 *       LayeredFS on): threads on the system's cores, helpers on any.
 *     - migration's (core 63 only: any other kaiHEN, or LayeredFS off): no real core is allowed, every
 *       thread is made as before (-2) and nothing is split.
 *
 *   Assumed:
 *     - games run on cores 0-5 and the system on 6 and 7 (PLUGIN_GAME_CORES below);
 *     - svcSetThreadCoreMask (0x0F) is allowed, as under migration's. nx-ovlloader reads the
 *       system calls from the policy itself and tells overlays (g_syscallHints in its main.c);
 *       one the policy forbids ends the process.
 *
 *  Licensed under GPLv2
 *  Copyright (c) 2026-2027 ppkantorski
 ********************************************************************************/
#ifndef PLUGIN_CORES_H
#define PLUGIN_CORES_H

#include <switch.h>

#if defined(__SWITCH2__)
#define PLUGIN_CORE_COUNT   8
#define PLUGIN_GAME_CORES   0x3Fu   // 0-5
#define PLUGIN_SYSTEM_CORES 0xC0u   // 6 and 7
#else
#define PLUGIN_CORE_COUNT   4
#define PLUGIN_GAME_CORES   0x07u   // 0-2
#define PLUGIN_SYSTEM_CORES 0x08u   // 3
#endif
#define PLUGIN_ALL_CORES    (PLUGIN_GAME_CORES | PLUGIN_SYSTEM_CORES)

// The real cores this process may run threads on, one bit each. 0: none (migration's policy).
static inline u32 pluginCores(void) {
    u64 mask = 0;
    if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
    #if defined(__SWITCH2__)
        mask = 0;
    #else
        mask = PLUGIN_ALL_CORES;
    #endif
    return (u32)(mask & PLUGIN_ALL_CORES);
}

// A priority the policy allows: the one asked for, else the next lower one, else the lowest there is.
// (A thread asked for any other is refused.)
static inline int pluginPriority(int wanted) {
#if defined(__SWITCH2__)
    u64 mask = 0;
    if (R_FAILED(svcGetInfo(&mask, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0)) || !mask)
        return wanted;
    for (int p = wanted; p < 64; ++p)
        if ((mask >> p) & 1) return p;
    for (int p = wanted; p >= 0; --p)
        if ((mask >> p) & 1) return p;
#endif
    return wanted;
}

// The core for a thread of our own: one of the system's, never the game's (Switch 2: 7, else 6).
// -2 (the process's default core) where there is no choice, and on Switch 1.
static inline s32 pluginSystemCore(void) {
#if defined(__SWITCH2__)
    const u32 cores = pluginCores() & PLUGIN_SYSTEM_CORES;
    for (s32 c = PLUGIN_CORE_COUNT - 1; c >= 0; --c)
        if ((cores >> c) & 1) return c;
#endif
    return -2;
}

// The n-th core (from 0) for a worker beside a thread on core cur: on Switch 2 the system's other
// core, then the game's from the last down; on Switch 1 the next ones after cur. -2: no more.
static inline s32 pluginOtherCore(s32 cur, int n) {
#if defined(__SWITCH2__)
    const u32 cores = pluginCores();
    for (s32 c = PLUGIN_CORE_COUNT - 1; c >= 0; --c)
        if (c != cur && ((cores >> c) & 1) && n-- == 0) return c;
    return -2;
#else
    return (cur + 1 + n) & 3;
#endif
}

// threadCreate for a thread that must not run on the game's cores
static inline Result pluginThreadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack, size_t stackSize, int prio) {
    return threadCreate(t, entry, arg, stack, stackSize, pluginPriority(prio), pluginSystemCore());
}

// Lets a thread run on any of these cores (those allowed). Nothing to do with fewer than two.
static inline void pluginThreadFloat(Handle thread, u32 cores) {
    const u32 mask = pluginCores() & cores;
    if (!(mask & (mask - 1))) return;
#if defined(__SWITCH2__)
    if (!envIsSyscallHinted(0x0F)) return;
#endif
    svcSetThreadCoreMask(thread, -1, mask);
}

// Moves the calling thread off the game's cores: for a plugin's main thread, which starts on the
// policy's own core. Nothing to do where no real core is allowed, and on Switch 1.
static inline void pluginLeaveGameCores(void) {
#if defined(__SWITCH2__)
    const s32 core = pluginSystemCore();
    if (core >= 0 && envIsSyscallHinted(0x0F))
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, pluginCores() & PLUGIN_SYSTEM_CORES);
#endif
}

// A lowest-priority thread that takes whatever time is left on any core
static inline Result pluginIdleThreadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack, size_t stackSize) {
#if defined(__SWITCH2__)
    const Result rc = pluginThreadCreate(t, entry, arg, stack, stackSize, 0x3F);
    if (R_SUCCEEDED(rc)) pluginThreadFloat(t->handle, PLUGIN_ALL_CORES);
    return rc;
#else
    // (prefers core 2)
    const Result rc = threadCreate(t, entry, arg, stack, stackSize, 0x3F, 2);
    if (R_FAILED(rc)) return threadCreate(t, entry, arg, stack, stackSize, 0x3F, -2);
    svcSetThreadCoreMask(t->handle, 2, 0xF);
    return rc;
#endif
}

#endif // PLUGIN_CORES_H
