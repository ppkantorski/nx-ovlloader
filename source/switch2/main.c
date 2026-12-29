/********************************************************************************
 * File: main.c
 * Author: ppkantorski
 * Description:
 *   nx-ovlloader: overlay NRO loader for Switch 2, built as a kaiHEN plugin
 *   (/kaihen/plugins/nx-ovlloader/nx-ovlloader.nso). Chainloads sdmc:/switch/.overlays/ovlmenu.ovl.
 *
 *   Packaging/startup mirrors kaihen-ftpd-plugin: a plain NSO via elf2nso with
 *   no custom NPDM (ns2jb cannot use one), pluginRuntimeInitialize() plus empty
 *   __appInit/__appExit, and link order -lkaihen_plugin -lounce_core.
 *
 *   NROs are mapped the same way ounce-hbloader maps them: the file is staged
 *   in heap and mapped with ldrRoLoadNro, entered with hbloaderSwitch2Enter,
 *   and released with KaihenRoCommand_ReleaseJitCode + ldrRoUnloadNro. An overlay
 *   that leaves threads running, or a reload request, makes the loader restart
 *   itself through kaiHEN. Stop and restart from kaiHEN end the process at once.
 *   Per-NRO process, FS and SM handles come from a HEN homebrew session opened
 *   through RO, exactly like hbloader. heap_size.bin sizes the loader's heap,
 *   resized in place between overlays.
 *
 *   For the latest updates and contributions, visit the project's GitHub repository.
 *   (GitHub Repository: https://github.com/ppkantorski/nx-ovlloader)
 *
 *   Note: Please be aware that this notice cannot be altered or removed. It is a part
 *   of the project's documentation and must remain intact.
 *
 *  Licensed under ISC
 *  Copyright (c) 2017-2018 nx-hbloader Authors
 *  Copyright (c) 2020-2023 WerWolv
 *  Copyright (c) 2024-2026 ppkantorski
 ********************************************************************************/

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "config.h"
#include "cycle.h"
#include "entry.h"
#include "leak_check.h"
#include "plugin_cores.h"
#include <kaihen.h>
#include <kaihen/plugin.h>

static const char MenuPath[] = "sdmc:/switch/.overlays/ovlmenu.ovl";
// The last overlay that left something behind (threads, memory, mappings), written
// only then; hbmenu's loader uses /kaihen/nro-cleanup.txt, so overlays report elsewhere.
#if defined(OVLL_LOGGING) || defined(OVLL_VERBOSE)
static const char CleanupStatusPath[] = "/kaihen/ovl-cleanup.txt";
#endif
static const char HeapConfigPath[] = "/config/nx-ovlloader/heap_size.bin";
static const char ExitFlagPath[] = "/config/nx-ovlloader/exit_flag.bin";
static const char ReloadFlagPath[] = "/config/nx-ovlloader/reload_flag.bin";
// Ultrahand's own flag for a restart it should not treat as a boot: it shows "Ultrahand has
// restarted." instead of "Ultrahand has started." and skips its boot commands. The loader sets
// it whenever it recovers on its own (an overlay that would not load, or that crashed).
static const char UltrahandFlagsDir[] = "/config/ultrahand/flags";
static const char ReloadingFlagPath[] = "/config/ultrahand/flags/RELOADING.flag";
// Loader-owned newlib heap; the rest of __nx_heap_size stages overlay files.
#define LoaderHeapBytes ((size_t)0x200000)
#define PageSize ((size_t)0x1000)
// The syscalls this process may make, by the signed policy kaiHEN started it under: bsdsocket's
// (0x0400000000000012, cores 0-7), or migration's (0x040000000000003a) when kaiHEN's LayeredFS
// is off. Bit n of word n / 64. libnx code chooses its paths from these hints
// (jitCreate, envIsSyscallHinted), and a syscall the policy forbids ends the process, so overlays
// are told exactly these: readPolicySyscalls takes them from the policy itself, in the package
// HEN made to start this process. Until then, and if it can't be read, they are migration's.
static u64 g_syscallHints[3] = {
    UINT64_C(0x003003fffffffffe),   // 0x01-0x29, 0x34, 0x35
    UINT64_C(0x000000000006003f),   // 0x40-0x45, 0x51, 0x52
    0,
};
// The loader's own plugin name (/kaihen/plugins/nx-ovlloader/nx-ovlloader.nso), for kaiHEN's
// plugin actions. Up to 2.0.4 it was "ovll" (see retireOldLoader).
#define LoaderPluginName "nx-ovlloader"
#define OldLoaderPluginName "ovll"
#define RetrySleepNs 1000000000ULL
// An overlay that will not load (still being copied, say, and locked by the copy) is tried this
// many more times, RetrySleepNs apart, before the loader goes back to the overlay menu.
#define LoadRetryLimit 2u
// A crash of the overlay menu this soon after the loader started is not recovered from: the
// restart would only load the menu again (a damaged ovlmenu.ovl would restart forever).
#define CrashLoopGuardNs 10000000000ULL
#define HenPollSleepNs 100000000ULL

// Logging is built in only with LOGGING=1 (OVLL_LOGGING) or LOGGING=2 (OVLL_VERBOSE, every
// overlay switch too). A release build writes nothing to the SD card: no boot log and no
// cleanup report.
#if defined(OVLL_VERBOSE) && !defined(OVLL_LOGGING)
#define OVLL_LOGGING 1
#endif

#ifdef OVLL_LOGGING
// Boot log for bring-up: truncated at plugin start, appended afterwards.
// The loader also writes /kaihen/ovl-cleanup.txt (leak reports) per unload.
static const char LoaderLogPath[] = "/kaihen/ovl-loader.log";

static FsFileSystem g_logFs;
static bool g_logFsOpen = false;

static void ovlLogWrite(const char* line, size_t len) {
    FsFile f;
    Result rc = fsFsOpenFile(&g_logFs, LoaderLogPath, FsOpenMode_Write | FsOpenMode_Append, &f);
    if (R_FAILED(rc)) {
        if (R_FAILED(fsFsCreateFile(&g_logFs, LoaderLogPath, 0, 0)))
            return;
        rc = fsFsOpenFile(&g_logFs, LoaderLogPath, FsOpenMode_Write | FsOpenMode_Append, &f);
        if (R_FAILED(rc))
            return;
    }
    s64 size = 0;
    if (R_SUCCEEDED(fsFileGetSize(&f, &size)) && size >= 0)
        fsFileWrite(&f, (u64)size, line, len, FsWriteOption_Flush);
    fsFileClose(&f);
}

static void ovlLogV(const char* fmt, va_list ap) {
    if (!g_logFsOpen)
        return;
    char line[256];
    int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
    if (n < 0)
        return;
    size_t len = strlen(line);
    if (len > sizeof(line) - 2)
        len = sizeof(line) - 2;
    line[len++] = '\n';
    line[len] = '\0';
    ovlLogWrite(line, len);
}

// A log line of two strings, without stdio: for the crash path (ovllOverlayCrashed), where the
// thread that faulted may hold the overlay's newlib state, not the loader's.
static void ovlLogParts(const char* a, const char* b) {
    if (!g_logFsOpen)
        return;
    char line[256];
    size_t len = 0;
    for (const char* part = a; part; part = (part == a) ? b : NULL) {
        while (*part && len < sizeof(line) - 2)
            line[len++] = *part++;
    }
    line[len++] = '\n';
    line[len] = '\0';
    ovlLogWrite(line, len);
}

static void ovlLog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ovlLogV(fmt, ap);
    va_end(ap);
}

#else
// (no-ops the compiler drops; their arguments still count as used)
static inline __attribute__((format(printf, 1, 2))) void ovlLog(const char* fmt, ...) { (void)fmt; }
static inline void ovlLogParts(const char* a, const char* b) { (void)a; (void)b; }
#endif

