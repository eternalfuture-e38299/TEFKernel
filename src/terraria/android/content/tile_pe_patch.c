/*******************************************************************************
 * tefkernel - automatic PE tile count patching
 *
 * TileID.Count is compiled into instruction immediates. This module discovers
 * all IL2CPP methods at runtime, limits scanning to Tile-related methods, and
 * rewrites validated Count boundary checks. No build-specific RVA table is
 * required.
 ******************************************************************************/

#include "internal/terraria/android/content/tile_pe_patch.h"

#include "internal/log.h"
#include "patchlib/il2cpp_api.h"
#include "patchlib/method.h"
#include "xdl.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define MAX_METHOD_SCAN_BYTES (1024u * 1024u)

typedef struct {
    uintptr_t start;
    uintptr_t end;
    const char *class_name;
    const char *method_name;
} method_range_t;

typedef size_t (*image_class_count_t)(const void *image);
typedef const void *(*image_class_t)(const void *image, size_t index);

static int g_applied_total;
static bool g_initialized;
static void *g_il2cpp_handle;

static bool is_tile_related_method(const char *namespace_name,
                                   const char *class_name,
                                   const char *method_name) {
    if (method_name && strstr(method_name, "Tile")) {
        return true;
    }
    if (class_name && strstr(class_name, "Tile")) {
        return true;
    }
    if (class_name && strcmp(class_name, "WorldGen") == 0 && method_name &&
        (strcmp(method_name, "PlaceObject") == 0 ||
         strcmp(method_name, "ScoreRoom") == 0)) {
        return true;
    }
    (void)namespace_name;
    return false;
}

