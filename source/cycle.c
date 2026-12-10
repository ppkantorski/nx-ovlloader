/********************************************************************************
 * File: cycle.c
 * Author: ppkantorski
 * Description:
 *   One loader cycle: unload the last NRO, pick the next (the menu, or the one an NRO
 *   asked for), map it, build its configuration and enter it.
 *
 *   Adapted from nx-hbloader/source/main.c loadNro at
 *   82b95122c5ae8dc059bf23893ba7623c72c86773.
 *
 *   For the latest updates and contributions, visit the project's GitHub repository.
 *   (GitHub Repository: https://github.com/ppkantorski/nx-ovlloader)
 *
 *   Note: Please be aware that this notice cannot be altered or removed. It is a part
 *   of the project's documentation and must remain intact.
 *
 *  Licensed under ISC (see LICENSE.md)
 *  Copyright (c) 2017-2018 nx-hbloader Authors
 *  Copyright (c) 2026 ppkantorski
 ********************************************************************************/

#include "cycle.h"

#include <stddef.h>

/* The same file name as the menu's (the path's last component). */
static int is_menu_path(const char *path, const char *menu) {
    const char *a = path, *b = menu;
    for (const char *p = path; *p; ++p) if (*p == '/') a = p + 1;
    for (const char *p = menu; *p; ++p) if (*p == '/') b = p + 1;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int copy_string(char *destination, size_t capacity, const char *source) {
    if (!destination || !capacity || !source)
        return -1;
    size_t i = 0;
    while (i + 1 < capacity && source[i]) {
        destination[i] = source[i];
        ++i;
    }
    if (source[i])
        return -1;
    destination[i] = 0;
    return 0;
}

int hbloaderSwitch2Select(HbloaderCycle *cycle, const char *path, const char *argv) {
    if (!cycle || !path || !path[0] || !argv)
        return -1;
    char candidate_path[HBLOADER_NEXT_PATH_BYTES] = {0};
    char candidate_argv[HBLOADER_ARGV_BYTES] = {0};
    if (copy_string(candidate_path, sizeof candidate_path, path) ||
        copy_string(candidate_argv, sizeof candidate_argv, argv))
        return -1;
    for (size_t i = 0; i < sizeof cycle->next_path; ++i)
        cycle->next_path[i] = candidate_path[i];
    for (size_t i = 0; i < sizeof cycle->next_argv; ++i)
        cycle->next_argv[i] = candidate_argv[i];
    return 0;
}

HbloaderCycleResult hbloaderSwitch2Step(HbloaderCycle *cycle,
                                        const HbloaderCyclePlatform *platform,
                                        const char *default_menu_path) {
    if (!cycle || !platform || !platform->map_image || !platform->unload_image ||
        !platform->prepare_config || !platform->enter || !default_menu_path ||
        !default_menu_path[0])
        return (HbloaderCycleResult){HBLOADER_CYCLE_INVALID, 0};

    if (cycle->has_mapping) {
        uint32_t result = platform->unload_image(platform->context, &cycle->mapped);
        if (result)
            return (HbloaderCycleResult){HBLOADER_CYCLE_UNLOAD, result};
        cycle->mapped = (HbloaderMappedImage){0};
        cycle->has_mapping = 0;
    }

    /* No next overlay asked for: the menu. After another overlay, with the arguments that
     * overlay was launched with, as nx-ovlloader on Switch 1 (it clears only the path
     * before entry): an overlay that ends on its own (B on its first page) reopens the menu
     * with the --skipCombo its launch carried, shown where it was left. After the menu
     * itself (it ends at every close here), a plain hidden start. */
    if (!cycle->next_path[0] &&
        hbloaderSwitch2Select(cycle, default_menu_path,
                              (cycle->ran_other && cycle->next_argv[0]) ? cycle->next_argv
                                                                        : default_menu_path))
        return (HbloaderCycleResult){HBLOADER_CYCLE_INVALID, 0};
    cycle->ran_other = !is_menu_path(cycle->next_path, default_menu_path);

    for (size_t i = 0; i < sizeof cycle->argv; ++i)
        cycle->argv[i] = cycle->next_argv[i];

    HbloaderMappedImage mapped = {0};
    uint32_t result = platform->map_image(platform->context, cycle->next_path, &mapped);
    if (result)
        return (HbloaderCycleResult){HBLOADER_CYCLE_MAP, result};
    if (!mapped.entry || !mapped.owner)
        return (HbloaderCycleResult){HBLOADER_CYCLE_MAP, 0};
    cycle->mapped = mapped;
    cycle->has_mapping = 1;

    /* Upstream clears this before entry so a returning app reloads hbmenu.
     * A running NRO may fill next_path/next_argv through ConfigEntry 2. */
    cycle->next_path[0] = 0;

    HbloaderConfigInput input = {0};
    result = platform->prepare_config(platform->context, &input);
    if (result)
        return (HbloaderCycleResult){HBLOADER_CYCLE_CONFIG, result};
    input.argv = cycle->argv;
    input.next_path = cycle->next_path;
    input.next_argv = cycle->next_argv;
    input.last_result = cycle->last_result;
    HbloaderConfigEntry entries[HBLOADER_CONFIG_ENTRY_COUNT] = {0};
    if (hbloaderSwitch2BuildConfig(&input, entries))
        return (HbloaderCycleResult){HBLOADER_CYCLE_CONFIG, 0};

    uint32_t app_result = 0;
    result = platform->enter(platform->context, mapped.entry, entries, UINT64_MAX, &app_result);
    if (result)
        return (HbloaderCycleResult){HBLOADER_CYCLE_ENTRY, result};
    cycle->last_result = app_result;
    return (HbloaderCycleResult){HBLOADER_CYCLE_OK, app_result};
}