// Every overlay switch, for bring-up: each line costs an SD open, write and flush, so
// only with -DOVLL_VERBOSE=1. Failures are logged with ovlLog either way.
#ifdef OVLL_VERBOSE
#define ovlTrace(...) ovlLog(__VA_ARGS__)
#else
#define ovlTrace(...) ((void)0)
#endif

static u8 g_nro_stack[0x100000] __attribute__((aligned(16)));

// The loader's half of the thread's TLS (0x100..0x200), which holds libnx's
// ThreadVars: the reent and thread pointers. An overlay built with libnx's
// runtime replaces them with its own, so restore the loader's after each
// overlay returns, as upstream nx-hbloader does (its source/main.c).
#define SavedTlsOffset 0x100
#define SavedTlsSize 0x100
static u8 g_saved_tls[SavedTlsSize];
static u8* g_heap_base = NULL;
static size_t g_heap_size = 0;
static u128 g_userIdStorage = 0;
// Last heap_size.bin contents seen; a change resizes the heap and reloads the menu.
static u64 g_seenHeapConfig = 0;
// The plugin's service, so HEN lists it and can act on it. Exit requests are not accepted:
// the loader runs inside the overlay (ovlmenu.ovl stays resident) and could never answer one.
// HEN then ends the process at once, as pm does on Switch 1; the kernel and RO
// (roSessionClose) release everything it held.
static PluginService g_pluginService;
static bool g_pluginServiceStarted = false;

// The module name header (the block at the start of the read-only segment, which the linker
// otherwise writes from the file name), with the version in a field of its own after the name:
// {0, length, "nx-ovlloader"}, then, 4-aligned, {"NXVR", length, version}. Ultrahand and ovl-sysmodules
// read the loader's version there (ult::module::version). kaiHEN goes by the file name.
typedef struct {
    u32  nameZero;
    u32  nameLength;
    char name[16];                         // "nx-ovlloader", NUL, padding to 4
    char versionMagic[4];                  // "NXVR"
    u32  versionLength;
    char version[sizeof(MODULE_VERSION)];   // "2.1.0": no "v", as sys-tune and sys-haze
} OvllModuleHeader;
__attribute__((section(".nx-module-name"), used, aligned(4)))
static const OvllModuleHeader g_moduleHeader = {
    0, sizeof(LoaderPluginName) - 1, LoaderPluginName,
    {'N', 'X', 'V', 'R'}, sizeof(MODULE_VERSION) - 1, MODULE_VERSION,
};

static const char g_noticeText[] =
    "nx-ovlloader " VERSION "\0"
    "What gives an idea power? Its origin? Its truth? Its reach? No. Its ability to collapse, reassemble, and still mean the same thing.";

static size_t pageAlign(size_t size) {
    return (size + PageSize - 1) & ~(PageSize - 1);
}

static Result getHomebrewSession(Service* out) {
    return kaihenOpenHomebrewSession(ldrRoGetServiceSession(), out);
}

static Result openSdFilesystem(Handle root, FsFileSystem* out) {
    Service service = {0};
    serviceCreate(&service, root);
    service.own_handle = false;
    return serviceDispatch(&service, 18, .out_num_objects = 1, .out_objects = &out->s);
}

// Only overlays with the Switch 2 signature ("ULTR2", appended by libultrahand) are loaded
#define Switch2Signature        "ULTR2"
#define Switch2SignatureSize    ((size_t)5)
#define ResultNotSwitch2Overlay MAKERESULT(348, 2)

static Result readImage(FsFileSystem* sd, const char* path, u8* staging, size_t capacity,
                 NroHeader* header) {
    const char* sd_path = path;
    if (strncmp(path, "sdmc:/", 6) == 0) {
        sd_path = path + 5;
    } else if (path[0] != '/') {
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
    FsFile file = {0};
    Result rc = fsFsOpenFile(sd, sd_path, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        return rc;
    }

    s64 file_size = 0;
    rc = fsFileGetSize(&file, &file_size);
    if (R_SUCCEEDED(rc) && file_size < (s64)(sizeof(NroStart) + sizeof(NroHeader))) {
        rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }

    u64 count = 0;
    if (R_SUCCEEDED(rc)) {
        char tail[Switch2SignatureSize];
        rc = fsFileRead(&file, file_size - (s64)Switch2SignatureSize, tail, sizeof(tail), FsReadOption_None, &count);
        if (R_SUCCEEDED(rc) &&
            (count != sizeof(tail) || memcmp(tail, Switch2Signature, Switch2SignatureSize) != 0)) {
            rc = ResultNotSwitch2Overlay;
        }
    }
    if (R_SUCCEEDED(rc)) {
        rc = fsFileRead(&file, 0, staging, sizeof(NroStart) + sizeof(NroHeader), FsReadOption_None, &count);
        if (R_SUCCEEDED(rc) && count != sizeof(NroStart) + sizeof(NroHeader)) {
            rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        }
    }
    if (R_SUCCEEDED(rc)) {
        memcpy(header, staging + sizeof(NroStart), sizeof(*header));
        if (header->magic != NROHEADER_MAGIC || !header->size ||
            header->size > (u64)(file_size) || header->size > capacity ||
            (header->size | header->bss_size) & (PageSize - 1)) {
            rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        }
    }
    if (R_SUCCEEDED(rc)) {
        // The rest of the image in one read (the start and header are in already), as
        // nx-ovlloader on Switch 1 reads it: one FS request, not one per 64 KB.
        const u64 offset = sizeof(NroStart) + sizeof(NroHeader);
        const u64 size = header->size - offset;
        rc = fsFileRead(&file, offset, staging + offset, size, FsReadOption_None, &count);
        if (R_SUCCEEDED(rc) && count != size) {
            rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        }
    }
    fsFileClose(&file);
    return rc;
}

//--------------------------------------------------------------------------
// heap_size.bin / exit_flag.bin / reload_flag.bin (Ultrahand compatibility)
//--------------------------------------------------------------------------

static bool readU64File(FsFileSystem* sd, const char* path, u64* out) {
    FsFile file = {0};
    if (R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Read, &file))) {
        return false;
    }
    u64 got = 0;
    Result rc = fsFileRead(&file, 0, out, sizeof(*out), FsReadOption_None, &got);
    fsFileClose(&file);
    return R_SUCCEEDED(rc) && got == sizeof(*out);
}

static bool isValidHeapSize(u64 size) {
    const u64 twoMB = 0x200000;
    return size != 0 && size != twoMB && size % twoMB == 0;
}

// heap_size.bin on Switch 2 is the loader's whole heap (Ultrahand's slider:
// 32-64 MiB), not Switch 1's overlay heap. The loader keeps 2 MiB, the overlay
// file ~2 MiB and Ultrahand's 1080p display buffers ~16.6 MiB of it, so below
// 32 MiB Ultrahand has 8 MiB or less left (no full colour, little room for a
// 1080p wallpaper). It comes out of the System pool, as on Switch 1. Switch 2 has
// over 160 MiB of that free with a 32 MiB heap, so the default is 48 MiB (room for
// a full-screen 1080p overlay drawn in RGBA8888) and up to 64 MiB can be chosen;
// growing always leaves HeapSystemReserve to the system (heapSizeThatFits).
// Returns 0 for a value to ignore (a Switch 1 size such as
// 4-10 MiB, an older 26-30 MiB setting, or one that is not a heap size): the
// heap then stays at the 48 MiB it starts with.
#define HeapStepBytes    ((size_t)0x200000)
#define HeapMinBytes     ((size_t)0x2000000)   // 32 MiB
#define HeapDefaultBytes ((size_t)0x3000000)   // 48 MiB
#define HeapMaxBytes     ((size_t)0x4000000)   // 64 MiB
#define HeapSystemReserve ((u64)0x1000000)     // 16 MiB (Ultrahand's slider leaves as much)
static size_t configuredHeapSize(u64 value) {
    if (!isValidHeapSize(value) || value < HeapMinBytes) {
        return 0;
    }
    return value > HeapMaxBytes ? HeapMaxBytes : (size_t)value;
}

