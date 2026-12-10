#pragma once

#include "patchlib/struct/string.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* Kernel callers own the result and release it with free(). */
static inline char *tef_native_string_copy(patch_handle_t handle) {
    char *text = patchlib_string_cstr(handle);
#ifdef _WIN32
    if (!text) return NULL;
    const size_t bytes = strlen(text) + 1;
    char *copy = malloc(bytes);
    if (copy) memcpy(copy, text, bytes);
    /* The desktop loader obtains text from Marshal.AllocHGlobal. */
    LocalFree(text);
    return copy;
#else
    return text;
#endif
}
