#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void* dlopen(const char* filename, int flags) {
    static void* (*real_dlopen)(const char*, int) = NULL;
    if (!real_dlopen) {
        real_dlopen = (void* (*)(const char*, int))dlsym(RTLD_NEXT, "dlopen");
    }
    if (filename && strstr(filename, "discord_asset_cache/openh264/libopenh264") != NULL) {
        const char* home = getenv("HOME");
        if (home) {
            char shim_path[1024];
            int n = snprintf(shim_path, sizeof(shim_path),
                             "%s/.local/share/discord-openh264-shim/libopenh264-shim.so", home);
            if (n > 0 && (size_t)n < sizeof(shim_path)) {
                return real_dlopen(shim_path, flags);
            }
        }
    }
    return real_dlopen(filename, flags);
}