// Consumes a transient flag file. Returns true when the flag was present.
static bool consumeFlag(FsFileSystem* sd, const char* path) {
    FsFile file = {0};
    if (R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Read, &file))) {
        return false;
    }
    fsFileClose(&file);
    fsFsDeleteFile(sd, path);
    return true;
}

// Leaves Ultrahand's RELOADING flag (see ReloadingFlagPath) for the menu that loads next.
// Only on a recovery, never on a normal switch: costs nothing otherwise.
static void markReloading(FsFileSystem* sd) {
    if (R_FAILED(fsFsCreateFile(sd, ReloadingFlagPath, 0, 0))) {
        // (Already there is fine; a missing folder is made once.)
        fsFsCreateDirectory(sd, "/config");
        fsFsCreateDirectory(sd, "/config/ultrahand");
        fsFsCreateDirectory(sd, UltrahandFlagsDir);
        fsFsCreateFile(sd, ReloadingFlagPath, 0, 0);
    }
}

// Zero-initialised: INVALID_HANDLE is 0.
typedef struct CleanPlatform {
    Service* hen;
    FsFileSystem sd;
    char loaded_path[HBLOADER_NEXT_PATH_BYTES];
    Handle process;
    Handle sm;
    Handle nro_root;
    u8* staging;
    size_t capacity;
    size_t occupied;
    u64 mapped_entry;
} CleanPlatform;

static Result mapImage(void* opaque, const char* path, HbloaderMappedImage* out) {
    CleanPlatform* platform = (CleanPlatform*)opaque;
    snprintf(platform->loaded_path, sizeof(platform->loaded_path), "%s", path);
    NroHeader header = {0};
    Result rc = readImage(&platform->sd, path, platform->staging, platform->capacity, &header);
    if (R_FAILED(rc)) {
        return rc;
    }

    platform->occupied = pageAlign((size_t)(header.size) + header.bss_size);
    if (platform->occupied >= platform->capacity) {
        return MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    }
    memset(platform->staging + header.size, 0, header.bss_size);

    rc = ldrRoLoadNro(&platform->mapped_entry, (u64)(platform->staging),
                      header.size, (u64)(platform->staging + header.size),
                      header.bss_size);
    if (R_FAILED(rc)) {
        ovlLog("map %s failed: size=0x%x bss=0x%x rc=%08X", path,
               (unsigned)header.size, (unsigned)header.bss_size, (unsigned)rc);
    } else {
        ovlTrace("map %s: size=0x%x bss=0x%x entry=0x%llx", path,
                 (unsigned)header.size, (unsigned)header.bss_size,
                 (unsigned long long)platform->mapped_entry);
    }
    if (R_SUCCEEDED(rc)) {
        out->entry = platform->mapped_entry;
        out->owner = platform;
    }
    return rc;
}

//-----------------------------------------------------------------------------
// What an overlay left behind (from ounce-hbloader clean_main.cpp)
//-----------------------------------------------------------------------------

// The process before the first overlay, and after the last one returned.
static HbloaderSnapshot g_baseline;
static HbloaderSnapshot g_current;
// Ended threads whose handles the last overlay left open and the loader closed.
static u32 g_closed_thread_handles = 0;
// Why the loader restarted over the last overlay's threads, for the cleanup
// record. Empty when it did not.
static char g_exit_reason[256];

static u32 queryMemory(void* context, u64 address, HbloaderMemoryBlock* out) {
    MemoryInfo info = {0};
    u32 page = 0;
    const Result rc = svcQueryMemory(&info, &page, address);
    if (R_SUCCEEDED(rc)) {
        *out = (HbloaderMemoryBlock){info.addr, info.size, info.type, info.attr, info.perm,
                                     info.ipc_refcount, info.device_refcount};
    }
    return rc;
}

static u32 freeThreadCount(void* context, u64* out) {
    return svcGetInfo(out, InfoType_FreeThreadCount, CUR_PROCESS_HANDLE, 0);
}