static bool write_executable(uintptr_t address, const void *value,
                             size_t size) {
    const size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
    if (!page_size || !address || !value || !size) {
        return false;
    }

    const uintptr_t page_start =
            address & ~(uintptr_t)(page_size - 1);
    const uintptr_t page_end =
            (address + size + page_size - 1) &
            ~(uintptr_t)(page_size - 1);
    const size_t protection_size =
            (size_t)(page_end - page_start);

    if (mprotect((void *)page_start, protection_size,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return false;
    }

    memcpy((void *)address, value, size);
    __builtin___clear_cache((char *)address, (char *)(address + size));

    if (mprotect((void *)page_start, protection_size,
                 PROT_READ | PROT_EXEC) != 0) {
        return false;
    }
    return true;
}

static bool arm64_is_cmp_immediate(uint32_t instruction,
                                   unsigned *immediate) {
    if ((instruction & 0x7f80001fu) != 0x7100001fu) {
        return false;
    }
    if (immediate) {
        *immediate = (instruction >> 10) & 0xfff;
    }
    return true;
}

static bool arm64_is_conditional_branch(uint32_t instruction) {
    return (instruction & 0xff000010u) == 0x54000000u;
}

static bool is_count_bound_condition(unsigned condition,
                                     bool count_minus_one) {
    if (count_minus_one) {
        return condition == 0x8 || /* HI */
               condition == 0x9 || /* LS */
               condition == 0xc || /* GT */
               condition == 0xd;   /* LE */
    }
    return condition == 0x2 || /* HS */
           condition == 0x3 || /* LO */
           condition == 0xb || /* LT */
           condition == 0xc || /* GE */
           condition == 0xd;   /* LE */
}

static int patch_arm64_range(uintptr_t start, uintptr_t end,
                             int old_count, int new_count) {
    if (new_count <= 0 || new_count > 0xfff) {
        return 0;
    }

    int patched = 0;
    for (uintptr_t address = start; address + sizeof(uint32_t) <= end;
         address += 4) {
        uint32_t instruction = 0;
        memcpy(&instruction, (const void *)address,
               sizeof(instruction));

        unsigned immediate = 0;
        if (!arm64_is_cmp_immediate(instruction, &immediate)) {
            continue;
        }

        int replacement_value = 0;
        if ((int)immediate == old_count) {
            replacement_value = new_count;
        } else if ((int)immediate == old_count - 1) {
            replacement_value = new_count - 1;
        } else {
            continue;
        }

        bool has_conditional_branch = false;
        const bool checking_count_minus_one =
                (int)immediate == old_count - 1;
        for (uintptr_t next = address + 4;
             next <= address + 12 && next + 4 <= end;
             next += 4) {
            uint32_t branch = 0;
            memcpy(&branch, (const void *)next, sizeof(branch));
            if (arm64_is_conditional_branch(branch) &&
                is_count_bound_condition(
                        branch & 0xfu,
                        checking_count_minus_one)) {
                has_conditional_branch = true;
                break;
            }
        }
        if (!has_conditional_branch) {
            continue;
        }

        const uint32_t replacement =
                (instruction & ~(0xfffu << 10)) |
                ((uint32_t)replacement_value << 10);
        if (write_executable(address, &replacement,
                             sizeof(replacement))) {
            patched++;
            TEKLOG_INFO(
                    "tile PE: ARM64 compare patched at 0x%zx, %u -> %d",
                    (size_t)(address - start), immediate,
                    replacement_value);
        }
    }
    return patched;
}

static int compare_method_ranges(const void *left, const void *right) {
    const method_range_t *a = (const method_range_t *)left;
    const method_range_t *b = (const method_range_t *)right;
    if (a->start < b->start) return -1;
    if (a->start > b->start) return 1;
    return 0;
}


static int compare_uptr(const void *left, const void *right) {
    const uintptr_t a = *(const uintptr_t *) left;
    const uintptr_t b = *(const uintptr_t *) right;
    return (a > b) - (a < b);
}

typedef bool (*method_filter_t)(const char *, const char *, const char *);

static method_range_t *collect_methods(
        void *il2cpp_handle, method_filter_t filter, size_t *out_count) {
    image_class_count_t image_class_count =
            (image_class_count_t)xdl_sym(
                    il2cpp_handle,
                    "il2cpp_image_get_class_count", NULL);
    image_class_t image_class =
            (image_class_t)xdl_sym(
                    il2cpp_handle,
                    "il2cpp_image_get_class", NULL);
    if (!image_class_count || !image_class) {
        return NULL;
    }

    size_t assembly_count = 0;
    void **assemblies = il2cpp_domain_get_assemblies(
            il2cpp_domain_get(), &assembly_count);
    if (!assemblies) {
        return NULL;
    }

    size_t capacity = 1024;
    size_t count = 0;
    method_range_t *ranges =
            malloc(capacity * sizeof(method_range_t));
    if (!ranges) {
        return NULL;
    }

    size_t all_capacity = 4096;
    size_t all_count = 0;
    uintptr_t *all_starts =
            malloc(all_capacity * sizeof(uintptr_t));
    if (!all_starts) {
        free(ranges);
        return NULL;
    }

    for (size_t assembly_index = 0;
         assembly_index < assembly_count;
         ++assembly_index) {
        const void *image = il2cpp_assembly_get_image(
                assemblies[assembly_index]);
        if (!image) {
            continue;
        }

        const size_t class_count = image_class_count(image);
        for (size_t class_index = 0;
             class_index < class_count;
             ++class_index) {
            void *klass =
                    (void *)image_class(image, class_index);
            if (!klass) {
                continue;
            }

            const char *namespace_name =
                    il2cpp_class_get_namespace(klass);
            const char *class_name =
                    il2cpp_class_get_name(klass);
            void *iterator = NULL;
            void *method = NULL;

            while ((method = il2cpp_class_get_methods(
                            klass, &iterator)) != NULL) {
                const char *method_name =
                        il2cpp_method_get_name(method);
                void *entry =
                        patchlib_method_get_pointer(method);
                if (!entry) {
                    continue;
                }

                const uintptr_t normalized =
                        (uintptr_t)entry;
                Dl_info image_info = {0};
                if (!dladdr((const void *)normalized,
                            &image_info) ||
                    !image_info.dli_fname ||
                    !strstr(image_info.dli_fname,
                            "libil2cpp.so")) {
                    continue;
                }

                /* 记录所有方法的起点，后面用它把扫描范围裁到真实方法边界，
                 * 避免按“下一个匹配方法”计算 end 时扫进无关代码。 */
                if (all_count == all_capacity) {
                    all_capacity *= 2;
                    uintptr_t *grown = realloc(
                            all_starts,
                            all_capacity * sizeof(uintptr_t));
                    if (!grown) {
                        free(all_starts);
                        free(ranges);
                        return NULL;
                    }
                    all_starts = grown;
                }
                all_starts[all_count++] = normalized;

                if (!filter(namespace_name, class_name, method_name)) {
                    continue;
                }

                if (count == capacity) {
                    capacity *= 2;
                    method_range_t *grown = realloc(
                            ranges,
                            capacity * sizeof(method_range_t));
                    if (!grown) {
                        free(all_starts);
                        free(ranges);
                        return NULL;
                    }
                    ranges = grown;
                }

                ranges[count++] = (method_range_t){
                    .start = normalized,
                    .end = 0,
                    .class_name = class_name,
                    .method_name = method_name
                };
            }
        }
    }

    qsort(ranges, count, sizeof(method_range_t),
          compare_method_ranges);

    size_t unique = 0;
    for (size_t i = 0; i < count; ++i) {
        if (unique == 0 ||
            ranges[i].start != ranges[unique - 1].start) {
            ranges[unique++] = ranges[i];
        }
    }

    qsort(all_starts, all_count, sizeof(uintptr_t), compare_uptr);
    size_t all_unique = 0;
    for (size_t i = 0; i < all_count; ++i) {
        if (all_unique == 0 ||
            all_starts[i] != all_starts[all_unique - 1]) {
            all_starts[all_unique++] = all_starts[i];
        }
    }

    for (size_t i = 0; i < unique; ++i) {
        const uintptr_t start = ranges[i].start;
        uintptr_t next = start + MAX_METHOD_SCAN_BYTES;

        /* 二分找到真正紧邻的下一个方法起点 */
        size_t lo = 0, hi = all_unique;
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (all_starts[mid] <= start) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        if (lo < all_unique && all_starts[lo] < next) {
            next = all_starts[lo];
        }
        ranges[i].end = next;
    }

    free(all_starts);
    *out_count = unique;
    return ranges;
}

bool terraria_tile_pe_patch_init(void) {
    g_il2cpp_handle = xdl_open("libil2cpp.so", XDL_DEFAULT);
    if (!g_il2cpp_handle) {
        TEKLOG_WARN("tile PE: libil2cpp.so not found");
        return false;
    }
    g_initialized = true;
    TEKLOG_INFO("tile PE: automatic method scanner enabled");
    return true;
}

void terraria_tile_pe_patch_apply(int vanilla_count,
                                  int total_tiles) {
    if (!g_initialized || vanilla_count <= 0 ||
        total_tiles <= vanilla_count ||
        total_tiles <= g_applied_total) {
        return;
    }

    if (g_applied_total < vanilla_count) {
        g_applied_total = vanilla_count;
    }

    if (!g_il2cpp_handle) {
        g_il2cpp_handle = xdl_open("libil2cpp.so", XDL_DEFAULT);
    }
    if (!g_il2cpp_handle) {
        TEKLOG_WARN("tile PE: libil2cpp disappeared during scan");
        return;
    }

    size_t method_count = 0;
    method_range_t *methods =
            collect_methods(g_il2cpp_handle, is_tile_related_method, &method_count);

    if (!methods) {
        TEKLOG_WARN("tile PE: failed to enumerate IL2CPP methods");
        return;
    }

    int patched = 0;
    for (size_t i = 0; i < method_count; ++i) {
        method_range_t *method = &methods[i];
        if (method->end <= method->start) {
            continue;
        }

        const int method_patched = patch_arm64_range(
                method->start, method->end,
                g_applied_total, total_tiles);

        if (method_patched > 0) {
            patched += method_patched;
            TEKLOG_INFO(
                    "tile PE: patched %d check(s) in %s",
                    method_patched,
                    method->method_name
                            ? method->method_name : "?");
        }
    }

    free(methods);
    g_applied_total = total_tiles;
    TEKLOG_INFO(
            "tile PE: automatic scan complete, %zu methods, "
            "%d check(s), upper bound %d",
            method_count, patched, total_tiles);
}

static bool is_town_candidate_method(const char *ns, const char *klass,
                                     const char *method) {
    return ns && klass && method && strcmp(ns, "Terraria") == 0 &&
           strcmp(klass, "WorldGen") == 0 &&
           strcmp(method, "IsThereASpawnablePrioritizedTownNPC") == 0;
}

/* PE 1.4.6 把数组数据区的 0x20 偏移合进了遍历计数。
 * 只接受同寄存器的 ADD / CMP / B.NE，以及方法内的回跳。 */
static uintptr_t find_town_candidate_bound(const method_range_t *method, unsigned bound) {
    uintptr_t match = 0;
    for (uintptr_t pc = method->start + 4; pc + 8 <= method->end; pc += 4) {
        uint32_t code[3];
        memcpy(code, (const void *)(pc - 4), sizeof(code));
        const unsigned reg = (code[1] >> 5) & 31u;
        if (reg == 31 || code[0] != (0x91000400u | (reg << 5) | reg) ||
            code[1] != (0xf100001fu | (bound << 10) | (reg << 5)) ||
            (code[2] & 0xff00001fu) != 0x54000001u)
            continue;
        const unsigned branch = (code[2] >> 5) & 0x7ffffu;
        if (!(branch & 0x40000u) || branch >= 0x7fffeu ||
            (0x80000u - branch) * 4u > pc + 4 - method->start)
            continue;
        if (match)
            return 0;
        match = pc;
    }
    return match;
}

bool terraria_town_pe_patch_candidates(int vanilla_count, int total) {
    static uintptr_t address;
    static int applied;
    enum { ARRAY_DATA_OFFSET = 0x20 };
    if (total <= vanilla_count || vanilla_count <= 0 || total > 0xfff - ARRAY_DATA_OFFSET)
        return false;
    if (applied == total)
        return true;

    if (!address) {
        if (!g_il2cpp_handle)
            g_il2cpp_handle = xdl_open("libil2cpp.so", XDL_DEFAULT);
        if (!g_il2cpp_handle)
            return false;

        size_t count = 0;
        method_range_t *methods = collect_methods(g_il2cpp_handle, is_town_candidate_method, &count);
        if (methods && count == 1)
            address = find_town_candidate_bound(&methods[0], (unsigned)vanilla_count + ARRAY_DATA_OFFSET);
        free(methods);
        if (!address) {
            TEKLOG_WARN("城镇 NPC：找不到唯一的 PE 候选循环边界");
            return false;
        }
        applied = vanilla_count;
    }

    uint32_t compare;
    memcpy(&compare, (const void *)address, sizeof(compare));
    if (((compare >> 10) & 0xfff) != (unsigned)applied + ARRAY_DATA_OFFSET)
        return false;
    compare = (compare & ~(0xfffu << 10)) | (((uint32_t)total + ARRAY_DATA_OFFSET) << 10);
    if (!write_executable(address, &compare, sizeof(compare)))
        return false;
    applied = total;
    TEKLOG_INFO("城镇 NPC：PE 原版候选循环扩到 %d", total);
    return true;
}
