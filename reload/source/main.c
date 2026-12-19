/********************************************************************************
 * File: main.c (Ultrahand Reload)
 * Author: ppkantorski
 * Description:
 *   Ultrahand Reload for Switch 2: (re)starts nx-ovlloader, the kaiHEN plugin
 *   /kaihen/plugins/nx-ovlloader/nx-ovlloader.nso, from the homebrew menu. On Switch 1 this was
 *   nx-ovlreloader's NRO, which ended the loader through pm and launched it again;
 *   on Switch 2 kaiHEN starts and stops its plugins itself (henRunPluginAction).
 *
 *     loader running  -> ForceRestart: ended at once, as on Switch 1 (an overlay
 *                        runs all the time, hidden, so the loader cannot answer a
 *                        polite stop until it returns), then started from its
 *                        current file
 *     loader stopped  -> Start (after an exit from the overlay menu, say)
 *
 *   No interface, as on Switch 1: it does its work and returns to the homebrew
 *   menu. How it went is written to /kaihen/ovl-reload.log.
 *
 *   For the latest updates and contributions, visit the project's GitHub repository.
 *   (GitHub Repository: https://github.com/ppkantorski/nx-ovlloader)
 *
 *   Note: Please be aware that this notice cannot be altered or removed. It is a part
 *   of the project's documentation and must remain intact.
 *
 *  Licensed under ISC
 *  Copyright (c) 2026 ppkantorski
 ********************************************************************************/

#include <stdio.h>
#include <string.h>

#include <switch.h>
#include <kaihen.h>

// The loader's plugin; up to 2.0.4 named "ovll" (still started when only that one is there)
#define NewPluginName   "nx-ovlloader"
#define OldPluginName   "ovll"
#define LogPath         "sdmc:/kaihen/ovl-reload.log"
#define PollNs          50000000ULL     // 50 ms
#define ActionTimeoutNs 15000000000ULL  // 15 s: the start itself waits up to 5 s for ready

static void writeLog(const char* line) {
    FILE* f = fopen(LogPath, "w");
    if (f) {
        fputs(line, f);
        fputc('\n', f);
        fclose(f);
    }
}

static bool fileExists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static const char* outcomeName(u32 outcome) {
    switch (outcome) {
        case HenPluginOutcome_Stopped:         return "stopped";
        case HenPluginOutcome_Running:         return "running";
        case HenPluginOutcome_Published:       return "running";
        case HenPluginOutcome_NotReady:        return "started, but not ready in 5 seconds";
        case HenPluginOutcome_TooManyServices: return "running (kaiHEN's service list is full)";
        default:                               return "unknown";
    }
}

int main(int argc, char** argv) {
    char line[192];

    Service ro, hen;
    Result rc = kaihenGetRoSession(&ro);
    if (R_FAILED(rc)) {
        snprintf(line, sizeof(line), "Ultrahand Reload: not started by kaiHEN's loader (rc=0x%08X)", rc);
        writeLog(line);
        return 1;
    }
    rc = kaihenOpenHomebrewSession(&ro, &hen);   // (ro does not own its handle: not closed)
    if (R_FAILED(rc)) {
        snprintf(line, sizeof(line), "Ultrahand Reload: no kaiHEN session (rc=0x%08X)", rc);
        writeLog(line);
        return 1;
    }

    // nx-ovlloader when its file is there, else the old "ovll"
    const bool newName = fileExists("sdmc:/kaihen/plugins/" NewPluginName "/" NewPluginName ".nso") ||
                         fileExists("sdmc:/kaihen/plugins/" NewPluginName ".nso");
    const char* const PluginName = newName ? NewPluginName : OldPluginName;

    // An old "ovll" still running beside it (this boot started both: nx-ovlloader then left the
    // overlays to it, see its retireOldLoader) is ended first: one loader only
    if (newName) {
        HenPluginName old;
        memset(&old, 0, sizeof(old));
        strncpy(old.name, OldPluginName, sizeof(old.name) - 1);
        HenPluginProcess oldProcess;
        memset(&oldProcess, 0, sizeof(oldProcess));
        if (R_SUCCEEDED(henGetPluginProcess(&hen, &old, &oldProcess)) &&
            oldProcess.state != HenPluginState_Stopped &&
            R_SUCCEEDED(henRunPluginAction(&hen, &old, HenPluginAction_ForceStop))) {
            HenPluginActionStatus st;
            memset(&st, 0, sizeof(st));
            const u64 t0 = armTicksToNs(armGetSystemTick());
            while (R_SUCCEEDED(henGetPluginActionStatus(&hen, &st)) &&
                   st.phase != HenPluginActionPhase_Finished &&
                   armTicksToNs(armGetSystemTick()) - t0 < ActionTimeoutNs)
                svcSleepThread(PollNs);
        }
    }

    HenPluginName name;
    memset(&name, 0, sizeof(name));
    strncpy(name.name, PluginName, sizeof(name.name) - 1);

    HenPluginProcess process;
    memset(&process, 0, sizeof(process));
    const bool running = R_SUCCEEDED(henGetPluginProcess(&hen, &name, &process)) &&
                         process.state != HenPluginState_Stopped;
    const HenPluginAction action = running ? HenPluginAction_ForceRestart : HenPluginAction_Start;

    rc = henRunPluginAction(&hen, &name, action);
    if (R_FAILED(rc)) {
        snprintf(line, sizeof(line), "Ultrahand Reload: kaiHEN refused to %s %s (rc=0x%08X)",
                 running ? "restart" : "start", PluginName, rc);
        writeLog(line);
        serviceClose(&hen);
        return 1;
    }

    // The action runs on kaiHEN's side: follow it to its end.
    HenPluginActionStatus status;
    memset(&status, 0, sizeof(status));
    const u64 start = armTicksToNs(armGetSystemTick());
    for (;;) {
        if (R_FAILED(henGetPluginActionStatus(&hen, &status)) ||
            status.phase == HenPluginActionPhase_Finished ||
            armTicksToNs(armGetSystemTick()) - start >= ActionTimeoutNs)
            break;
        svcSleepThread(PollNs);
    }

    if (status.phase != HenPluginActionPhase_Finished) {
        snprintf(line, sizeof(line), "Ultrahand Reload: %s %s did not finish (stage %u)",
                 running ? "restarting" : "starting", PluginName, (unsigned)status.stage);
    } else if (R_FAILED(status.result)) {
        snprintf(line, sizeof(line), "Ultrahand Reload: %s %s failed at stage %u (rc=0x%08X)",
                 running ? "restarting" : "starting", PluginName, (unsigned)status.stage, status.result);
    } else {
        snprintf(line, sizeof(line), "Ultrahand Reload: %s %s, now %s (pid %llu)",
                 running ? "restarted" : "started", PluginName, outcomeName(status.outcome),
                 (unsigned long long)status.process_id);
    }
    writeLog(line);
    serviceClose(&hen);
    return (status.phase == HenPluginActionPhase_Finished && R_SUCCEEDED(status.result)) ? 0 : 1;
}