static u32 usedMemorySize(void* context, u64* out) {
    return svcGetInfo(out, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
}

static void takeSnapshot(HbloaderSnapshot* out) {
    const HbloaderProcessQueries queries = {NULL, queryMemory, freeThreadCount, usedMemorySize};
    const u64 loader_heap = (u64)(g_heap_base);
    hbloaderTakeSnapshot(&queries, loader_heap, loader_heap + LoaderHeapBytes, out);
}

#ifdef OVLL_LOGGING
// Writes the check of the last overlay to the SD card, replacing the previous one.
static bool sameBlock(const HbloaderMemoryBlock* a, const HbloaderMemoryBlock* b) {
    return a->address == b->address && a->size == b->size && a->type == b->type &&
        a->attributes == b->attributes && a->permission == b->permission &&
        a->ipc_references == b->ipc_references && a->device_references == b->device_references;
}

// Appends each block of the current map that the baseline does not have. Both maps
// are in address order and their blocks do not overlap, so one pass over both finds
// them (a block is known only if the baseline has one at the same address).
static int appendChangedBlocks(char* text, size_t capacity, int length) {
    const u32 MaxListed = 32;
    u32 listed = 0;
    u32 old = 0;
    for (u32 index = 0; index < g_current.block_count && listed < MaxListed; index++) {
        const HbloaderMemoryBlock* block = &g_current.blocks[index];
        while (old < g_baseline.block_count && g_baseline.blocks[old].address < block->address) {
            old++;
        }
        if (old < g_baseline.block_count && sameBlock(block, &g_baseline.blocks[old])) {
            continue;
        }
        const int added = snprintf(text + length, capacity - length,
            "  0x%010llx size 0x%llx type 0x%x attributes 0x%x permission 0x%x ipc %u device %u\n",
            (unsigned long long)block->address, (unsigned long long)block->size,
            block->type, block->attributes, block->permission, block->ipc_references, block->device_references);
        if (added <= 0 || added >= (int)(capacity - length)) {
            break;
        }
        length += added;
        listed++;
    }
    return length;
}

static void writeCleanupStatus(FsFileSystem* sd, const char* program, const HbloaderLeakReport* leaks) {
    char text[4096];
    int length = snprintf(text, sizeof(text),
        "program: %s\n"
        "result: %s\n"
        "threads still in use: %lld%s\n"
        "memory still in use: %lld bytes%s\n"
        "changed memory map blocks: %u%s\n",
        program, hbloaderLeakFound(leaks) ? "left resources behind" : "clean",
        (long long)leaks->threads, leaks->threads_compared ? "" : " (not available)",
        (long long)leaks->memory, leaks->memory_compared ? "" : " (not available)",
        leaks->changed_blocks, leaks->map_compared ? "" : " (map not compared)");
    if (length > 0 && length < (int)(sizeof(text)) && leaks->has_changed_block) {
        const HbloaderMemoryBlock* block = &leaks->first_changed_block;
        length += snprintf(text + length, sizeof(text) - length,
            "first changed block: address 0x%llx, size 0x%llx, type 0x%x, attributes 0x%x, "
            "permission 0x%x, ipc references %u, device references %u\n",
            (unsigned long long)block->address, (unsigned long long)block->size,
            block->type, block->attributes, block->permission, block->ipc_references, block->device_references);
        if (length > 0 && length < (int)(sizeof(text))) {
            length += snprintf(text + length, sizeof(text) - length, "changed blocks:\n");
            length = appendChangedBlocks(text, sizeof(text), length);
        }
    }
    if (length > 0 && length < (int)(sizeof(text)) && g_exit_reason[0] != '\0') {
        length += snprintf(text + length, sizeof(text) - length, "%s\n", g_exit_reason);
    }
    if (length > 0 && length < (int)(sizeof(text)) && g_closed_thread_handles != 0) {
        length += snprintf(text + length, sizeof(text) - length,
            "ended threads the program did not close (released by the loader): %u\n",
            g_closed_thread_handles);
    }
    if (length <= 0 || length >= (int)(sizeof(text))) {
        return;
    }

    fsFsDeleteFile(sd, CleanupStatusPath);
    if (R_FAILED(fsFsCreateFile(sd, CleanupStatusPath, length, 0))) {
        return;
    }
    FsFile file = {0};
    if (R_SUCCEEDED(fsFsOpenFile(sd, CleanupStatusPath, FsOpenMode_Write, &file))) {
        fsFileWrite(&file, 0, text, length, FsWriteOption_Flush);
        fsFileClose(&file);
    }
}

#else
#define writeCleanupStatus(sd, program, leaks) ((void)0)
#endif

// Compares the process after an overlay returned and was unloaded with the
// baseline, and reports what is left: threads, memory, and mappings such as
// stack mirrors and the heap pages they lock.
static void checkAfterReturn(CleanPlatform* platform) {
#ifndef OVLL_LOGGING
    (void)platform;   // (a report only: nothing to do without logging)
    return;
#endif
    takeSnapshot(&g_current);
    HbloaderLeakReport leaks;
    hbloaderCompareSnapshots(&g_baseline, &g_current, &leaks);
    // Written only for an overlay that left something behind, so a clean switch costs
    // no SD writes; the file keeps the last such overlay's record.
    if (hbloaderLeakFound(&leaks) || g_closed_thread_handles != 0) {
        writeCleanupStatus(&platform->sd, platform->loaded_path, &leaks);
    }
}

// Unmaps the JIT code that the returned overlay left executable. Its source pages
// are in the heap that the next overlay uses.
static Result releaseJitCode(void) {
    const u64 pid_placeholder = 0;
    u64 released = 0;
    Result rc = serviceDispatchInOut(ldrRoGetServiceSession(),
                                     KaihenRoCommand_ReleaseJitCode,
                                     pid_placeholder, released, .in_send_pid = true);
    return rc;
}

// Unloads every NRO that the returned overlay (and the shared libraries that it
// or the loader pulled in for it) left mapped, via kaiHEN's RO command. This
// is the graceful-exit path: the overlay returns, and RO tears down its whole
// NRO set instead of leaving ovlmenu.ovl mapped.
static Result releaseNros(void) {
    const u64 pid_placeholder = 0;
    u64 released = 0;
    Result rc = serviceDispatchInOut(ldrRoGetServiceSession(),
                                      KaihenRoCommand_ReleaseNros,
                                      pid_placeholder, released, .in_send_pid = true);
    ovlTrace("release nros: rc=%08X count=%llu", (unsigned)rc, (unsigned long long)released);
    return rc;
}

// The service's handler: the loader serves no commands of its own.
static Result pluginServiceHandler(u32 command_id, const void* input, size_t input_size,
                                   void* output, size_t* output_size, void* context) {
    return MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

//-----------------------------------------------------------------------------
// Threads that a returned overlay left behind
//-----------------------------------------------------------------------------

// libnx and libounce-nx keep these 0x20 bytes at the end of each thread's
// 0x200-byte TLS slot (source/internal.h). threadExit leaves them in place,
// and the kernel clears a slot only when a new thread takes it.
typedef struct ThreadVars {
    u32 magic;
    Handle handle;
    u64 thread;
    u64 reent;
    u64 tls_tp;
} ThreadVars;
_Static_assert(sizeof(ThreadVars) == 0x20, "ThreadVars must be 0x20 bytes");
#define ThreadVarsMagic 0x21545624u // "!TV$"
#define ThreadLocalSlotSize ((u64)0x200)

// The start of a libnx-style Thread (include/switch/kernel/thread.h), which
// ThreadVars points to: enough to undo threadCreate's stack mirror.
typedef struct ThreadStart {
    Handle handle;
    bool owns_stack_mem;
    u64 stack_mem;
    u64 stack_mirror;
} ThreadStart;
_Static_assert(__builtin_offsetof(ThreadStart, stack_mem) == 8, "ThreadStart layout");
_Static_assert(__builtin_offsetof(ThreadStart, stack_mirror) == 16, "ThreadStart layout");

typedef struct NroThreads {
    u32 running;    ///< Still running: the image must stay mapped.
    u32 closed;     ///< Ended with its handle left open; the loader released it.
    u32 unreleased; ///< Ended, but its stack mirror could not be undone.
} NroThreads;

// True when every byte of the range is mapped readable. The range may span
// several blocks of the memory map: neighbouring pages in different states
// are separate blocks.
static bool isReadable(u64 address, u64 size) {
    const u64 end = address + size;
    while (address < end) {
        MemoryInfo info = {0};
        u32 page_info = 0;
        if (R_FAILED(svcQueryMemory(&info, &page_info, address)) || info.type == MemType_Unmapped ||
            !(info.perm & Perm_R) || info.addr + info.size <= address) {
            return false;
        }
        address = info.addr + info.size;
    }
    return true;
}

// Unmaps a thread's stack mirror, as threadClose does. The mirror otherwise
// keeps the stack's heap pages locked. The Thread is checked against the
// handle first, and the mirror's size comes from the memory map;
// svcUnmapMemory itself refuses a source that is not the mirror's.
static bool unmapStackMirror(const ThreadVars* vars) {
    ThreadStart thread = {0};
    if (vars->thread == 0 || (vars->thread & 7) != 0 || !isReadable(vars->thread, sizeof(thread))) {
        return false;
    }
    memcpy(&thread, (const void*)vars->thread, sizeof(thread));
    if (thread.handle != vars->handle) {
        return false;
    }
    if (thread.stack_mirror == 0) {
        return true;
    }
    MemoryInfo mirror = {0};
    u32 page_info = 0;
    if (R_FAILED(svcQueryMemory(&mirror, &page_info, thread.stack_mirror)) ||
        mirror.type != MemType_MappedMemory || mirror.addr != thread.stack_mirror) {
        return false;
    }
    return R_SUCCEEDED(svcUnmapMemory((void*)(thread.stack_mirror),
                                      (void*)(thread.stack_mem), mirror.size));
}

// Does what threadClose would have done for an ended thread: unmaps its stack
// mirror and closes its handle. False when the mirror could not be undone.
static bool releaseEndedThread(const ThreadVars* vars) {
    if (!unmapStackMirror(vars)) {
        return false;
    }
    svcCloseHandle(vars->handle);
    return true;
}

// True for the threads of the plugin service, which belong to the loader.
static bool isLoaderThread(Handle handle) {
    return g_pluginServiceStarted &&
        (handle == g_pluginService.worker_thread.handle ||
         handle == g_pluginService.control_thread.handle);
}

// Finds the threads that libnx-style runtimes created, through the ThreadVars
// in every TLS slot except those of the loader's own threads (the overlay ran
// on the loader's main thread). Releases those that have ended and counts those
// that still run. A slot keeps the values
// of a thread whose object is already gone, so only a handle that still names
// a thread is acted on.
static NroThreads handleNroThreads(void) {
    NroThreads threads = {0};
    const u64 own_slot = (u64)(armGetTls()) & ~(ThreadLocalSlotSize - 1);
    const Handle main_thread = envGetMainThreadHandle();
    u64 address = 0;
    for (;;) {
        MemoryInfo info = {0};
        u32 page_info = 0;
        if (R_FAILED(svcQueryMemory(&info, &page_info, address))) {
            break;
        }
        if (info.type == MemType_ThreadLocal && (info.perm & Perm_R)) {
            for (u64 slot = info.addr; slot + ThreadLocalSlotSize <= info.addr + info.size;
                 slot += ThreadLocalSlotSize) {
                if (slot == own_slot) {
                    continue;
                }
                ThreadVars vars;
                memcpy(&vars, (const void*)(slot + ThreadLocalSlotSize - sizeof(vars)),
                            sizeof(vars));
                if (vars.magic != ThreadVarsMagic || vars.handle == INVALID_HANDLE ||
                    vars.handle == main_thread || isLoaderThread(vars.handle)) {
                    continue;
                }
                // Only a handle that still names a thread is acted on.
                u64 thread_id = 0;
                if (R_FAILED(svcGetThreadId(&thread_id, vars.handle))) {
                    continue;
                }
                // A thread handle is signaled once the thread has ended.
                s32 index = -1;
                if (R_FAILED(svcWaitSynchronization(&index, &vars.handle, 1, 0))) {
                    // Still running. It cannot be paused here: migration's policy
                    // does not allow svcSetThreadActivity or svcGetThreadContext3 (see
                    // g_syscallHints), so the loader restarts (unloadImage).
                    threads.running++;
                    continue;
                }
                if (releaseEndedThread(&vars)) {
                    threads.closed++;
                } else {
                    threads.unreleased++;
                }
            }
        }
        const u64 next = info.addr + info.size;
        if (next <= address) {
            break;
        }
        address = next;
    }
    return threads;
}

// Asks kaiHEN to start this plugin again from its file. kaiHEN accepts at once and
// acts on a thread of its own: it ends this process (or finds it ended) and
// starts a new one.
static Result restartLoader(Service* hen) {
    HenPluginName name;
    memset(&name, 0, sizeof(name));
    strncpy(name.name, LoaderPluginName, sizeof(name.name) - 1);
    const Result rc = henRunPluginAction(hen, &name, HenPluginAction_ForceRestart);
    ovlLog("restart requested: rc=%08X", (unsigned)rc);
    return rc;
}

//-----------------------------------------------------------------------------
// An overlay that crashed
//-----------------------------------------------------------------------------

// Set while overlays run (runOverlays), for the crash path below.
static Service* g_crashHen = NULL;
static FsFileSystem* g_crashSd = NULL;
static const char* g_crashPath = NULL;
static u64 g_loaderStartTick = 0;
// Used by entry.S: the first thread to fault runs ovllOverlayCrashed on this stack; any other
// that faults meanwhile waits for the process to end.
u8 g_crashStack[0x4000] __attribute__((aligned(16)));
u32 g_crashOnce = 0;

// Called from __libnx_exception_entry (entry.S) when the running overlay faults, in place of the
// overlay's own handler, which could only end the process and leave no overlay system until
// Ultrahand Reload. Does what Ultrahand Reload does: kaiHEN starts the loader again (and ends
// this process), with RELOADING.flag set so Ultrahand shows "Ultrahand has restarted.". Runs
// only on a crash, so it costs nothing otherwise. Uses no stdio or malloc: the faulting thread
// may be the overlay's, with the overlay's newlib state in its TLS. Never returns.
void ovllOverlayCrashed(void) {
    const char* path = (g_crashPath && g_crashPath[0]) ? g_crashPath : "(unknown)";
    const bool menu = strcmp(path, MenuPath) == 0;
    const u64 uptime = armTicksToNs(armGetSystemTick() - g_loaderStartTick);
    if (!g_crashHen || !g_crashSd || (menu && uptime < CrashLoopGuardNs)) {
        ovlLogParts("overlay crashed, not restarting (menu crashed at start): ", path);
        svcExitProcess();
    }
    ovlLogParts("overlay crashed, restarting the loader: ", path);
    markReloading(g_crashSd);
    HenPluginName name;
    memset(&name, 0, sizeof(name));
    strncpy(name.name, LoaderPluginName, sizeof(name.name) - 1);
    if (R_FAILED(henRunPluginAction(g_crashHen, &name, HenPluginAction_ForceRestart)))
        fsFsDeleteFile(g_crashSd, ReloadingFlagPath);   // (or the next boot would take itself for a restart)
    svcExitProcess();
    __builtin_unreachable();
}

static Result unloadImage(void* opaque, const HbloaderMappedImage* image) {
    CleanPlatform* platform = (CleanPlatform*)opaque;

    // A returned overlay may still own threads. One that has ended but that the
    // overlay never closed is harmless once released: its stack mirror unmapped
    // and its handle closed, as threadClose would. One that still runs may be
    // executing this image, and unmapping it would leave that thread running
    // freed code. The policy does not let the loader pause it, so the process is
    // the ownership boundary: the loader asks kaiHEN to start it again and ends
    // while the image is still mapped, and the kernel retires the threads. The
    // overlay system comes back on its own, as Switch 1's nx-ovlreloader did.
    //
    // The scan does not depend on the free thread count: that count belongs
    // to the resource limit, which a plugin may share with other processes.
    // It is only logged.
    g_closed_thread_handles = 0;
    g_exit_reason[0] = '\0';
#ifdef OVLL_VERBOSE
    takeSnapshot(&g_current);   // (only for this line: checkAfterReturn takes its own)
    ovlTrace("unload: free threads %llu, %llu before the first overlay",
             (unsigned long long)(g_current.free_threads),
             (unsigned long long)(g_baseline.free_threads));
#endif
    const NroThreads threads = handleNroThreads();
    ovlTrace("unload: threads running=%u closed=%u unreleased=%u",
             threads.running, threads.closed, threads.unreleased);
    g_closed_thread_handles = threads.closed;
    if (threads.running != 0 || threads.unreleased != 0) {
        // Why the loader restarts, for the cleanup record.
        snprintf(g_exit_reason, sizeof(g_exit_reason),
            "the loader restarted: the program left %u threads running "
            "and %u ended threads it could not release",
            threads.running, threads.unreleased);
        ovlLog("%s", g_exit_reason);
    #ifdef OVLL_LOGGING
        takeSnapshot(&g_current);
        HbloaderLeakReport leaks;
        hbloaderCompareSnapshots(&g_baseline, &g_current, &leaks);
        writeCleanupStatus(&platform->sd, platform->loaded_path, &leaks);
    #endif
        restartLoader(platform->hen);
        svcExitProcess();
    }

    Result rc = releaseJitCode();
    if (R_FAILED(rc)) {
        ovlLog("release jit code failed: rc=%08X", (unsigned)rc);
        return rc;
    }

    // Prefer kaiHEN's graceful unload of the whole NRO set (ovlmenu.ovl plus
    // anything it or the loader pulled in). Fall back to the single-NRO unload
    // on kaiHEN versions that do not answer this command.
    rc = releaseNros();
    if (R_SUCCEEDED(rc)) {
        platform->mapped_entry = 0;
        checkAfterReturn(platform);
        return 0;
    }
    ovlLog("release nros failed (%08X), falling back to ldrRoUnloadNro", (unsigned)rc);

    rc = ldrRoUnloadNro(image->entry);
    if (R_SUCCEEDED(rc)) {
        platform->mapped_entry = 0;
        checkAfterReturn(platform);
    }
    return rc;
}

static Result prepareConfig(void* opaque, HbloaderConfigInput* out) {
    CleanPlatform* platform = (CleanPlatform*)opaque;
    out->main_thread_handle = envGetMainThreadHandle();
    out->process_handle = platform->process;
    out->fs_root_handle = platform->nro_root;
    out->ro_handle = ldrRoGetServiceSession()->session;
    // Each overlay gets a session of its own on HEN's SM proxy: one that
    // closes it, or makes SM close it, leaves the next overlay its own.
    if (platform->sm != INVALID_HANDLE) {
        svcCloseHandle(platform->sm);
        platform->sm = INVALID_HANDLE;
    }
    Result sm_rc = henGetServiceManager(platform->hen, &platform->sm);
    if (R_FAILED(sm_rc)) {
        return sm_rc;
    }
    out->sm_handle = platform->sm;
    // No debug BSD session: the overlay is the process's only BSD client.
    out->debug_bsd_handle = INVALID_HANDLE;
    out->debug_socket = -1;
    out->heap_address = (u64)(platform->staging + platform->occupied);
    out->heap_size = platform->capacity - platform->occupied;
    out->syscall_hints[0] = g_syscallHints[0];
    out->syscall_hints[1] = g_syscallHints[1];
    out->syscall_hints[2] = g_syscallHints[2];
    out->hos_version = MAKEHOSVERSION(20, 0, 0);
    out->random_seed[0] = randomGet64();
    out->random_seed[1] = randomGet64();
    out->user_id_storage = &g_userIdStorage;
    // Overlays are library applets, as on Switch 1 (Tesla / Ultrahand).
    out->is_application = 0;
    out->notice = g_noticeText;
    out->notice_size = sizeof(g_noticeText);
    return 0;
}

static Result enterImage(void* context, u64 entry, const HbloaderConfigEntry* entries,
                  u64 return_handle, u32* out_result) {
    // The plugin runtime owns this process's SM session; overlays run with
    // their own HEN proxy session, so the loader keeps its own open.
    u8* const tls = (u8*)(armGetTls());
    memcpy(g_saved_tls, tls + SavedTlsOffset, SavedTlsSize);
    *out_result = hbloaderSwitch2Enter(entries, return_handle, entry,
                                       g_nro_stack + sizeof(g_nro_stack));
    memcpy(tls + SavedTlsOffset, g_saved_tls, SavedTlsSize);
    return 0;
}

extern size_t __nx_heap_size;   // (defined with the plugin setup below)
// A larger size less what would take the system's free memory below HeapSystemReserve
// (never below the current size). The process's total is what it uses plus what is free.
static size_t heapSizeThatFits(size_t want) {
    u64 total = 0, used = 0;
    if (want <= g_heap_size ||
        R_FAILED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0)) ||
        R_FAILED(svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0))) {
        return want;
    }
    const u64 free_now = total > used ? total - used : 0;
    const u64 room = free_now > HeapSystemReserve ? free_now - HeapSystemReserve : 0;
    if (want - g_heap_size <= room) {
        return want;
    }
    return g_heap_size + (size_t)(room - room % HeapStepBytes);
}

// Sets the loader's heap to the configured size while no overlay is mapped:
// the staging area past the loader's own 2 MiB is then unused, and newlib's
// heap (the first 2 MiB) does not move, since the heap always starts at the
// heap region. A size the memory limit refuses is stepped down by 2 MiB toward
// the current one; a refused shrink keeps the current size. The baseline is
// taken again, since the heap is part of the memory map it records.
static void resizeHeap(CleanPlatform* plat, size_t want) {
    want = heapSizeThatFits(want);
    if (!want || want == g_heap_size) {
        return;
    }
    size_t size = want;
    for (;;) {
        void* base = NULL;
        const Result rc = svcSetHeapSize(&base, size);
        if (R_SUCCEEDED(rc) && base == g_heap_base) {
            ovlLog("heap: 0x%zx -> 0x%zx (asked 0x%zx)", g_heap_size, size, want);
            g_heap_size = size;
            __nx_heap_size = size;
            plat->capacity = size - LoaderHeapBytes;
            plat->occupied = 0;
            takeSnapshot(&g_baseline);
            return;
        }
        ovlLog("heap: 0x%zx refused: rc=%08X", size, (unsigned)rc);
        if (size < g_heap_size || size - HeapStepBytes <= g_heap_size) {
            return;
        }
        size -= HeapStepBytes;
    }
}

// Up to 2.0.4 this plugin was named "ovll" (/kaihen/plugins/ovll/ovll.nso). An SD card updated
// over one of those holds both, and kaiHEN started both this boot: two loaders would each start
// the overlay menu. The old file is renamed out of kaiHEN's way (a plugin folder without its
// <name>.nso starts nothing), so the next boot starts only this one. This boot the old one keeps
// the overlays when it runs (or HEN can't say it doesn't), and this one ends: true then.
static bool retireOldLoader(Service* hen) {
    static const char* const kOld[2][2] = {
        { "/kaihen/plugins/ovll/ovll.nso", "/kaihen/plugins/ovll/ovll.nso.old" },
        { "/kaihen/plugins/ovll.nso",      "/kaihen/plugins/ovll.nso.old" },   // (the older flat layout)
    };
    FsFileSystem sd;
    if (R_FAILED(fsOpenSdCardFileSystem(&sd)))
        return false;
    bool found = false;
    for (int i = 0; i < 2; i++) {
        FsDirEntryType type = FsDirEntryType_Dir;
        if (R_FAILED(fsFsGetEntryType(&sd, kOld[i][0], &type)) || type != FsDirEntryType_File)
            continue;
        found = true;
        fsFsDeleteFile(&sd, kOld[i][1]);   // (one left from an earlier time)
        const Result rc = fsFsRenameFile(&sd, kOld[i][0], kOld[i][1]);
        ovlLog("old loader %s renamed to .old: rc=%08X", kOld[i][0], (unsigned)rc);
    }
    fsFsClose(&sd);
    if (!found)
        return false;

    HenPluginName name;
    memset(&name, 0, sizeof(name));
    strncpy(name.name, OldLoaderPluginName, sizeof(name.name) - 1);
    HenPluginProcess process;
    memset(&process, 0, sizeof(process));
    const Result rc = henGetPluginProcess(hen, &name, &process);
    const bool oldRuns = R_FAILED(rc) || process.state != HenPluginState_Stopped;
    ovlLog("old loader " OldLoaderPluginName ": rc=%08X state=%u, %s", (unsigned)rc, (unsigned)process.state,
           oldRuns ? "it keeps the overlays until the next boot" : "not running");
    return oldRuns;
}

static Result runOverlays(Service* hen) {
    CleanPlatform plat = {0};
    plat.hen = hen;
    Result rc = henGetProcessHandle(hen, &plat.process);
    ovlLog("process handle: rc=%08X", (unsigned)rc);
    if (R_FAILED(rc)) {
        return rc;
    }

    Handle root = INVALID_HANDLE;
    rc = henGetFilesystemRoot(hen, &root);
    ovlLog("fs root: rc=%08X", (unsigned)rc);
    if (R_FAILED(rc)) {
        svcCloseHandle(plat.process);
        plat.process = INVALID_HANDLE;
        return rc;
    }
    rc = openSdFilesystem(root, &plat.sd);
    svcCloseHandle(root);
    ovlLog("sd open: rc=%08X", (unsigned)rc);
    if (R_FAILED(rc)) {
        svcCloseHandle(plat.process);
        plat.process = INVALID_HANDLE;
        return rc;
    }

    rc = henGetFilesystemRoot(hen, &plat.nro_root);
    ovlLog("nro root: rc=%08X", (unsigned)rc);
    if (R_FAILED(rc)) {
        fsFsClose(&plat.sd);
        svcCloseHandle(plat.process);
        plat.process = INVALID_HANDLE;
        return rc;
    }
    plat.staging = g_heap_base + LoaderHeapBytes;
    plat.capacity = g_heap_size - LoaderHeapBytes;
    ovlLog("staging=%p cap=0x%zx", plat.staging, plat.capacity);

    // Baseline heap_size.bin contents; a later change resizes the heap and
    // reloads the overlay menu.
    u64 hv = 0;
    if (readU64File(&plat.sd, HeapConfigPath, &hv) && isValidHeapSize(hv)) {
        g_seenHeapConfig = hv;
        ovlLog("heap cfg baseline: 0x%llx", (unsigned long long)hv);
        resizeHeap(&plat, configuredHeapSize(hv));
    }

    // The process as each overlay should leave it.
    takeSnapshot(&g_baseline);
    g_crashHen = hen;
    g_crashSd = &plat.sd;
    g_crashPath = plat.loaded_path;
    u32 loadRetries = 0;
    HbloaderCycle cycle = {0};
    HbloaderCyclePlatform platform = {
        &plat, mapImage, unloadImage, prepareConfig, enterImage,
    };

    for (;;) {
        const HbloaderCycleResult ran = hbloaderSwitch2Step(&cycle, &platform, MenuPath);
        if (ran.stage != HBLOADER_CYCLE_OK) {
            // Missing/corrupt overlay (or a mapping hiccup): stay resident
            // and retry instead of exiting; the old reloader respawned the
            // process for this, but a plugin just waits in place.
            ovlLog("load fail: stage=%d rc=%08X path=%s", (int)ran.stage, ran.result, cycle.next_path[0] ? cycle.next_path : MenuPath);
            // An overlay other than the menu that would not load (missing, incomplete, locked
            // while it is still being copied, or refused for having no ULTR2 signature): try it
            // a little longer, as a copy in progress ends, then go back to the overlay menu
            // instead of trying it forever with nothing on screen. The menu then says
            // "Ultrahand has restarted." (RELOADING.flag), as after Ultrahand Reload.
            if (ran.stage == HBLOADER_CYCLE_MAP && cycle.next_path[0] &&
                strcmp(cycle.next_path, MenuPath) != 0) {
                if (ran.result != ResultNotSwitch2Overlay && loadRetries < LoadRetryLimit) {
                    loadRetries++;
                    svcSleepThread(RetrySleepNs);
                    continue;
                }
                if (ran.result == ResultNotSwitch2Overlay) {
                    ovlLog("not a Switch 2 overlay (no ULTR2 signature): %s", cycle.next_path);
                }
                ovlLog("back to the overlay menu: %s did not load", cycle.next_path);
                loadRetries = 0;
                markReloading(&plat.sd);
                cycle.next_path[0] = 0;
                cycle.next_argv[0] = 0;
                continue;
            }
            if (consumeFlag(&plat.sd, ExitFlagPath)) {
                ovlLog("exit flag (on load fail)");
                break;
            }
            // The last overlay could not be unloaded, so nothing else can load: a fresh process
            if (ran.stage == HBLOADER_CYCLE_UNLOAD && R_SUCCEEDED(restartLoader(plat.hen))) {
                svcExitProcess();
            }
            u64 cur = 0;
            if (readU64File(&plat.sd, HeapConfigPath, &cur) && isValidHeapSize(cur)) {
                if (cur != g_seenHeapConfig && !cycle.has_mapping) {
                    resizeHeap(&plat, configuredHeapSize(cur));
                }
                g_seenHeapConfig = cur;
            }
            consumeFlag(&plat.sd, ReloadFlagPath);
            svcSleepThread(RetrySleepNs);
            continue;
        }
        loadRetries = 0;
        ovlTrace("overlay returned: result=%u", ran.result);
        // The overlay returned and was unloaded; honor the control flags.
        if (consumeFlag(&plat.sd, ExitFlagPath)) {
            ovlLog("exit flag");
            break;
        }
        bool reload = consumeFlag(&plat.sd, ReloadFlagPath);
        // A reload starts a fresh process, as nx-ovlreloader does on Switch 1, so anything the
        // overlay left behind (handles, sessions, mappings) goes with the old one. If kaiHEN
        // refuses, the menu is reloaded in place.
        if (reload && R_SUCCEEDED(restartLoader(plat.hen))) {
            svcExitProcess();
        }
        u64 cur = 0;
        if (readU64File(&plat.sd, HeapConfigPath, &cur) && isValidHeapSize(cur)) {
            if (cur != g_seenHeapConfig) {
                ovlLog("heap change: 0x%llx -> 0x%llx", (unsigned long long)g_seenHeapConfig, (unsigned long long)cur);
                reload = true;
                // Unload the overlay now (the next step would) so the heap
                // past the loader's own is free, then resize it.
                if (cycle.has_mapping && R_SUCCEEDED(unloadImage(&plat, &cycle.mapped))) {
                    cycle.mapped = (HbloaderMappedImage){0};
                    cycle.has_mapping = 0;
                }
                if (!cycle.has_mapping) {
                    resizeHeap(&plat, configuredHeapSize(cur));
                }
            }
            g_seenHeapConfig = cur;
        }
        if (reload) {
            ovlLog("reload");
            // A requested reload always returns to the overlay menu,
            // discarding any chainload the overlay asked for.
            cycle.next_path[0] = '\0';
            cycle.next_argv[0] = '\0';
        }
    }

    g_crashHen = NULL;
    g_crashSd = NULL;
    g_crashPath = NULL;
    if (cycle.has_mapping) {
        unloadImage(&plat, &cycle.mapped);
    }
    if (plat.nro_root != INVALID_HANDLE) {
        svcCloseHandle(plat.nro_root);
    }
    if (plat.sm != INVALID_HANDLE) {
        svcCloseHandle(plat.sm);
    }
    fsFsClose(&plat.sd);
    svcCloseHandle(plat.process);
    plat.process = INVALID_HANDLE;
    return 0;
}


// Plugin process setup (see <kaihen/plugin.h>). Mirrors kaihen-ftpd-plugin;
// the heap is larger so overlay files can stage in it.
u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x1000000;
u32 __nx_fs_num_sessions = 3;
void __appInit(void) {}
void __appExit(void) {}

extern char* fake_heap_start;
extern char* fake_heap_end;

void __libnx_initheap(void) {
    // Newlib/malloc lives in the first LoaderHeapBytes; overlay files stage
    // in the rest, like ounce-hbloader's LoaderHeapBytes reservation.
    // Starts at the default 48 MiB (Ultrahand's 1080p display buffers alone take
    // 16.6 MB). A size the process's memory limit refuses only fails the call, so
    // it steps down, to 16 MiB at worst. heap_size.bin, read once the SD card is
    // open, then sets the size Ultrahand chose.
    // (The steps below 32 MiB are only for a system that refuses more; no setting asks for them.)
    static const size_t kHeapSizes[] = { HeapDefaultBytes, 0x2800000, HeapMinBytes, 0x1C00000, 0x1A00000, 0x1800000, 0x1000000 };   // 48, 40, 32, 28, 26, 24, 16 MiB
    void* base = NULL;
    for (size_t i = 0; i < sizeof(kHeapSizes) / sizeof(kHeapSizes[0]); i++) {
        const size_t size = kHeapSizes[i];
        base = NULL;
        if (R_SUCCEEDED(svcSetHeapSize(&base, size)) && base) {
            __nx_heap_size = size;
            break;
        }
        base = NULL;
    }
    if (!base || __nx_heap_size <= LoaderHeapBytes) {
        return;
    }
    g_heap_base = (u8*)(base);
    g_heap_size = __nx_heap_size;
    fake_heap_start = (char*)(base);
    fake_heap_end = fake_heap_start + LoaderHeapBytes;
}


// Reads the system calls the policy allows into g_syscallHints: the kernel capabilities (ACI0) of
// main.npdm in the package HEN writes (common/policy_package.cpp in kaiHEN) just before it starts
// this process. False, with the hints unchanged, unless it is all there and is for this program.
static bool readPolicySyscalls(void) {
    static u8 npdm[0x2000];   // kaiHEN's own limit (SignedPolicy::Capacity)
    u64 programId = 0;
    if (R_FAILED(svcGetInfo(&programId, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)))
        return false;
    FsFileSystem sd;
    if (R_FAILED(fsOpenSdCardFileSystem(&sd)))
        return false;
    FsFile file;
    static const char path[FS_MAX_PATH] = "/kaihen/plugins/" LoaderPluginName "/" LoaderPluginName ".nsp";
    if (R_FAILED(fsFsOpenFile(&sd, path, FsOpenMode_Read, &file))) {
        fsFsClose(&sd);
        return false;
    }
    // PFS0: a 16-byte header, 24 bytes for each file (offset, size, name offset), the names
    u8 head[0x100];
    u64 read = 0, npdmSize = 0;
    if (R_SUCCEEDED(fsFileRead(&file, 0, head, sizeof(head), FsReadOption_None, &read)) &&
        read == sizeof(head) && memcmp(head, "PFS0", 4) == 0) {
        u32 count, namesSize;
        memcpy(&count, head + 4, 4);
        memcpy(&namesSize, head + 8, 4);
        const u64 names = 16 + (u64)count * 24;
        if (count <= 4 && namesSize <= sizeof(head) - names) {
            for (u32 i = 0; i < count; i++) {
                u64 offset, size;
                u32 name;
                memcpy(&offset, head + 16 + i * 24, 8);
                memcpy(&size, head + 24 + i * 24, 8);
                memcpy(&name, head + 32 + i * 24, 4);
                if (name >= namesSize || namesSize - name < sizeof("main.npdm") ||
                    memcmp(head + names + name, "main.npdm", sizeof("main.npdm")) != 0)
                    continue;
                if (size >= 0x80 && size <= sizeof(npdm) &&
                    R_SUCCEEDED(fsFileRead(&file, (s64)(names + namesSize + offset), npdm, size,
                                           FsReadOption_None, &read)) && read == size)
                    npdmSize = size;
                break;
            }
        }
    }
    fsFileClose(&file);
    fsFsClose(&sd);
    if (!npdmSize || memcmp(npdm, "META", 4) != 0)
        return false;

    u32 aci, aciSize, caps, capsSize;
    memcpy(&aci, npdm + 0x70, 4);
    memcpy(&aciSize, npdm + 0x74, 4);
    if (aciSize < 0x40 || (u64)aci + aciSize > npdmSize || memcmp(npdm + aci, "ACI0", 4) != 0)
        return false;
    u64 programMin, programMax;   // the program IDs it is for
    memcpy(&programMin, npdm + aci + 0x08, 8);
    memcpy(&programMax, npdm + aci + 0x10, 8);
    memcpy(&caps, npdm + aci + 0x30, 4);
    memcpy(&capsSize, npdm + aci + 0x34, 4);
    if (programId < programMin || programId > programMax || (u64)caps + capsSize > aciSize)
        return false;

    // Each capability is a word; its type is how many low bits are set. Syscalls (4): 24 of them
    // from bit 5, for the group in the top 3 bits.
    u64 hints[3] = {0};
    for (u32 at = 0; at + 4 <= capsSize; at += 4) {
        u32 word;
        memcpy(&word, npdm + aci + caps + at, 4);
        if ((word & 0x1F) != 0xF)
            continue;
        for (u32 bit = 0; bit < 24; bit++) {
            const u32 id = (word >> 29) * 24 + bit;
            if ((word >> (5 + bit)) & 1)
                hints[id / 64] |= UINT64_C(1) << (id % 64);
        }
    }
    // (svcSetHeapSize, svcSendSyncRequest: this process has used both, so a policy without them
    // was not read right)
    if (!(hints[0] & (UINT64_C(1) << 0x01)) || !(hints[0] & (UINT64_C(1) << 0x21)))
        return false;
    memcpy(g_syscallHints, hints, sizeof(g_syscallHints));
    return true;
}

static int loaderMain(void) {
    g_loaderStartTick = armGetSystemTick();
    // Under migration's policy the main thread, which runs the overlays, starts at 58 (0x3A);
    // under bsdsocket's (a multi-core plugin) at that policy's main priority. Keep 0x3A either way,
    // so the overlay's order against HEN's and Tesla's 0x2C threads stays exactly as it is.
    s32 startPriority = 0;
    if (R_SUCCEEDED(svcGetThreadPriority(&startPriority, CUR_THREAD_HANDLE)) && startPriority != 0x3A) {
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3A);
    }

    if (!g_heap_base) {
        return 1;
    }

    Handle ready = INVALID_HANDLE;
    Handle control_session = INVALID_HANDLE;
    Result rc = pluginRuntimeInitializeWithService(&ready, &control_session);
    if (R_FAILED(rc)) {
        return rc;
    }

    // Publish the service (see g_pluginService: stop and restart end the process at once)
    if (control_session != INVALID_HANDLE) {
        rc = pluginServiceStart(&g_pluginService, control_session, pluginServiceHandler, NULL);
        if (R_SUCCEEDED(rc)) {
            g_pluginServiceStarted = true;
        }
    }

    rc = fsInitialize();
    if (R_FAILED(rc)) {
        pluginRuntimeExit();
        return rc;
    }

#ifdef OVLL_LOGGING
    // Boot log: truncate any previous boot's log, then append.
    if (R_SUCCEEDED(fsOpenSdCardFileSystem(&g_logFs))) {
        g_logFsOpen = true;
        fsFsDeleteFile(&g_logFs, LoaderLogPath);
    }
#endif
    ovlLog("nx-ovlloader " VERSION " start");
    const bool policyRead = readPolicySyscalls();
    ovlLog("system calls %s: %016llX %016llX %016llX", policyRead ? "read" : "not read, migration's",
           (unsigned long long)g_syscallHints[0], (unsigned long long)g_syscallHints[1],
           (unsigned long long)g_syscallHints[2]);
    (void)policyRead;
    // The overlays run on this thread: on the system's cores (6 and 7) where the policy allows them,
    // never the game's. (Migration's allows no real core: left where it is.)
    if ((g_syscallHints[0] >> 0x0F) & 1) {
        pluginLeaveGameCores();
    }
    {
        u64 coreMask = 0, programId = 0;
        s32 nowPriority = 0;
        svcGetInfo(&coreMask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
        svcGetInfo(&programId, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
        svcGetThreadPriority(&nowPriority, CUR_THREAD_HANDLE);
        ovlLog("policy %016llX: core mask 0x%llX, main priority %d (started at %d)",
               (unsigned long long)programId, (unsigned long long)coreMask, (int)nowPriority, (int)startPriority);
    }

    rc = ldrRoInitialize();
    ovlLog("ldrRo init: rc=%08X", (unsigned)rc);
    if (R_FAILED(rc)) {
    #ifdef OVLL_LOGGING
        if (g_logFsOpen) {
            fsFsClose(&g_logFs);
            g_logFsOpen = false;
        }
    #endif
        fsExit();
        pluginRuntimeExit();
        return rc;
    }

    // Do not hold up the bootstrap: RO connects to HEN after the plugins
    // report ready, so the HEN session below is polled for after this.
    svcSignalEvent(ready);
    ovlLog("ready signaled");

    // RO serves HEN's control session only after the bootstrap hands it over
    // (after every plugin is ready), so wait for the homebrew session here.
    Service hen = {0};
    HenStatus status = {0};
    u32 henAttempts = 0;
    Result firstHenRc = 0;
    for (;;) {
        rc = getHomebrewSession(&hen);
        if (R_SUCCEEDED(rc)) {
            rc = henGetStatus(&hen, &status);
            if (R_SUCCEEDED(rc)) {
                break;
            }
            serviceClose(&hen);
        }
        if (henAttempts == 0)
            firstHenRc = rc;
        henAttempts++;
        svcSleepThread(HenPollSleepNs);
    }
    ovlLog("hen session: attempts=%u firstRc=%08X proto=%u", henAttempts, (unsigned)firstHenRc, (unsigned)status.protocol_version);

    rc = retireOldLoader(&hen) ? 0 : runOverlays(&hen);
    ovlLog("exit: rc=%08X", (unsigned)rc);
    serviceClose(&hen);
    if (g_pluginServiceStarted) {
        pluginServiceStop(&g_pluginService);
        g_pluginServiceStarted = false;
    }
    ldrRoExit();
#ifdef OVLL_LOGGING
    if (g_logFsOpen) {
        fsFsClose(&g_logFs);
        g_logFsOpen = false;
    }
#endif
    fsExit();
    pluginRuntimeExit();
    return R_FAILED(rc) ? 1 : 0;
}

// A multi-core plugin's main thread has an 8 KiB stack (bsdsocket's). The loader moves to its own
// and stays on this thread (not kaiHEN's pluginRunWithStack, which makes another): the overlays run
// on it, and are given it as their main thread.
static u8 g_loaderStack[0x10000] __attribute__((aligned(16)));

int main(void) {
    return ovllRunOnStack(loaderMain, g_loaderStack + sizeof(g_loaderStack));
}
