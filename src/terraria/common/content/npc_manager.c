/*******************************************************************************
 * tefkernel - npc_manager
 * Copyright (C) 2026 eternalfuture-e38299
 *
 * 自定义 NPC：注册 / ID 分配 / 贴图 / SetDefaults / AI 分发 / 生成。
 * 结构与 projectile_manager 同构。
 *******************************************************************************/

#include "internal/terraria/content/npc_manager.h"
#include "internal/terraria/content/npc_town.h"
#include "internal/log.h"
#include "internal/terraria/content/item_manager.h"
#include "internal/terraria/entity.h"

#include "patchlib/field.h"
#include "patchlib/method.h"
#include "patchlib/property.h"
#include "patchlib/struct/array.h"
#include "patchlib/struct/dictionary.h"
#include "patchlib/struct/string.h"
#include "patchlib/il2cpp_api.h"
#include "terraria/asset.h"
#include "terraria/language_manager.h"
#include "terraria/texture2d.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

tefstd_vector_t g_terraria_npc_registry;

static patch_handle_t npc_class = PATCH_NULL;
static patch_handle_t f_type = PATCH_NULL;
static patch_handle_t f_net_id = PATCH_NULL;
static patch_handle_t f_active = PATCH_NULL;
static patch_handle_t f_life = PATCH_NULL;
static patch_handle_t f_life_max = PATCH_NULL;
static patch_handle_t f_damage = PATCH_NULL;
static patch_handle_t f_defense = PATCH_NULL;
static patch_handle_t f_def_life_max = PATCH_NULL;
static patch_handle_t f_def_damage = PATCH_NULL;
static patch_handle_t f_def_defense = PATCH_NULL;
static patch_handle_t f_set_frame_size = PATCH_NULL;
static patch_handle_t f_ai_style = PATCH_NULL;
static patch_handle_t f_no_smoothing_by_type = PATCH_NULL;

/* 城镇 NPC 的朝向/走帧（原版 NPC.FindFrame 的 switch 不含自定义 type，
 * 见 find_frame_postfix 的注释）。 */
static patch_handle_t f_direction = PATCH_NULL;        /* Entity.direction */
static patch_handle_t f_sprite_direction = PATCH_NULL;  /* NPC.spriteDirection */
static patch_handle_t f_npc_velocity = PATCH_NULL;      /* Entity.velocity */
static patch_handle_t f_frame = PATCH_NULL;             /* NPC.frame (Rectangle) */
static patch_handle_t f_frame_counter = PATCH_NULL;    /* NPC.frameCounter (double) */
static patch_handle_t f_extra_frames_count = PATCH_NULL; /* NPCID.Sets.ExtraFramesCount */
static patch_handle_t f_npc_ai = PATCH_NULL;            /* NPC.ai (float[]) */
static patch_handle_t m_can_talk = PATCH_NULL;           /* NPC.get_CanTalk */
static patch_handle_t f_attack_frame_count = PATCH_NULL; /* NPCID.Sets.AttackFrameCount */
static patch_handle_t f_attack_time = PATCH_NULL;        /* NPCID.Sets.AttackTime */
static patch_hook_id_t h_find_frame = PATCH_HOOK_INVALID_ID;
static bool g_frame_fields_resolved = false;
static bool g_find_frame_tried = false;

/* NPC.type 字段偏移（dump.cs 确认实际偏移为 0x164），初始化时尝试通过 IL2CPP API 动态获取 */
static int g_npc_type_offset = 0x164;

static inline int get_npc_type(void *instance) {
    if (!instance) return -1;
#if defined(__ANDROID__)
    /* Android 的 patch_handle_t 就是对象指针，可以直接按偏移读 */
    if (g_npc_type_offset >= 0) {
        return *(const int *)((const char *)instance + g_npc_type_offset);
    }
#endif
    /* 桌面端 patch_handle_t 是 GCHandle，必须先解引用成对象再读字段；
     * 直接算偏移会读到 GCHandle 结构里，fault addr 落在很小的地址上。 */
    int type = -1;
    if (patchlib_is_valid(f_type)) {
        patchlib_field_get_value(f_type, instance, &type);
    }
    return type;
}

static patch_handle_t npc_id_count = PATCH_NULL;       /* NPCID.Count (short) */
static patch_handle_t f_texture_npc = PATCH_NULL;      /* TextureAssets.Npc */
static patch_handle_t f_npc_frame_count = PATCH_NULL;  /* Main.npcFrameCount */
static patch_hook_id_t h_set_defaults = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_town_room_reset = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_player_update = PATCH_HOOK_INVALID_ID;
static patch_handle_t f_player_no_aggro = PATCH_NULL;
static patch_hook_id_t h_npc_loot = PATCH_HOOK_INVALID_ID;
static patch_handle_t f_has_room = PATCH_NULL;  /* TownRoomManager._hasRoom */
static patch_hook_id_t h_ai = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_spawn_an_npc = PATCH_HOOK_INVALID_ID;
static patch_handle_t f_spawn_day_time = PATCH_NULL;
static patch_handle_t f_spawn_surface = PATCH_NULL;
static patch_handle_t f_spawn_underground = PATCH_NULL;
static patch_handle_t f_spawn_cavern = PATCH_NULL;
static patch_handle_t f_spawn_ocean = PATCH_NULL;
static patch_handle_t f_main_players = PATCH_NULL;
static patch_handle_t f_main_rand = PATCH_NULL;
#if defined(__ANDROID__)
static patch_hook_id_t h_lang_get_npc_name = PATCH_HOOK_INVALID_ID;
#endif
static bool g_ids_assigned = false;

/* 原版 NPCID.Count（697）。桌面端之后会把 NPCID.Count 抬高用于绘制，
 * 所以内核内部一律用这个缓存值做 base，避免 nid 计算被改掉。 */
static int g_npc_base = 697;

/* NPC.boss / NPCID.Sets.BossHeadTextures：boss=true 的自定义 NPC 在
 * 小地图/大地图上会画一个 Boss 头像（BossHeadTextures 默认 -1 = 不画）。 */
static patch_handle_t f_npc_boss = PATCH_NULL;
static patch_handle_t f_boss_head_textures = PATCH_NULL;
static patch_handle_t f_npc_head_boss = PATCH_NULL;

#if defined(__ANDROID__)
/* Android: NPCID.Count 是 const 697，Main.DrawNPCs 的 type < NPCID.Count
 * 会把自定义 NPC 跳过。这里在 DrawNPCs 后置里手动补画。 */
static patch_handle_t m_draw_direct = PATCH_NULL;
static patch_handle_t f_main_sprite_batch = PATCH_NULL;
static patch_handle_t f_main_screen_pos = PATCH_NULL;
static patch_handle_t m_screen_pos_get = PATCH_NULL;
static patch_handle_t f_main_npc_arr = PATCH_NULL;
static patch_handle_t f_npc_hide = PATCH_NULL;
static patch_handle_t f_npc_behind_tiles = PATCH_NULL;
static patch_hook_id_t h_draw_npcs = PATCH_HOOK_INVALID_ID;

static void draw_npcs_postfix(patch_handle_t this, void **args, void *result,
                              const patch_method_signature_t *sig_info) {
    (void) result;
    (void) sig_info;
    if (!this || !args || !args[0] || !patchlib_is_valid(m_draw_direct))
        return;

    if (!patchlib_is_valid(f_main_sprite_batch) ||
        !patchlib_is_valid(m_screen_pos_get) ||
        !patchlib_is_valid(f_main_npc_arr) ||
        !patchlib_is_valid(f_npc_hide) ||
        !patchlib_is_valid(f_npc_behind_tiles) ||
        !patchlib_is_valid(f_active) ||
        !patchlib_is_valid(f_type))
        return;

    const bool behind = *(bool *) args[0];
    patch_handle_t sb = PATCH_NULL;
    /* Main.spriteBatch / screenPosition 是静态字段，instance 必须传 NULL */
    patchlib_field_get_value(f_main_sprite_batch, NULL, &sb);
    if (!patchlib_is_valid(sb)) return;

    float screen_pos[2] = {0.0f, 0.0f};
    patchlib_method_invoke_args(m_screen_pos_get, NULL, screen_pos, NULL);

    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_main_npc_arr, NULL, &arr);
    if (!patchlib_is_valid(arr)) return;

    const size_t n = patchlib_array_length(arr);
    const size_t custom = tefstd_vector_size(&g_terraria_npc_registry);
    for (size_t i = 0; i < n; ++i) {
        patch_handle_t npc = PATCH_NULL;
        if (!patchlib_array_at(arr, i, &npc) || !npc) continue;
        bool active = false, hide = false, npc_behind = false;
        int type = 0;
        patchlib_field_get_value(f_active, npc, &active);
        patchlib_field_get_value(f_npc_hide, npc, &hide);
        patchlib_field_get_value(f_npc_behind_tiles, npc, &npc_behind);
        patchlib_field_get_value(f_type, npc, &type);
        const int nid = type - g_npc_base;
        if (active && !hide && type > 0 && nid >= 0 && nid < (int) custom &&
            npc_behind == behind) {
            void *dargs[4] = {&sb, &npc, (void *) &behind, screen_pos};
            patchlib_method_invoke_args(m_draw_direct, this, NULL, dargs);
        }
        patchlib_free(npc);
    }
    patchlib_free(arr);
}
#endif

/* ------------------------------------------------------------------ */
/* 注册表                                                              */
/* ------------------------------------------------------------------ */

static int compare_npc(const void *a, const void *b) {
    const terraria_npc_handle_t *pa = *(const terraria_npc_handle_t **) a;
    const terraria_npc_handle_t *pb = *(const terraria_npc_handle_t **) b;

    int cmp = strcmp(pa->parent_modloader_id, pb->parent_modloader_id);
    if (cmp != 0) return cmp;
    cmp = strcmp(pa->parent_id, pb->parent_id);
    if (cmp != 0) return cmp;
    return strcmp(pa->internal_name, pb->internal_name);
}

bool terraria_npc_manager_register_npc(terraria_npc_handle_t *npc_handle) {
    if (!npc_handle || !npc_handle->parent_modloader_id ||
        !npc_handle->parent_id || !npc_handle->internal_name)
        return false;

    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_npc_handle_t **existing =
                tefstd_vector_at(&g_terraria_npc_registry, i);
        if (!existing || !*existing)
            continue;
        if (strcmp((*existing)->parent_modloader_id,
                   npc_handle->parent_modloader_id) == 0 &&
            strcmp((*existing)->parent_id, npc_handle->parent_id) == 0 &&
            strcmp((*existing)->internal_name, npc_handle->internal_name) == 0) {
            TEKLOG_ERROR("duplicate npc registration rejected: %s.%s",
                         npc_handle->parent_id, npc_handle->internal_name);
            return false;
        }
    }

    if (g_ids_assigned)
        TEKLOG_WARN("npc registered after IDs assigned: %s.%s",
                    npc_handle->parent_id, npc_handle->internal_name);

    return tefstd_vector_push_back(&g_terraria_npc_registry, &npc_handle);
}

bool terraria_npc_manager_unregister_npc_by_id(const int runtime_id) {
    if (runtime_id < 0)
        return false;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_npc_handle_t **pp =
                tefstd_vector_at(&g_terraria_npc_registry, i);
        if (!pp || !*pp)
            continue;
        if ((*pp)->runtime_id == runtime_id) {
            npc_town_forget(*pp);
            const bool removed =
                    tefstd_vector_erase(&g_terraria_npc_registry, i, NULL);
            if (removed)
                terraria_npc_manager_assign_ids(g_npc_base);
            return removed;
        }
    }
    return false;
}

bool terraria_npc_manager_unregister_npc(terraria_npc_handle_t *npc_handle) {
    if (!npc_handle)
        return false;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_npc_handle_t **pp =
                tefstd_vector_at(&g_terraria_npc_registry, i);
        if (!pp || *pp != npc_handle)
            continue;
        npc_town_forget(npc_handle);
        const bool removed =
                tefstd_vector_erase(&g_terraria_npc_registry, i, NULL);
        if (removed && g_ids_assigned)
            terraria_npc_manager_assign_ids(g_npc_base);
        return removed;
    }
    return false;
}

bool terraria_npc_manager_assign_ids(const int base_id) {
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (count == 0) {
        g_ids_assigned = true;
        return true;
    }
    terraria_npc_handle_t **items = g_terraria_npc_registry.data;
    qsort(items, count, sizeof(terraria_npc_handle_t *), compare_npc);
    for (size_t i = 0; i < count; ++i)
        items[i]->runtime_id = base_id + (int) i;
    g_ids_assigned = true;
    return true;
}

int terraria_npc_id_get_count(void) {
    if (g_npc_base > 0)
        return g_npc_base;
    short count = 0;
    if (patchlib_is_valid(npc_id_count)) {
        patchlib_field_get_value(npc_id_count, NULL, &count);
        if (count > 0)
            g_npc_base = count;
    }
    return count;
}

terraria_npc_handle_t *terraria_npc_manager_get_npc(const int runtime_id) {
    const int base = g_npc_base;
    const int nid = runtime_id - base;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (nid < 0 || nid >= (int) count)
        return NULL;
    terraria_npc_handle_t **pp =
            tefstd_vector_at(&g_terraria_npc_registry, (size_t) nid);
    return pp ? *pp : NULL;
}

tefstd_vector_t *terraria_npc_manager_get_npcs(void) {
    return &g_terraria_npc_registry;
}

terraria_npc_handle_t *terraria_npc_manager_find_npc(
        const char *loader, const char *mod, const char *name) {
    if (!loader || !mod || !name)
        return NULL;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_npc_handle_t **pp =
                tefstd_vector_at(&g_terraria_npc_registry, i);
        if (!pp || !*pp)
            continue;
        if (strcmp((*pp)->parent_modloader_id, loader) == 0 &&
            strcmp((*pp)->parent_id, mod) == 0 &&
            strcmp((*pp)->internal_name, name) == 0)
            return *pp;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* 数组扩容                                                            */
/* ------------------------------------------------------------------ */

/* 用原数组里出现次数最多的元素填充新槽位（NPCID.Sets 里很多集合
 * 的默认值不是 0，例如 TrailCacheLength = 10）。 */
static void fill_new_slots_with_modal(patch_handle_t old_array,
                                      patch_handle_t new_array,
                                      const size_t old_len,
                                      const size_t new_len) {
    enum { MAX_UNIQ = 64, EBUF = 64 };
    if (!patchlib_is_valid(old_array) || !patchlib_is_valid(new_array) ||
        old_len == 0 || new_len <= old_len)
        return;

    uint64_t keys[MAX_UNIQ];
    int counts[MAX_UNIQ];
    uint8_t vals[MAX_UNIQ][EBUF];
    int nu = 0;
    uint8_t buf[EBUF];

    for (size_t i = 0; i < old_len; ++i) {
        memset(buf, 0, EBUF);
        if (!patchlib_array_at(old_array, i, buf))
            continue;
        uint64_t key = 0;
        memcpy(&key, buf, sizeof(key));
        int found = -1;
        for (int j = 0; j < nu; ++j) {
            if (keys[j] == key) {
                found = j;
                break;
            }
        }
        if (found >= 0) {
            counts[found]++;
        } else if (nu < MAX_UNIQ) {
            keys[nu] = key;
            memcpy(vals[nu], buf, EBUF);
            counts[nu] = 1;
            nu++;
        }
    }
    if (nu == 0)
        return;

    int best = 0;
    for (int j = 1; j < nu; ++j)
        if (counts[j] > counts[best])
            best = j;
    for (size_t i = old_len; i < new_len; ++i)
        if (!patchlib_array_set(new_array, i, vals[best]))
            break;
}

static bool field_is_array(patch_handle_t field) {
    patch_handle_t t = patchlib_field_get_type_handle(field);
    if (!patchlib_is_valid(t))
        return false;
    const char *name = patchlib_type_get_name(t);
    bool is_array = false;
    if (name) {
        const size_t len = strlen(name);
        is_array = len >= 2 && strcmp(name + len - 2, "[]") == 0;
    }
    patchlib_free(t);
    return is_array;
}

/* 把按 NPC type 索引的静态数组扩到 new_size；只处理长度正好等于 base 的数组 */
static void resize_static_array(patch_handle_t field, const char *name,
                                const int base, const int new_size,
                                const bool modal, const int int_fill,
                                const bool fill_with_int) {
    if (!patchlib_is_valid(field)) {
        TEKLOG_WARN("npc resize: field %s not found", name ? name : "?");
        return;
    }
    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(field, NULL, &array);
    if (!patchlib_is_valid(array))
        return;

    const size_t len = patchlib_array_length(array);
    if (len + 8 < (size_t) base || len >= (size_t) new_size) {
        TEKLOG_DEBUG("npc resize: %s len=%zu != base=%d, skip",
                     name ? name : "?", len, base);
        patchlib_free(array);
        return;
    }

    patch_handle_t bigger = PATCH_NULL;
    if (fill_with_int) {
        int fill = int_fill;
        bigger = patchlib_array_resize(array, (size_t) new_size, &fill);
    } else {
        bigger = patchlib_array_resize(array, (size_t) new_size, NULL);
    }
    if (patchlib_is_valid(bigger)) {
        if (modal)
            fill_new_slots_with_modal(array, bigger, len, (size_t) new_size);
        patchlib_field_set_value(field, NULL, &bigger);
        TEKLOG_DEBUG("npc resize: %s %zu -> %d", name ? name : "?", len, new_size);
        patchlib_free(bigger);
    } else {
        TEKLOG_ERROR("npc resize: %s resize failed", name ? name : "?");
    }
    patchlib_free(array);
}

/* 处理 Sets 里的所有数组成员 */
static int resize_sets_arrays(const char *ns, const char *cls, const char *inner,
                              const int base, const int new_size,
                              const bool exclude_town_groups) {
    patch_handle_t cls_h = patchlib_type_get_type(ns, cls);
    if (!patchlib_is_valid(cls_h))
        return 0;
    patch_handle_t sets = patchlib_type_get_inner_type(cls_h, inner);
    patchlib_free(cls_h);
    if (!patchlib_is_valid(sets))
        return 0;

    tefstd_vector_t fields;
    tefstd_vector_init(&fields, sizeof(patch_handle_t));
    patchlib_type_get_fields(sets, false, &fields);
    int resized = 0;
    for (size_t i = 0; i < fields.size; ++i) {
        patch_handle_t field = *(patch_handle_t *) tefstd_vector_at(&fields, i);
        if (!patchlib_is_valid(field))
            continue;
        const char *name = patchlib_field_get_name(field);
        if (!patchlib_field_is_static(field) || patchlib_field_is_const(field) ||
            !field_is_array(field) || !name) {
            patchlib_free(field);
            continue;
        }
        if (strcmp(name, "Factory") == 0 || strcmp(name, "Count") == 0 ||
            (exclude_town_groups && strcmp(name, "TownNPCsFramingGroups") == 0)) {
            patchlib_free(field);
            continue;
        }

        patch_handle_t array = PATCH_NULL;
        patchlib_field_get_value(field, NULL, &array);
        if (!array) {
            patchlib_free(field);
            continue;
        }
        const size_t len = patchlib_array_length(array);
        if (len + 8 >= (size_t) base && len < (size_t) new_size) {
            patch_handle_t bigger =
                    patchlib_array_resize(array, (size_t) new_size, NULL);
            if (patchlib_is_valid(bigger)) {
                fill_new_slots_with_modal(array, bigger, len, (size_t) new_size);
                patchlib_field_set_value(field, NULL, &bigger);
                resized++;
                patchlib_free(bigger);
            } else {
                TEKLOG_ERROR("npc resize: %s.%s.%s failed",
                             cls, inner, name);
            }
        }
        patchlib_free(array);
        patchlib_free(field);
    }
    tefstd_vector_destroy(&fields);
    patchlib_free(sets);
    return resized;
}

/* 粗暴但有效：把某个类上所有「长度 == base 的静态数组」全部扩到 new_size。
 * 和 item_manager 的 resize_all_class_sets 一个思路，宁可多扩，不要漏扩。 */
static int resize_all_static_arrays(const char *ns, const char *cls,
                                    const int base, const int new_size,
                                    const char *const *excludes,
                                    const size_t n_excludes,
                                    const bool modal) {
    patch_handle_t cls_h = patchlib_type_get_type(ns, cls);
    if (!patchlib_is_valid(cls_h)) return 0;

    tefstd_vector_t fields;
    tefstd_vector_init(&fields, sizeof(patch_handle_t));
    patchlib_type_get_fields(cls_h, false, &fields);
    int done = 0;
    for (size_t i = 0; i < fields.size; ++i) {
        patch_handle_t f = *(patch_handle_t *) tefstd_vector_at(&fields, i);
        if (!patchlib_is_valid(f)) continue;
        const char *name = patchlib_field_get_name(f);
        bool skip = !patchlib_field_is_static(f) ||
                    patchlib_field_is_const(f) || !field_is_array(f) || !name;
        if (!skip) {
            for (size_t j = 0; j < n_excludes; ++j)
                if (excludes && excludes[j] && strcmp(name, excludes[j]) == 0)
                    skip = true;
        }
        if (skip) {
            patchlib_free(f);
            continue;
        }
        patch_handle_t arr = PATCH_NULL;
        patchlib_field_get_value(f, NULL, &arr);
        if (!arr) {
            patchlib_free(f);
            continue;
        }
        if (patchlib_array_length(arr) == (size_t) base) {
            patch_handle_t bigger =
                    patchlib_array_resize(arr, (size_t) new_size, NULL);
            if (patchlib_is_valid(bigger)) {
                if (modal) {
                    const size_t old_len = patchlib_array_length(arr);
                    fill_new_slots_with_modal(arr, bigger, old_len,
                                              (size_t) new_size);
                }
                patchlib_field_set_value(f, NULL, &bigger);
                done++;
                patchlib_free(bigger);
            } else {
                TEKLOG_ERROR("npc resize: %s.%s.%s failed", cls, name, "resize");
            }
        }
        patchlib_free(arr);
        patchlib_free(f);
    }
    tefstd_vector_destroy(&fields);
    patchlib_free(cls_h);
    return done;
}

/* Check the actual player instance before vanilla NPC collision.
 * Desktop constructor hooks currently skip ConstructorInfo callbacks, and
 * receiving SyncNPC does not pass through the server's spawn-time sweep. */
static bool player_update_prefix(patch_handle_t this, void **args,
                                const patch_method_signature_t *sig_info,
                                void *result) {
    (void) args;
    (void) result;
    (void) sig_info;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (!this || !count || !patchlib_is_valid(f_player_no_aggro)) return false;
    const size_t need = (size_t) g_npc_base + count;
    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(f_player_no_aggro, this, &array);
    if (!patchlib_is_valid(array)) return false;
    const size_t old_len = patchlib_array_length(array);
    if (old_len < need) {
        patch_handle_t bigger = patchlib_array_resize(array, need, NULL);
        if (patchlib_is_valid(bigger)) {
            patchlib_field_set_value(f_player_no_aggro, this, &bigger);
            patchlib_free(bigger);
        }
    }
    patchlib_free(array);
    return false;
}

/* 扩容某个类型上的实例数组（如 Player.npcTypeNoAggro） */
static void resize_player_arrays(const int base, const int new_size) {
    (void) base;
    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    patch_handle_t player_cls = patchlib_type_get_type("Terraria", "Player");
    if (!patchlib_is_valid(main_cls) || !patchlib_is_valid(player_cls))
        return;
    patch_handle_t f_players = patchlib_type_get_field(main_cls, "player");
    patch_handle_t f_no_aggro =
            patchlib_type_get_field(player_cls, "npcTypeNoAggro");

    if (patchlib_is_valid(f_players) && patchlib_is_valid(f_no_aggro)) {
        patch_handle_t players = PATCH_NULL;
        patchlib_field_get_value(f_players, NULL, &players);
        if (patchlib_is_valid(players)) {
            const size_t n = patchlib_array_length(players);
            int patched = 0;
            for (size_t i = 0; i < n; ++i) {
                patch_handle_t player = PATCH_NULL;
                if (!patchlib_array_at(players, i, &player) || !player)
                    continue;
                patch_handle_t arr = PATCH_NULL;
                patchlib_field_get_value(f_no_aggro, player, &arr);
                if (arr && patchlib_array_length(arr) < (size_t) new_size) {
                    patch_handle_t bigger =
                            patchlib_array_resize(arr, (size_t) new_size, NULL);
                    if (patchlib_is_valid(bigger)) {
                        patchlib_field_set_value(f_no_aggro, player, &bigger);
                        patched++;
                        patchlib_free(bigger);
                    }
                }
                if (arr) patchlib_free(arr);
                patchlib_free(player);
            }
            if (patched > 0)
                TEKLOG_DEBUG("npc resize: npcTypeNoAggro %d/%zu players", patched, n);
        }
        if (patchlib_is_valid(players)) patchlib_free(players);
    }
    if (patchlib_is_valid(f_players)) patchlib_free(f_players);
    if (patchlib_is_valid(f_no_aggro)) patchlib_free(f_no_aggro);
    patchlib_free(main_cls);
    patchlib_free(player_cls);
}

/* Lang._npcNameCache (LocalizedText[]) 按 NPCID.Count 定长。
 * 新槽位填一个自建的 LocalizedText：不要用原数组元素当 fill ——
 * array_at 拿到的是借用句柄，跨到 array_resize 里会踩坏 GC。 */
static void resize_npc_name_cache(const int base, const int new_size) {
    patch_handle_t lang_cls = patchlib_type_get_type("Terraria", "Lang");
    if (!patchlib_is_valid(lang_cls))
        return;
    patch_handle_t f = patchlib_type_get_field(lang_cls, "_npcNameCache");
    patchlib_free(lang_cls);
    if (!patchlib_is_valid(f))
        return;

    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f, NULL, &arr);
    if (!patchlib_is_valid(arr) || patchlib_array_length(arr) != (size_t) base) {
        if (patchlib_is_valid(arr)) patchlib_free(arr);
        patchlib_free(f);
        return;
    }

    TEKLOG_INFO("npc resize: Lang._npcNameCache %d -> %d...", base, new_size);
    patch_handle_t text = terraria_language_manager_create_localized_text(
            "NPCName.ModNPC", "Mod NPC");
    /* 不能给 array_resize 传引用型 fill：桌面端这条路会崩。
     * 先 NULL 扩容，再逐个 array_set（和贴图数组同一套写法）。 */
    patch_handle_t bigger =
            patchlib_array_resize(arr, (size_t) new_size, NULL);
    if (patchlib_is_valid(bigger)) {
        patchlib_field_set_value(f, NULL, &bigger);
        if (patchlib_is_valid(text)) {
            for (int i = base; i < new_size; ++i)
                patchlib_array_set(bigger, (size_t) i, &text);
        }
        TEKLOG_INFO("npc resize: Lang._npcNameCache done");
        patchlib_free(bigger);
    }
    if (patchlib_is_valid(text)) patchlib_free(text);
    patchlib_free(arr);
    patchlib_free(f);
}

/* SceneMetrics.ClosestNPCPosition 是每个实例一份、按 NPC type 索引的
 * Vector2[]；SceneMetrics.ScanNPCPositions 会直接 ClosestNPCPosition[npc.type]。
 * Main 上持有 _playerSceneMetrics / _cameraSceneMetrics 两个实例。 */
static void resize_scene_metrics(const int base, const int new_size) {
    patch_handle_t sm_cls = patchlib_type_get_type("Terraria", "SceneMetrics");
    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    if (!patchlib_is_valid(sm_cls) || !patchlib_is_valid(main_cls)) {
        if (patchlib_is_valid(sm_cls)) patchlib_free(sm_cls);
        if (patchlib_is_valid(main_cls)) patchlib_free(main_cls);
        return;
    }
    patch_handle_t f_pos = patchlib_type_get_field(sm_cls, "ClosestNPCPosition");
    static const char *inst_fields[] = {"_playerSceneMetrics",
                                        "_cameraSceneMetrics"};
    int done = 0;
    for (size_t i = 0; i < sizeof(inst_fields) / sizeof(inst_fields[0]); ++i) {
        patch_handle_t f_inst = patchlib_type_get_field(main_cls, inst_fields[i]);
        if (!patchlib_is_valid(f_inst)) continue;
        patch_handle_t inst = PATCH_NULL;
        patchlib_field_get_value(f_inst, NULL, &inst);
        patchlib_free(f_inst);
        if (!patchlib_is_valid(inst)) continue;
        patch_handle_t arr = PATCH_NULL;
        patchlib_field_get_value(f_pos, inst, &arr);
        if (patchlib_is_valid(arr) &&
            patchlib_array_length(arr) == (size_t) base) {
            patch_handle_t bigger =
                    patchlib_array_resize(arr, (size_t) new_size, NULL);
            if (patchlib_is_valid(bigger)) {
                patchlib_field_set_value(f_pos, inst, &bigger);
                done++;
                patchlib_free(bigger);
            }
        }
        if (patchlib_is_valid(arr)) patchlib_free(arr);
        patchlib_free(inst);
    }
    if (patchlib_is_valid(f_pos)) patchlib_free(f_pos);
    patchlib_free(sm_cls);
    patchlib_free(main_cls);
    TEKLOG_INFO("npc resize: SceneMetrics.ClosestNPCPosition %d instance(s)", done);
}

/* 住房标记按 NPC type 索引。扩容时保留已有住房分配。 */
static bool resize_town_room_array(patch_handle_t manager, int total) {
    if (!patchlib_is_valid(manager) || !patchlib_is_valid(f_has_room))
        return false;

    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(f_has_room, manager, &array);
    if (!patchlib_is_valid(array))
        return false;
    const size_t length = patchlib_array_length(array);
    if (length >= (size_t)total) {
        patchlib_free(array);
        return true;
    }

    patch_handle_t bigger = patchlib_array_resize(array, (size_t)total, NULL);
    patchlib_free(array);
    if (!patchlib_is_valid(bigger)) {
        TEKLOG_ERROR("npc resize: TownRoomManager._hasRoom %zu -> %d failed", length, total);
        return false;
    }

    patchlib_field_set_value(f_has_room, manager, &bigger);
    patchlib_free(bigger);
    patch_handle_t current = PATCH_NULL;
    patchlib_field_get_value(f_has_room, manager, &current);
    const bool resized = patchlib_is_valid(current) && patchlib_array_length(current) >= (size_t)total;
    patchlib_free(current);
    if (resized)
        TEKLOG_INFO("npc resize: TownRoomManager._hasRoom %zu -> %d", length, total);
    else
        TEKLOG_ERROR("npc resize: TownRoomManager._hasRoom writeback failed");
    return resized;
}

bool terraria_npc_manager_ensure_town_rooms(int total) {
    patch_handle_t world = patchlib_type_get_type("Terraria", "WorldGen");
    if (!patchlib_is_valid(world))
        return false;
    patch_handle_t field = patchlib_type_get_field(world, "TownManager");
    patch_handle_t manager = PATCH_NULL;
    if (patchlib_is_valid(field))
        patchlib_field_get_value(field, PATCH_NULL, &manager);
    const bool ok = resize_town_room_array(manager, total);
    patchlib_free(manager);
    patchlib_free(field);
    patchlib_free(world);
    return ok;
}

/* NPCID.Sets.Factory._size 是 SetFactory 创建新集合时使用的长度。
 * 它不会随 Sets 里的静态数组一起被扩到 NPCID.Count + custom，
 * 所以 Mod 之后用 Factory.Create*Set 自建集合仍只有基础长度。
 */
static void resize_npc_set_factory(const int new_size) {
    patch_handle_t npcid = patchlib_type_get_type("Terraria.ID", "NPCID");
    if (!patchlib_is_valid(npcid)) return;
    patch_handle_t sets = patchlib_type_get_inner_type(npcid, "Sets");
    patchlib_free(npcid);
    if (!patchlib_is_valid(sets)) return;

    patch_handle_t f_factory = patchlib_type_get_field(sets, "Factory");
    patchlib_free(sets);
    if (!patchlib_is_valid(f_factory)) return;

    patch_handle_t factory = PATCH_NULL;
    patchlib_field_get_value(f_factory, NULL, &factory);
    patchlib_free(f_factory);
    if (!patchlib_is_valid(factory)) return;

    patch_handle_t sf = patchlib_type_get_type("Terraria.ID", "SetFactory");
    if (!patchlib_is_valid(sf)) return;
    patch_handle_t f_size = patchlib_type_get_field(sf, "_size");
    patchlib_free(sf);
    if (!patchlib_is_valid(f_size)) return;

    int size = new_size;
    patchlib_field_set_value(f_size, factory, &size);
    patchlib_free(f_size);
    patchlib_free(factory);
    TEKLOG_INFO("npc resize: NPCID.Sets.Factory._size -> %d", new_size);
}

/* （已移除 _WIN64 的 NPCID.Count 按方法重写方案：兼容副本由
 * PatchTerraria 摘除 Count 字段的 readonly，CoreCLR 不再折叠，
 * 运行时抬高全局生效，与 Linux/Mono 一致。配套的 tefloader
 * FieldReadHook / il2cpp_api 声明一并移除。） */

void terraria_npc_manager_resize(void) {
    const size_t custom = tefstd_vector_size(&g_terraria_npc_registry);
    if (custom == 0)
        return;
    const int base = g_npc_base;
    if (base <= 0)
        return;
    const int new_size = base + (int) custom;

    /* 1) TextureAssets.Npc[] */
    resize_static_array(f_texture_npc, "TextureAssets.Npc", base, new_size,
                        false, 0, false);

    /* 2) Main.npcFrameCount[]（新槽位必须 >= 1，否则绘制时除以 0） */
    resize_static_array(f_npc_frame_count, "Main.npcFrameCount", base, new_size,
                        false, 1, true);

    /* 3) NPCID.Sets.* */
    int resized = resize_sets_arrays("Terraria.ID", "NPCID", "Sets", base,
                                     new_size, true);
    TEKLOG_INFO("npc resize: NPCID.Sets %d array(s) resized (base=%d -> %d)",
                resized, base, new_size);

    /* 4) 粗暴 sweep：Main / NPC 上所有长度 == base 的静态数组
     *    （townNPCCanSpawn / slimeRainNPC / npcCatchable /
     *      ShimmeredTownNPCs / npcsFoundForCheckActive ... 都在里面） */
    static const char *main_excludes[] = {"npcFrameCount"};
    int main_done = resize_all_static_arrays("Terraria", "Main", base, new_size,
                                             main_excludes, 1, false);
    int npc_done = resize_all_static_arrays("Terraria", "NPC", base, new_size,
                                            NULL, 0, false);
    /* 其它按 NPC type 索引的静态表（众数填充，保留 Factory 默认值） */
    int emote_done = resize_all_static_arrays("Terraria.GameContent.UI",
                                              "EmoteBubble", base, new_size,
                                              NULL, 0, true);
    int dialogue_done = resize_all_static_arrays("Terraria.GameContent",
                                                 "ConditionalDialogue", base,
                                                 new_size, NULL, 0, true);
    int critter_done = resize_all_static_arrays(
            "Terraria.GameContent.Tile_Entities", "TECritterAnchor", base,
            new_size, NULL, 0, true);
    int dmg_done = resize_all_static_arrays("Terraria.GameContent",
                                            "NPCDamageTracker", base, new_size,
                                            NULL, 0, true);
    TEKLOG_INFO("npc resize: Main %d, NPC %d, EmoteBubble %d, ConditionalDialogue %d, TECritterAnchor %d, NPCDamageTracker %d",
                main_done, npc_done, emote_done, dialogue_done, critter_done,
                dmg_done);

    /* 5) Player.npcTypeNoAggro（每个玩家一份） */
    resize_player_arrays(base, new_size);

    /* 6) Lang._npcNameCache */
    resize_npc_name_cache(base, new_size);

    /* 7) SceneMetrics.ClosestNPCPosition */
    resize_scene_metrics(base, new_size);

    /* 8) WorldGen.TownManager._hasRoom（.ctor 钩子覆盖不到的既有实例） */
    terraria_npc_manager_ensure_town_rooms(new_size);

    /* 9) NPCID.Sets.Factory._size（Mod 后续自建按 type 索引的集合用） */
    resize_npc_set_factory(new_size);

#if !defined(__ANDROID__)
    /* Main.DrawNPCs 的循环条件是 type < NPCID.Count。桌面端 Count 是
     * static readonly：Linux/Mono 无 JIT 折叠可直接抬高；Windows x64
     * 兼容副本的 readonly 已由 PatchTerraria 摘除（CoreCLR 不再折叠
     * 普通 static），同样直接抬高。手机端是 const，改不了。 */
    short total = (short) new_size;
    patchlib_field_set_value(npc_id_count, NULL, &total);
    short actual = 0;
    patchlib_field_get_value(npc_id_count, NULL, &actual);
    if (actual != total)
        TEKLOG_ERROR("npc resize: NPCID.Count expected=%d actual=%d", new_size,
                     (int) actual);
#endif
    npc_town_resize_candidates(base, new_size);
    /* 配置了 town.attack 的居民写入攻击 Sets（AI 入口与攻击帧）。 */
    npc_town_sync_attack_sets(new_size);
}

/* ------------------------------------------------------------------ */
/* 贴图                                                                */
/* ------------------------------------------------------------------ */

static patch_handle_t make_placeholder_texture(void) {
    static unsigned char px[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; ++i) {
        px[i * 4 + 0] = 255;
        px[i * 4 + 1] = 0;
        px[i * 4 + 2] = 255;
        px[i * 4 + 3] = 255;
    }
    patch_handle_t tex = terraria_texture2d_create(16, 16, TEXTURE_FORMAT_RGBA32,
                                                   px, sizeof(px));
    if (!patchlib_is_valid(tex))
        return PATCH_NULL;
    patch_handle_t cls = terraria_texture2d_get_class();
    patch_handle_t asset = terraria_asset_create(cls, tex);
    if (patchlib_is_valid(cls)) patchlib_free(cls);
    if (patchlib_is_valid(tex)) patchlib_free(tex);
    return asset;
}

void terraria_npc_manager_init_texture2d(void) {
    const size_t custom = tefstd_vector_size(&g_terraria_npc_registry);
    if (custom == 0 || !patchlib_is_valid(f_texture_npc))
        return;

    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(f_texture_npc, NULL, &array);
    if (!patchlib_is_valid(array))
        return;

    const size_t len = patchlib_array_length(array);
    patch_handle_t placeholder = PATCH_NULL;
    int done = 0;
    for (size_t i = 0; i < custom; ++i) {
        terraria_npc_handle_t **pp =
                tefstd_vector_at(&g_terraria_npc_registry, i);
        if (!pp || !*pp)
            continue;
        terraria_npc_handle_t *h = *pp;
        if (h->runtime_id < 0 || (size_t) h->runtime_id >= len)
            continue;

        patch_handle_t tex = PATCH_NULL;
        if (h->npc_ops.get_texture)
            tex = h->npc_ops.get_texture(h);
        if (!patchlib_is_valid(tex)) {
            if (!patchlib_is_valid(placeholder)) {
                placeholder = make_placeholder_texture();
                if (!patchlib_is_valid(placeholder))
                    break;
            }
            tex = placeholder;
        }
        const bool tex_ok = patchlib_array_set(array, (size_t) h->runtime_id, &tex);

        /* 读 Asset<T>.Value，确认不是 null Asset */
        patch_handle_t asset_value = PATCH_NULL;
        if (patchlib_is_valid(tex)) {
            patch_handle_t t2d = terraria_texture2d_get_class();
            if (patchlib_is_valid(t2d)) {
                patch_handle_t asset_cls = terraria_asset_get_generic_class(t2d);
                if (patchlib_is_valid(asset_cls)) {
                    asset_value = patchlib_type_get_field(asset_cls,
                                                          "<Value>k__BackingField");
                    patchlib_free(asset_cls);
                }
                patchlib_free(t2d);
            }
        }
        patch_handle_t value = PATCH_NULL;
        if (patchlib_is_valid(asset_value))
            patchlib_field_get_value(asset_value, tex, &value);
        if (patchlib_is_valid(asset_value)) patchlib_free(asset_value);

        TEKLOG_DEBUG("npc texture[%d]: asset=%p value=%p set=%d", h->runtime_id,
                     (void *) tex, (void *) value, (int) tex_ok);

        if (patchlib_is_valid(f_npc_frame_count)) {
            patch_handle_t frames = PATCH_NULL;
            patchlib_field_get_value(f_npc_frame_count, NULL, &frames);
            if (patchlib_is_valid(frames)) {
                int n = h->frames > 0 ? h->frames : 1;
                patchlib_array_set(frames, (size_t) h->runtime_id, &n);
                patchlib_free(frames);
            }
        }
        done++;
    }
    patchlib_free(array);
    TEKLOG_INFO("npc textures: %d set", done);
}

/* ------------------------------------------------------------------ */
/* 钩子                                                                */
/* ------------------------------------------------------------------ */

static terraria_npc_handle_t *custom_from_instance(patch_handle_t inst) {
    if (!inst)
        return NULL;
    const int type = get_npc_type(inst);
    const int base = terraria_npc_id_get_count();
    const int nid = type - base;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (nid < 0 || nid >= (int) count)
        return NULL;
    terraria_npc_handle_t **pp =
            tefstd_vector_at(&g_terraria_npc_registry, (size_t) nid);
    return (pp && *pp) ? *pp : NULL;
}

/* 把自定义 Boss 头像 Asset 追加到 TextureAssets.NpcHeadBoss，
 * 返回新索引；失败返回 -1。 */
static int append_boss_head_asset(patch_handle_t asset) {
    if (!patchlib_is_valid(f_npc_head_boss) || !patchlib_is_valid(asset))
        return -1;

    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_npc_head_boss, NULL, &arr);
    if (!patchlib_is_valid(arr)) return -1;

    const size_t len = patchlib_array_length(arr);
    patch_handle_t bigger = patchlib_array_resize(arr, len + 1, NULL);
    if (!patchlib_is_valid(bigger)) {
        patchlib_free(arr);
        return -1;
    }
    patchlib_array_set(bigger, len, &asset);
    patchlib_field_set_value(f_npc_head_boss, NULL, &bigger);
    patchlib_free(bigger);
    patchlib_free(arr);
    return (int) len;
}

/* NPC.SetDefaults(int Type, NPCSpawnParams) 后置 */
static void ensure_find_frame_hook(void);   /* 惰性安装 FindFrame 钩子 */

static void set_defaults_postfix(patch_handle_t this, void **args, void *result,
                                 const patch_method_signature_t *sig_info) {
    (void) result;
    (void) sig_info;
    ensure_find_frame_hook();   /* 惰性安装，见函数注释 */
    if (!this || !args || !args[0] || !patchlib_is_valid(f_type))
        return;

    int type = *(int *) args[0];
    const int nid = type - g_npc_base;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (nid < 0 || nid >= (int) count)
        return;

    terraria_npc_handle_t **pp =
            tefstd_vector_at(&g_terraria_npc_registry, (size_t) nid);
    if (!pp || !*pp)
        return;
    terraria_npc_handle_t *h = *pp;
    patchlib_field_set_value(f_type, this, &type);
    /* Both NewNPC and received SyncNPC run SetDefaults. Cover players loaded
     * after content initialization before vanilla AI starts targeting them. */
    resize_player_arrays(g_npc_base, g_npc_base + (int) count);
    if (h->npc_ops.set_defaults)
        h->npc_ops.set_defaults(h, this);
    npc_town_apply_defaults(h, this);

    /* Vanilla UpdateNPC indexes NoMultiplayerSmoothingByAI[aiStyle]. tML
     * bounds-checks that access; use the preceding per-type short circuit
     * for custom AI (-1), without changing AI or network processing. */
    int ai_style = 0;
    if (patchlib_is_valid(f_ai_style))
        patchlib_field_get_value(f_ai_style, this, &ai_style);
    if (ai_style < 0 && patchlib_is_valid(f_no_smoothing_by_type)) {
        patch_handle_t flags = PATCH_NULL;
        patchlib_field_get_value(f_no_smoothing_by_type, NULL, &flags);
        if (patchlib_is_valid(flags)) {
            bool disabled = true;
            if ((size_t) type < patchlib_array_length(flags))
                patchlib_array_set(flags, (size_t) type, &disabled);
            patchlib_free(flags);
        }
    }

    /* Keep the network identity consistent with the registered type. */
    if (patchlib_is_valid(f_net_id)) {
        int net_id = type;
        patchlib_field_set_value(f_net_id, this, &net_id);
    }
    /* Snapshot callback changes, matching vanilla's tail after tML invokes
     * ModNPC.SetDefaults. */
    int life_max = 1, damage = 0, defense = 0;
    if (patchlib_is_valid(f_life_max))
        patchlib_field_get_value(f_life_max, this, &life_max);
    if (life_max <= 0) life_max = 1;
    if (patchlib_is_valid(f_damage))
        patchlib_field_get_value(f_damage, this, &damage);
    if (patchlib_is_valid(f_defense))
        patchlib_field_get_value(f_defense, this, &defense);
    if (patchlib_is_valid(f_life))
        patchlib_field_set_value(f_life, this, &life_max);
    if (patchlib_is_valid(f_def_life_max))
        patchlib_field_set_value(f_def_life_max, this, &life_max);
    if (patchlib_is_valid(f_def_damage))
        patchlib_field_set_value(f_def_damage, this, &damage);
    if (patchlib_is_valid(f_def_defense))
        patchlib_field_set_value(f_def_defense, this, &defense);
    /* Rebuild the frame after mod defaults using the registered texture. */
    if (patchlib_is_valid(f_set_frame_size)) {
        bool rebuild = true;
        patchlib_field_set_value(f_set_frame_size, this, &rebuild);
    }

    /* boss=true 的自定义 NPC：给一个 Boss 头像索引，小地图才画得出来 */
    if (patchlib_is_valid(f_npc_boss) && patchlib_is_valid(f_boss_head_textures)) {
        bool is_boss = false;
        patchlib_field_get_value(f_npc_boss, this, &is_boss);
        if (is_boss) {
            patch_handle_t arr = PATCH_NULL;
            patchlib_field_get_value(f_boss_head_textures, NULL, &arr);
            if (patchlib_is_valid(arr) &&
                patchlib_array_length(arr) > (size_t) type) {
                int cur = -1;
                patchlib_array_at(arr, (size_t) type, &cur);
                if (cur < 0) {
                    int head = 0;   /* 0 = 克苏鲁之眼头像（默认） */
                    if (h->npc_ops.get_boss_head) {
                        patch_handle_t asset = h->npc_ops.get_boss_head(h);
                        if (patchlib_is_valid(asset)) {
                            int custom = append_boss_head_asset(asset);
                            if (custom >= 0) head = custom;
                            patchlib_free(asset);
                        }
                    }
                    patchlib_array_set(arr, (size_t) type, &head);
                    TEKLOG_INFO("npc boss head[%d] = %d%s", type, head,
                                head > 0 ? " (custom)" : "");
                }
            }
            if (patchlib_is_valid(arr)) patchlib_free(arr);
        }
    }
}

/* PC 的构造函数回调不会运行，因此在 clearWorld 重建住房管理器后补扩。 */
static void town_room_reset_postfix(patch_handle_t instance, void **args, void *result,
                                    const patch_method_signature_t *sig_info) {
    (void)args;
    (void)result;
    (void)sig_info;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (!count)
        return;
    const int total = g_npc_base + (int)count;
#if defined(__ANDROID__)
    resize_town_room_array(instance, total);
#else
    (void)instance;
    terraria_npc_manager_ensure_town_rooms(total);
#endif
}

#if defined(__ANDROID__)
/* 手机端 Lang.GetNPCName 仅判断 netID < 697，超出就返回 Empty，导致自定义 NPC 名字不显示。 */
static bool lang_get_npc_name_prefix(patch_handle_t this, void **args,
                                     const patch_method_signature_t *sig_info,
                                     void *result) {
    (void)this;
    (void)sig_info;
    if (!args || !args[0] || !result) {
        return false;
    }
    const int net_id = *(const int *)args[0];
    if (net_id < g_npc_base) {
        return false;
    }

    terraria_npc_handle_t *h = terraria_npc_manager_get_npc(net_id);
    if (!h) {
        return false;
    }

    static patch_handle_t lang_cls = PATCH_NULL;
    static patch_handle_t f_cache = PATCH_NULL;
    if (!patchlib_is_valid(f_cache)) {
        lang_cls = patchlib_type_get_type("Terraria", "Lang");
        if (patchlib_is_valid(lang_cls)) {
            f_cache = patchlib_type_get_field(lang_cls, "_npcNameCache");
        }
    }

    patch_handle_t cache = PATCH_NULL;
    patch_handle_t text = PATCH_NULL;
    if (patchlib_is_valid(f_cache)) {
        patchlib_field_get_value(f_cache, PATCH_NULL, &cache);
    }
    if (patchlib_is_valid(cache) &&
        (size_t)net_id < patchlib_array_length(cache)) {
        patchlib_array_at(cache, (size_t)net_id, &text);
    }
    if (patchlib_is_valid(cache)) {
        patchlib_free(cache);
    }
    if (!patchlib_is_valid(text)) {
        char *key = terraria_entity_make_key(TEF_ENTITY(h), "npc_name");
        if (key) {
            text = terraria_language_manager_get_localized_text(key);
            free(key);
        }
    }
    if (!patchlib_is_valid(text)) {
        return false;
    }

    *(patch_handle_t *)result = text;
    return true;
}
#endif

void terraria_npc_manager_init_localized_text(void) {
    const size_t custom = tefstd_vector_size(&g_terraria_npc_registry);
    if (custom == 0) {
        return;
    }

    patch_handle_t lang_cls = patchlib_type_get_type("Terraria", "Lang");
    if (!patchlib_is_valid(lang_cls)) {
        return;
    }
    patch_handle_t f_cache = patchlib_type_get_field(lang_cls, "_npcNameCache");
    patch_handle_t cache = PATCH_NULL;
    if (patchlib_is_valid(f_cache)) {
        patchlib_field_get_value(f_cache, PATCH_NULL, &cache);
    }
    if (patchlib_is_valid(cache)) {
        const size_t cache_len = patchlib_array_length(cache);
        int applied = 0;
        for (size_t i = 0; i < custom; ++i) {
            terraria_npc_handle_t **pp =
                    tefstd_vector_at(&g_terraria_npc_registry, i);
            if (!pp || !*pp || (*pp)->runtime_id < 0 ||
                (size_t)(*pp)->runtime_id >= cache_len) {
                continue;
            }
            char *key = terraria_entity_make_key(TEF_ENTITY(*pp), "npc_name");
            if (!key) {
                continue;
            }
            patch_handle_t lt = terraria_language_manager_get_localized_text(key);
            if (patchlib_is_valid(lt)) {
                patchlib_array_set(cache, (size_t)(*pp)->runtime_id, &lt);
                patchlib_free(lt);
                applied++;
            }
            free(key);
        }
        TEKLOG_INFO("npc l10n: %d custom NPC name(s) written to Lang._npcNameCache",
                    applied);
        patchlib_free(cache);
    }
    if (patchlib_is_valid(f_cache)) {
        patchlib_free(f_cache);
    }
    patchlib_free(lang_cls);
}

/* NPC.NPCLoot() 后置：自定义 NPC 的击杀统计 / 旗帜 / 掉落回调 */
static void npc_loot_postfix(patch_handle_t this, void **args, void *result,
                             const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    terraria_npc_handle_t *h = custom_from_instance(this);
    if (!h) return;

    int type = -1;
    if (patchlib_is_valid(f_type))
        patchlib_field_get_value(f_type, this, &type);
    TEKLOG_DEBUG("npc loot: type=%d on_death=%d", type,
                 h->npc_ops.on_death ? 1 : 0);
    if (h->npc_ops.on_death)
        h->npc_ops.on_death(h, this);
}

/* ---- 自定义 AI 的自动联机同步 ----
 *
 * 只要 Mod 给自定义 NPC 注册了 ai 回调，内核就自动负责同步，Mod 不需要
 * 接触 netUpdate：
 *   - 服务端：在回调前后比较消息 23 会携带的状态（position/velocity/
 *     life/active），发生变化就按原版语义设置 netUpdate。
 *   - 客机：不设置同步标记，位置以原版同步包为准。
 *   - 单机：不做额外处理。
 * 真正的发包仍由原版 NPC.UpdateNetworkCode 负责，内核不构造数据包。 */
static patch_handle_t f_sync_position = PATCH_NULL;
static patch_handle_t f_sync_velocity = PATCH_NULL;
static patch_handle_t f_sync_life = PATCH_NULL;
static patch_handle_t f_sync_active = PATCH_NULL;
static patch_handle_t f_sync_ai = PATCH_NULL;
static patch_handle_t f_sync_net_update = PATCH_NULL;
static patch_handle_t f_sync_net_mode = PATCH_NULL;

static void ensure_sync_fields(void) {
    if (patchlib_is_valid(f_sync_net_update) &&
        patchlib_is_valid(f_sync_net_mode))
        return;
    if (patchlib_is_valid(npc_class)) {
        f_sync_position = patchlib_type_get_field(npc_class, "position");
        f_sync_velocity = patchlib_type_get_field(npc_class, "velocity");
        f_sync_life = patchlib_type_get_field(npc_class, "life");
        f_sync_active = patchlib_type_get_field(npc_class, "active");
        f_sync_ai = patchlib_type_get_field(npc_class, "ai");
        f_sync_net_update = patchlib_type_get_field(npc_class, "netUpdate");
    }
    if (!patchlib_is_valid(f_sync_net_mode)) {
        patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
        if (patchlib_is_valid(main_cls)) {
            f_sync_net_mode = patchlib_type_get_field(main_cls, "netMode");
            patchlib_free(main_cls);
        }
    }
}

/* Message 23 also carries ai[0..3]. Read the four floats without allocating
 * for every NPC every tick. */
static void read_ai_values(patch_handle_t inst, float values[4]) {
    memset(values, 0, sizeof(float) * 4);
    if (!patchlib_is_valid(f_sync_ai))
        return;
    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(f_sync_ai, inst, &array);
    if (!patchlib_is_valid(array))
        return;
    for (size_t i = 0; i < 4; ++i)
        patchlib_array_at(array, i, &values[i]);
    patchlib_free(array);
}

static int current_network_mode(void) {
    int mode = 0;
    if (patchlib_is_valid(f_sync_net_mode))
        patchlib_field_get_value(f_sync_net_mode, NULL, &mode);
    return mode;
}

static void invoke_custom_ai(terraria_npc_handle_t *h, patch_handle_t inst) {
    if (!h || !h->npc_ops.ai)
        return;
    ensure_sync_fields();

    if (current_network_mode() != 2) {
        h->npc_ops.ai(h, inst);
        return;
    }

    float before_position[2] = {0.0f, 0.0f};
    float before_velocity[2] = {0.0f, 0.0f};
    int before_life = 0;
    bool before_active = false;
    float before_ai[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (patchlib_is_valid(f_sync_position))
        patchlib_field_get_value(f_sync_position, inst, before_position);
    if (patchlib_is_valid(f_sync_velocity))
        patchlib_field_get_value(f_sync_velocity, inst, before_velocity);
    if (patchlib_is_valid(f_sync_life))
        patchlib_field_get_value(f_sync_life, inst, &before_life);
    if (patchlib_is_valid(f_sync_active))
        patchlib_field_get_value(f_sync_active, inst, &before_active);
    read_ai_values(inst, before_ai);

    h->npc_ops.ai(h, inst);

    float after_position[2] = {0.0f, 0.0f};
    float after_velocity[2] = {0.0f, 0.0f};
    int after_life = 0;
    bool after_active = false;
    float after_ai[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (patchlib_is_valid(f_sync_position))
        patchlib_field_get_value(f_sync_position, inst, after_position);
    if (patchlib_is_valid(f_sync_velocity))
        patchlib_field_get_value(f_sync_velocity, inst, after_velocity);
    if (patchlib_is_valid(f_sync_life))
        patchlib_field_get_value(f_sync_life, inst, &after_life);
    if (patchlib_is_valid(f_sync_active))
        patchlib_field_get_value(f_sync_active, inst, &after_active);
    read_ai_values(inst, after_ai);

    const bool changed =
            memcmp(before_position, after_position, sizeof before_position) != 0 ||
            memcmp(before_velocity, after_velocity, sizeof before_velocity) != 0 ||
            memcmp(before_ai, after_ai, sizeof before_ai) != 0 ||
            before_life != after_life ||
            before_active != after_active;
    if (changed && patchlib_is_valid(f_sync_net_update)) {
        bool update = true;
        patchlib_field_set_value(f_sync_net_update, inst, &update);
    }
}

static void town_npc_swing(terraria_npc_handle_t *h, patch_handle_t this);

#if defined(__ANDROID__)
typedef void (*npc_ai_fn)(void *this);
static npc_ai_fn g_orig_npc_ai = NULL;

static void npc_ai_detour(void *this) {
    if (!this) return;
    const int type = get_npc_type(this);
    const int base = terraria_npc_id_get_count();
    const int nid = type - base;
    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    if (nid < 0 || nid >= (int) count) {
        /* 原版 NPC：超快速旁路，直接调用原函数 */
        g_orig_npc_ai(this);
        return;
    }

    terraria_npc_handle_t **pp = tefstd_vector_at(&g_terraria_npc_registry, (size_t) nid);
    if (!pp || !*pp) {
        g_orig_npc_ai(this);
        return;
    }
    terraria_npc_handle_t *h = *pp;
    /* 近战挥击代打（Android 走 typed hook 没有 ai_postfix）。 */
    town_npc_swing(h, this);
    if (!h->npc_ops.ai) {
        g_orig_npc_ai(this);
        return;
    }

    if (h->ai_after_vanilla) {
        g_orig_npc_ai(this);
        invoke_custom_ai(h, this);
        return;
    }

    invoke_custom_ai(h, this);
}
#endif

/* 自定义城镇 NPC 的近战挥击代打：原版 AI_007 的攻击执行段（伤害/判定
 * 矩形）按原版 type 硬编码，自定义 type 落到全 else 是 0 伤害 0 矩形。
 * 入口与帧动画都由 NPCID.Sets 驱动（见 npc_town_sync_attack_sets），
 * 命中由内核在挥击中点补一次（矩形简化为身前 32x32，不做视线检查）。
 * TODO: 复刻原版 GetSwingStats 的摆动曲线与 CanHit 视线过滤。 */
static void town_npc_swing(terraria_npc_handle_t *h, patch_handle_t this) {
    if (!h || !patchlib_is_valid(this))
        return;
    terraria_npc_town_attack_t atk;
    if (!npc_town_attack_stats(h, &atk) || atk.damage <= 0 || atk.attack_time <= 0)
        return;

    /* 惰性解析字段/方法 */
    static patch_handle_t f_swing_ai = PATCH_NULL;         /* NPC.ai */
    static patch_handle_t f_swing_friendly = PATCH_NULL;   /* NPC.friendly */
    static patch_handle_t f_swing_damage = PATCH_NULL;      /* NPC.damage */
    static patch_handle_t f_swing_dont_hurt = PATCH_NULL;   /* NPC.dontTakeDamage */
    static patch_handle_t f_swing_net_update = PATCH_NULL;  /* NPC.netUpdate */
    static patch_handle_t f_swing_pos = PATCH_NULL;         /* Entity.position */
    static patch_handle_t f_swing_width = PATCH_NULL;       /* Entity.width */
    static patch_handle_t f_swing_height = PATCH_NULL;      /* Entity.height */
    static patch_handle_t f_swing_npcs = PATCH_NULL;        /* Main.npc */
    static patch_handle_t f_swing_net_mode = PATCH_NULL;    /* Main.netMode */
    static patch_handle_t m_strike = PATCH_NULL;            /* StrikeNPCNoInteraction */
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        f_swing_ai = patchlib_type_get_field(npc_class, "ai");
        f_swing_friendly = patchlib_type_get_field(npc_class, "friendly");
        f_swing_damage = patchlib_type_get_field(npc_class, "damage");
        f_swing_dont_hurt = patchlib_type_get_field(npc_class, "dontTakeDamage");
        f_swing_net_update = patchlib_type_get_field(npc_class, "netUpdate");
        f_swing_pos = patchlib_type_get_field(npc_class, "position");
        f_swing_width = patchlib_type_get_field(npc_class, "width");
        f_swing_height = patchlib_type_get_field(npc_class, "height");
        m_strike = patchlib_type_get_method_by_param_count(
                npc_class, "StrikeNPCNoInteraction", 3);
        patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
        if (patchlib_is_valid(main_cls)) {
            f_swing_npcs = patchlib_type_get_field(main_cls, "npc");
            f_swing_net_mode = patchlib_type_get_field(main_cls, "netMode");
            patchlib_free(main_cls);
        }
    }
    if (!patchlib_is_valid(f_swing_ai) || !patchlib_is_valid(f_swing_friendly) ||
        !patchlib_is_valid(f_swing_damage) ||
        !patchlib_is_valid(f_swing_dont_hurt) || !patchlib_is_valid(f_swing_pos) ||
        !patchlib_is_valid(f_swing_width) || !patchlib_is_valid(f_swing_height) ||
        !patchlib_is_valid(f_swing_npcs) || !patchlib_is_valid(m_strike))
        return;

    /* 客机不代打（与原版执行段一致） */
    if (patchlib_is_valid(f_swing_net_mode)) {
        int net_mode = 0;
        patchlib_field_get_value(f_swing_net_mode, PATCH_NULL, &net_mode);
        if (net_mode == 1)
            return;
    }

    /* 只在挥击中点（ai[1] == time/2）打一次 */
    float ai0 = 0.0f, ai1 = 0.0f;
    {
        patch_handle_t ai_arr = PATCH_NULL;
        patchlib_field_get_value(f_swing_ai, this, &ai_arr);
        if (!patchlib_is_valid(ai_arr))
            return;
        patchlib_array_at(ai_arr, 0, &ai0);
        patchlib_array_at(ai_arr, 1, &ai1);
        patchlib_free(ai_arr);
    }
    if (ai0 != 15.0f)
        return;
    const int half = atk.attack_time / 2;
    if (half < 1 || (int) ai1 != half)
        return;

    /* 攻击矩形：身前 32x32（矩形尺寸简化固定，原版商人同为 32） */
    float pos[2] = {0.0f, 0.0f};
    int width = 0, height = 0;
    patchlib_field_get_value(f_swing_pos, this, pos);
    patchlib_field_get_value(f_swing_width, this, &width);
    patchlib_field_get_value(f_swing_height, this, &height);
    if (width <= 0 || height <= 0)
        return;
    int sprite_dir = 0;
    if (patchlib_is_valid(f_sprite_direction))
        patchlib_field_get_value(f_sprite_direction, this, &sprite_dir);
    if (sprite_dir == 0)
        sprite_dir = 1;
    const int reach = 16;
    const float cx = pos[0] + (float) (width / 2) + (float) (sprite_dir * reach);
    const float cy = pos[1] + (float) (height / 2);
    const int sw = 32, sh = 32;

    patch_handle_t npcs = PATCH_NULL;
    patchlib_field_get_value(f_swing_npcs, PATCH_NULL, &npcs);
    if (!patchlib_is_valid(npcs))
        return;
    const size_t count = patchlib_array_length(npcs);
    int hits = 0;
    for (size_t i = 0; i < count; ++i) {
        patch_handle_t victim = PATCH_NULL;
        if (!patchlib_array_at(npcs, i, &victim) ||
            !patchlib_is_valid(victim))
            continue;
        bool active = false, friendly = false, dont_hurt = false;
        int v_damage = 0;
        patchlib_field_get_value(f_active, victim, &active);
        if (!active) {
            patchlib_free(victim);
            continue;
        }
        patchlib_field_get_value(f_swing_friendly, victim, &friendly);
        patchlib_field_get_value(f_swing_damage, victim, &v_damage);
        patchlib_field_get_value(f_swing_dont_hurt, victim, &dont_hurt);
        if (friendly || v_damage <= 0 || dont_hurt) {
            patchlib_free(victim);
            continue;
        }
        float v_pos[2] = {0.0f, 0.0f};
        int v_width = 0, v_height = 0;
        patchlib_field_get_value(f_swing_pos, victim, v_pos);
        patchlib_field_get_value(f_swing_width, victim, &v_width);
        patchlib_field_get_value(f_swing_height, victim, &v_height);
        const bool intersect =
                v_pos[0] < cx + (float) (sw / 2) &&
                v_pos[0] + (float) v_width > cx - (float) (sw / 2) &&
                v_pos[1] < cy + (float) (sh / 2) &&
                v_pos[1] + (float) v_height > cy - (float) (sh / 2);
        if (intersect) {
            int dmg = atk.damage;
            float kb = atk.knockback;
            void *strike_args[3] = {&dmg, &kb, &sprite_dir};
            patchlib_method_invoke_args(m_strike, victim, NULL, strike_args);
            bool net_update = true;
            patchlib_field_set_value(f_swing_net_update, victim, &net_update);
            hits++;
        }
        patchlib_free(victim);
    }
    patchlib_free(npcs);
}

/* NPC.AI() 前置：自定义 NPC 默认跳过原版 AI */
static bool ai_prefix(patch_handle_t this, void **args,
                      const patch_method_signature_t *sig_info, void *result) {
    (void) args;
    (void) sig_info;
    (void) result;
    terraria_npc_handle_t *h = custom_from_instance(this);
    if (!h || !h->npc_ops.ai)
        return false;
    if (h->ai_after_vanilla)
        return false;

    invoke_custom_ai(h, this);
    return true;
}

static void ai_postfix(patch_handle_t this, void **args, void *result,
                       const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    terraria_npc_handle_t *h = custom_from_instance(this);
    if (!h)
        return;
    town_npc_swing(h, this);
    if (!h->npc_ops.ai || !h->ai_after_vanilla)
        return;
    invoke_custom_ai(h, this);
}
/**
 * 原版 NPC.FindFrame 的城镇 NPC 分支是一张硬编码 switch（case 140..684
 * 等原版 type），自定义 type 匹配不到任何 case：
 *   · spriteDirection 停在初始 -1（贴图默认朝左）→ 永远朝左、反方向行走；
 *   · frameCounter / frame 不推进 → 移动时原地滑步。
 * 这里在 FindFrame 之后按原版“通用城镇 NPC”（向导/商人一类标准帧表）
 * 的分支补齐（NPC.cs FindFrame 落地分支）：
 *   · 落地时 spriteDirection 跟随 direction；
 *   · 静止用 0 号帧；移动从 2 号帧起按速度推进，循环到 npcFrameCount - ExtraFramesCount；
 *   · 坐椅子（ai[0]=5）固定 num60-3 坐姿帧；待机小动作（ai[0]=2）0 与
 *     num60-1 交替；近战挥击（ai[0]=15）按 AttackTime 进度取攻击帧；
 *   · 与玩家聊天（ai[0]=3/4 + CanTalk）按原版时间轴播手势帧。
 * 其余状态（20-22 等）原版对通用类型不改帧，保持待机即一致；
 * 聊天时的表情气泡暂不生成（TODO）。
 */
static void find_frame_postfix(patch_handle_t this, void **args, void *result,
                               const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    if (!this)
        return;
    terraria_npc_handle_t *h = custom_from_instance(this);
    if (!h)
        return;

    if (!g_frame_fields_resolved) {
        g_frame_fields_resolved = true;
        f_direction = patchlib_type_get_field(npc_class, "direction");
        f_sprite_direction = patchlib_type_get_field(npc_class, "spriteDirection");
        f_npc_velocity = patchlib_type_get_field(npc_class, "velocity");
        f_frame = patchlib_type_get_field(npc_class, "frame");
        f_frame_counter = patchlib_type_get_field(npc_class, "frameCounter");
        f_npc_ai = patchlib_type_get_field(npc_class, "ai");
        patch_handle_t pid = patchlib_type_get_type("Terraria.ID", "NPCID");
        if (patchlib_is_valid(pid)) {
            patch_handle_t sets = patchlib_type_get_inner_type(pid, "Sets");
            if (patchlib_is_valid(sets)) {
                f_extra_frames_count =
                        patchlib_type_get_field(sets, "ExtraFramesCount");
                f_attack_frame_count =
                        patchlib_type_get_field(sets, "AttackFrameCount");
                f_attack_time =
                        patchlib_type_get_field(sets, "AttackTime");
                patchlib_free(sets);
            }
            patchlib_free(pid);
        }
        patch_handle_t can_talk_prop = patchlib_type_get_property(npc_class,
                                                                 "CanTalk");
        if (patchlib_is_valid(can_talk_prop)) {
            m_can_talk = patchlib_property_get_get_method(can_talk_prop);
            patchlib_free(can_talk_prop);
        }
        if (!patchlib_is_valid(f_direction) ||
            !patchlib_is_valid(f_sprite_direction) ||
            !patchlib_is_valid(f_npc_velocity) ||
            !patchlib_is_valid(f_frame) || !patchlib_is_valid(f_frame_counter)) {
            TEKLOG_WARN("npc: FindFrame 兜底字段缺失，自定义城镇 NPC "
                        "朝向/走帧不可用");
            return;
        }
    }

    /* 只处理城镇 AI（aiStyle == 7）的自定义 NPC；其余类型若注册了
     * auto_facing，则只做朝向翻转（帧动画仍由 Mod 自己负责）。 */
    int ai_style = 0;
    if (!patchlib_is_valid(f_ai_style)) return;
    patchlib_field_get_value(f_ai_style, this, &ai_style);
    if (ai_style != 7) {
        if (!h->auto_facing)
            return;
        int direction = 0;
        patchlib_field_get_value(f_direction, this, &direction);
        if (direction == 1 || direction == -1) {
            int sprite_dir = direction;
            patchlib_field_set_value(f_sprite_direction, this, &sprite_dir);
        }
        return;
    }

    /* 空中：原版分支同样不改帧/朝向 */
    float v[2] = {0.0f, 0.0f};
    patchlib_field_get_value(f_npc_velocity, this, v);
    if (v[1] != 0.0f)
        return;

    /* 朝向翻转：direction ±1 → spriteDirection ±1 */
    int direction = 0;
    patchlib_field_get_value(f_direction, this, &direction);
    if (direction == 1 || direction == -1) {
        int sprite_dir = direction;
        patchlib_field_set_value(f_sprite_direction, this, &sprite_dir);
    }

    /* Rectangle frame：X,Y,Width,Height；Height 即单帧高度 */
    int frame[4] = {0, 0, 0, 0};
    patchlib_field_get_value(f_frame, this, frame);
    const int frame_h = frame[3];
    if (frame_h <= 0)
        return;

    double counter = 0.0;
    patchlib_field_get_value(f_frame_counter, this, &counter);

    const int type = get_npc_type(this);
    int total = 0;
    if (patchlib_is_valid(f_npc_frame_count) && type >= 0) {
        patch_handle_t frames = PATCH_NULL;
        patchlib_field_get_value(f_npc_frame_count, NULL, &frames);
        if (patchlib_is_valid(frames) &&
            (size_t) type < patchlib_array_length(frames))
            patchlib_array_at(frames, (size_t) type, &total);
        if (patchlib_is_valid(frames))
            patchlib_free(frames);
    }
    if (total <= 0)
        return;

    /* ai[0] 驱动的特殊状态（原版 FindFrame 通用城镇分支，NPC.cs）。
     * 坐姿（ai[0]=20..22）原版对通用类型本就不改帧，保持待机即一致。 */
    float ai0 = 0.0f, ai1 = 0.0f;
    if (patchlib_is_valid(f_npc_ai)) {
        patch_handle_t ai_arr = PATCH_NULL;
        patchlib_field_get_value(f_npc_ai, this, &ai_arr);
        if (patchlib_is_valid(ai_arr)) {
            patchlib_array_at(ai_arr, 0, &ai0);
            patchlib_array_at(ai_arr, 1, &ai1);
            patchlib_free(ai_arr);
        }
    }

    int attack_frames = 0, attack_time = -1;
    if (patchlib_is_valid(f_attack_frame_count) && type >= 0) {
        patch_handle_t arr = PATCH_NULL;
        patchlib_field_get_value(f_attack_frame_count, NULL, &arr);
        if (patchlib_is_valid(arr) && (size_t) type < patchlib_array_length(arr))
            patchlib_array_at(arr, (size_t) type, &attack_frames);
        if (patchlib_is_valid(arr)) patchlib_free(arr);
    }
    if (patchlib_is_valid(f_attack_time) && type >= 0) {
        patch_handle_t arr = PATCH_NULL;
        patchlib_field_get_value(f_attack_time, NULL, &arr);
        if (patchlib_is_valid(arr) && (size_t) type < patchlib_array_length(arr))
            patchlib_array_at(arr, (size_t) type, &attack_time);
        if (patchlib_is_valid(arr)) patchlib_free(arr);
    }
    /* num60：普通动画帧与攻击帧的分界（原版 npcFrameCount - AttackFrameCount） */
    const int num60 = total - attack_frames;

    /* 坐在椅子上（ai[0]=5，AI_007 挂进 sittingManager 的状态）：
     * 原版固定取 num60-3 号坐姿帧（637 城镇宠物例外，不适用于自定义）。 */
    if (ai0 == 5.0f && num60 >= 3) {
        frame[1] = frame_h * (num60 - 3);
        counter = 0.0;
        patchlib_field_set_value(f_frame, this, frame);
        patchlib_field_set_value(f_frame_counter, this, &counter);
        return;
    }

    /* 待机小动作（ai[0]=2，AI_007 随机触发）：0 号帧与 num60-1 交替
     * （待机 40 帧后做 5 帧小动作）。 */
    if (ai0 == 2.0f && num60 >= 1) {
        counter += 1.0;
        const int gesture = frame_h * (num60 - 1);
        if (frame[1] / frame_h == num60 - 1 && counter >= 5.0) {
            frame[1] = 0;
            counter = 0.0;
        } else if (frame[1] == 0 && counter >= 40.0) {
            frame[1] = gesture;
            counter = 0.0;
        } else if (frame[1] != 0 && frame[1] != gesture) {
            frame[1] = 0;
            counter = 0.0;
        }
        patchlib_field_set_value(f_frame, this, frame);
        patchlib_field_set_value(f_frame_counter, this, &counter);
        return;
    }

    /* 近战挥击（ai[0]==15）：按 AttackTime 进度取 num60..num60+3 四帧。
     * 未登记攻击帧的贴图（AttackFrameCount < 4）不进该分支。 */
    if (ai0 == 15.0f && attack_frames >= 4 && attack_time > 0) {
        counter += 1.0;
        int num83 = frame[1] / frame_h;
        if ((uint32_t) (num83 - num60) > 3u && num83 != 0) {
            frame[1] = 0;
            counter = 0.0;
        }
        const float num84 = ai1 / (float) attack_time;
        int num85 = 0;
        if (num84 > 0.65f)      num85 = num60;
        else if (num84 > 0.5f)  num85 = num60 + 1;
        else if (num84 > 0.35f) num85 = num60 + 2;
        else if (num84 > 0.0f)  num85 = num60 + 3;
        frame[1] = frame_h * num85;
        patchlib_field_set_value(f_frame, this, frame);
        patchlib_field_set_value(f_frame_counter, this, &counter);
        return;
    }

    /* 与玩家聊天（CanTalk && ai[0]==3/4）：手势帧序列照抄原版时间轴。
     * 原版在 216/320/70 帧处冒表情气泡，内核暂不生成（仅省略气泡，
     * 帧选择一致）。帧数不足 6 的贴图跳过，避免取到负帧号。 */
    bool can_talk = false;
    if (patchlib_is_valid(m_can_talk))
        patchlib_method_invoke_args(m_can_talk, this, &can_talk, NULL);
    if (can_talk && (ai0 == 3.0f || ai0 == 4.0f) && total >= 6) {
        counter += 1.0;
        int num91 = frame[1] / frame_h;
        int num62 = num60 - num91;
        if ((uint32_t) (num62 - 1) > 1u && (uint32_t) (num62 - 4) > 1u &&
            num91 != 0) {
            frame[1] = 0;
            counter = 0.0;
        }
        const bool flag5 = (ai0 == 3.0f);
        int num92 = 0, num93 = 0;
        if (counter < 10.0)          num92 = 0;
        else if (counter < 16.0)     num92 = num60 - 5;
        else if (counter < 46.0)     num92 = num60 - 4;
        else if (counter < 60.0)     num92 = num60 - 5;
        else if (counter < 216.0)    num92 = 0;
        else if (counter < 286.0)    num92 = (fmod(counter, 12.0) < 8.0) ? num60 - 2 : 0;
        else if (counter < 320.0)    num92 = 0;
        else if (counter < 420.0)    num92 = (fmod(counter, 16.0) < 8.0) ? num60 - 2 : 0;
        if (counter < 70.0)          num93 = 0;
        else if (counter < 160.0)    num93 = (fmod(counter, 16.0) < 8.0) ? num60 - 2 : 0;
        else if (counter < 166.0)    num93 = num60 - 5;
        else if (counter < 186.0)    num93 = num60 - 4;
        else if (counter < 200.0)    num93 = num60 - 5;
        else if (counter < 320.0)    num93 = 0;
        else if (counter < 326.0)    num93 = num60 - 1;
        frame[1] = frame_h * (flag5 ? num92 : num93);
        if (counter >= 420.0)
            counter = 0.0;
        patchlib_field_set_value(f_frame, this, frame);
        patchlib_field_set_value(f_frame_counter, this, &counter);
        return;
    }

    if (v[0] == 0.0f) {
        /* 待机：0 号帧 */
        frame[1] = 0;
        counter = 0.0;
    } else {
        /* 走路节奏照抄原版通用分支：counter += |vx| * 2 + 1，满 6 进一帧，
         * 从 2 号帧循环到 npcFrameCount - ExtraFramesCount。 */
        counter += (double) (fabsf(v[0]) * 2.0f) + 1.0;
        const int walk_start = frame_h * 2;
        if (frame[1] < walk_start)
            frame[1] = walk_start;
        if (counter > 6.0) {
            frame[1] += frame_h;
            counter = 0.0;
        }
        int extra = 0;
        if (patchlib_is_valid(f_extra_frames_count)) {
            patch_handle_t extras = PATCH_NULL;
            patchlib_field_get_value(f_extra_frames_count, NULL, &extras);
            if (patchlib_is_valid(extras) &&
                (size_t) type < patchlib_array_length(extras))
                patchlib_array_at(extras, (size_t) type, &extra);
            if (patchlib_is_valid(extras))
                patchlib_free(extras);
        }
        if (frame[1] / frame_h >= total - extra)
            frame[1] = walk_start;
    }

    patchlib_field_set_value(f_frame, this, frame);
    patchlib_field_set_value(f_frame_counter, this, &counter);
}

/* ------------------------------------------------------------------ */
/* 生成                                                                */
/* ------------------------------------------------------------------ */

/* 玩家 Update_NPCCollision 会做 npcTypeNoAggro[Main.npc[i].type]；
 * 玩家实例可能在 Main.Initialize 之后被重新创建，长度又回到 697。
 * 生成前对本地玩家补一次，避免每帧抛异常导致玩家不能移动。 */
static void ensure_local_player_aggro_array(void) {
    static patch_handle_t f_main = PATCH_NULL, f_players = PATCH_NULL;
    static patch_handle_t f_my = PATCH_NULL, f_no_aggro = PATCH_NULL;
    if (f_main == PATCH_NULL) {
        f_main = patchlib_type_get_type("Terraria", "Main");
        patch_handle_t pcls = patchlib_type_get_type("Terraria", "Player");
        if (patchlib_is_valid(f_main)) {
            f_players = patchlib_type_get_field(f_main, "player");
            f_my = patchlib_type_get_field(f_main, "myPlayer");
        }
        if (patchlib_is_valid(pcls))
            f_no_aggro = patchlib_type_get_field(pcls, "npcTypeNoAggro");
        if (patchlib_is_valid(pcls)) patchlib_free(pcls);
    }
    if (!patchlib_is_valid(f_players) || !patchlib_is_valid(f_my) ||
        !patchlib_is_valid(f_no_aggro))
        return;

    int my = 0;
    patchlib_field_get_value(f_my, NULL, &my);
    patch_handle_t players = PATCH_NULL;
    patchlib_field_get_value(f_players, NULL, &players);
    if (!patchlib_is_valid(players)) return;
    patch_handle_t player = PATCH_NULL;
    if (patchlib_array_at(players, (size_t) my, &player) && player) {
        patch_handle_t arr = PATCH_NULL;
        patchlib_field_get_value(f_no_aggro, player, &arr);
        const int base = terraria_npc_id_get_count();
        const int need = base + (int) tefstd_vector_size(&g_terraria_npc_registry);
        if (patchlib_is_valid(arr)) {
            const size_t len = patchlib_array_length(arr);
            TEKLOG_DEBUG("npc spawn: player npcTypeNoAggro len=%zu (need=%d)",
                         len, need);
            if ((int) len < need) {
                patch_handle_t bigger =
                        patchlib_array_resize(arr, (size_t) need, NULL);
                if (patchlib_is_valid(bigger)) {
                    patchlib_field_set_value(f_no_aggro, player, &bigger);
                    patchlib_free(bigger);
                    TEKLOG_INFO("npc spawn: npcTypeNoAggro grown -> %d", need);
                }
            }
            patchlib_free(arr);
        }
        patchlib_free(player);
    }
    patchlib_free(players);
}

int terraria_npc_manager_drop_item(const int item_id, const float x,
                                  const float y, const int count) {
    if (item_id <= 0) return -1;

    const int stack = count > 0 ? count : 1;

#if defined(__ANDROID__)
    /* 手机端 il2cpp 的 Nullable<Vector2> 走 libffi 时结构体布局不可靠，
     * 会把后面的 modifier / noBroadcast 挤错位，托管侧拿到野指针后崩溃。
     * 改用全标量的旧版重载（PE 独有）：
     *   NewItem(int X, int Y, int Width, int Height, int Type,
     *           int Stack, bool noBroadcast, int pfix, NewItemOwnership) */
    static patch_handle_t m_legacy_new_item = PATCH_NULL;
    if (!patchlib_is_valid(m_legacy_new_item)) {
        patch_handle_t cls = patchlib_type_get_type("Terraria", "Item");
        if (patchlib_is_valid(cls)) {
            /* 9 参有两个重载，用第一个参数名 "X" 挑出旧版 */
            const char *names[9] = {"X", NULL, NULL, NULL, NULL,
                                    NULL, NULL, NULL, NULL};
            patch_handle_t m = patchlib_type_get_method_by_param_names(
                    cls, "NewItem", 9, names);
            if (!patchlib_is_valid(m))
                m = patchlib_type_get_method_by_param_count(cls, "NewItem", 9);
            if (patchlib_is_valid(m)) {
                patch_method_signature_t sig;
                if (patchlib_method_get_signature(m, &sig)) {
                    const patch_type_t *t0 = tefstd_vector_at(&sig.arg_types, 0);
                    const int t0v = t0 ? (int) *t0 : -1;
                    patchlib_method_signature_free(&sig);
                    if (t0v == PATCH_INT32)
                        m_legacy_new_item = m;
                    else
                        TEKLOG_ERROR("npc drop: NewItem(9) arg0 type=%d (want INT32)",
                                     t0v);
                }
            }
            patchlib_free(cls);
        }
        if (!patchlib_is_valid(m_legacy_new_item)) {
            TEKLOG_ERROR("npc drop: legacy Item.NewItem(9) not found");
            return -1;
        }
    }

    int x_arg = (int) x;
    int y_arg = (int) y;
    int width = 0;
    int height = 0;
    int type = item_id;
    int st = stack;
    bool no_broadcast = false;
    int prefix = 0;
    int ownership = 0;  /* NewItemOwnership.None */
    void *args[9] = {&x_arg, &y_arg, &width,      &height,
                     &type,  &st,    &no_broadcast, &prefix, &ownership};
    int result = -1;
    TEKLOG_DEBUG("npc drop: invoke legacy NewItem item=%d x%d at (%d,%d)",
                 item_id, stack, x_arg, y_arg);
    const bool ok = patchlib_method_invoke_args(m_legacy_new_item, PATCH_NULL,
                                                &result, args);
    TEKLOG_INFO("npc drop: item=%d x%d at (%.0f,%.0f) -> ok=%d index=%d", item_id,
                stack, x, y, (int) ok, result);
    return ok ? result : -1;
#else
    static patch_handle_t m_new_item = PATCH_NULL;
    static patch_handle_t src_cls = PATCH_NULL;
    if (!patchlib_is_valid(m_new_item)) {
        patch_handle_t cls = patchlib_type_get_type("Terraria", "Item");
        if (patchlib_is_valid(cls)) {
            /* 用 12 参重载，避免和 9 参 (X,Y,W,H,...) 重载混淆：
             * (IEntitySource, X, Y, W, H, type, stack, noBroadcast,
             *  prefix, NewItemOwnership, Vector2?, NewItemModifier) */
            m_new_item = patchlib_type_get_method_by_param_count(cls, "NewItem", 12);
            patchlib_free(cls);
        }
        if (!patchlib_is_valid(m_new_item)) {
            TEKLOG_ERROR("npc drop: Item.NewItem(12) not found");
            return -1;
        }
    }
    if (!patchlib_is_valid(src_cls)) {
        /* EntitySource_Loot 没有无参构造，用 EntitySource_SpawnNPC（隐式无参） */
        src_cls = patchlib_type_get_type("Terraria.DataStructures",
                                         "EntitySource_SpawnNPC");
        if (!patchlib_is_valid(src_cls)) {
            TEKLOG_ERROR("npc drop: EntitySource_SpawnNPC not found");
            return -1;
        }
    }

    patch_handle_t source = patchlib_type_new_instance(src_cls);
    int xi_arg = (int) x;
    int yi_arg = (int) y;
    int w = 0;
    int h = 0;
    int type = item_id;
    int st = stack;
    bool no_broadcast = false;
    int prefix = 0;
    int ownership = 0;                 /* NewItemOwnership.None */
    unsigned char velocity[16] = {0};  /* Nullable<Vector2> = null */
    void *modifier = NULL;

    void *args[12] = {&source, &xi_arg, &yi_arg, &w,        &h,        &type,
                      &st,     &no_broadcast, &prefix, &ownership, velocity,
                      &modifier};
    int result = -1;
    TEKLOG_DEBUG("npc drop: invoke NewItem(12) item=%d x%d at (%.0f,%.0f)",
                 item_id, stack, x, y);
    const bool ok = patchlib_method_invoke_args(m_new_item, PATCH_NULL, &result, args);
    TEKLOG_INFO("npc drop: item=%d x%d at (%.0f,%.0f) -> ok=%d index=%d", item_id,
                stack, x, y, (int) ok, result);
    if (patchlib_is_valid(source)) patchlib_free(source);
    return ok ? result : -1;
#endif
}

static int npc_spawn_with_target(const int runtime_id, const float x,
                                 const float y, const int target_player) {
    TEKLOG_DEBUG("npc spawn: enter id=%d at (%d,%d)", runtime_id, (int) x, (int) y);
    ensure_local_player_aggro_array();
    resize_player_arrays(g_npc_base,
            g_npc_base + (int) tefstd_vector_size(&g_terraria_npc_registry));
    if (runtime_id < 0)
        return -1;

    static patch_handle_t new_npc = PATCH_NULL;
    static patch_handle_t source_cls = PATCH_NULL;
    if (!patchlib_is_valid(new_npc)) {
        patch_handle_t cls = patchlib_type_get_type("Terraria", "NPC");
        if (patchlib_is_valid(cls)) {
            new_npc = patchlib_type_get_method_by_param_count(cls, "NewNPC", 10);
            patchlib_free(cls);
        }
        if (!patchlib_is_valid(new_npc)) {
            TEKLOG_ERROR("npc spawn: NPC.NewNPC(10) not found");
            return -1;
        }
    }
    if (!patchlib_is_valid(source_cls)) {
        source_cls = patchlib_type_get_type("Terraria.DataStructures",
                                            "EntitySource_SpawnNPC");
        if (!patchlib_is_valid(source_cls)) {
            TEKLOG_ERROR("npc spawn: EntitySource_SpawnNPC not found");
            return -1;
        }
    }

    patch_handle_t source = patchlib_type_new_instance(source_cls);
    int xi = (int) x;
    int yi = (int) y;
    int type = runtime_id;
    int start = 0;
    float ai0 = 0.0f, ai1 = 0.0f, ai2 = 0.0f, ai3 = 0.0f;
    int target = target_player;
    void *args[10] = {&source, &xi, &yi, &type, &start,
                      &ai0, &ai1, &ai2, &ai3, &target};
    int result = -1;
    const bool ok = patchlib_method_invoke_args(new_npc, PATCH_NULL, &result, args);
    TEKLOG_INFO("npc spawn: id=%d at (%d,%d) -> ok=%d index=%d", runtime_id,
                xi, yi, (int) ok, result);

    if (patchlib_is_valid(source)) patchlib_free(source);
    if (!ok)
        return -1;
    return result;
}

int terraria_npc_manager_spawn(const int runtime_id, const float x,
                               const float y) {
    return npc_spawn_with_target(runtime_id, x, y, 255);
}

/* ------------------------------------------------------------------ */
/* 自然生成池                                                          */
/* ------------------------------------------------------------------ */

typedef struct npc_spawn_context_t {
    patch_handle_t player;
    bool day;
    bool surface;
    bool underground;
    bool cavern;
    bool underworld;
    bool desert, snow, jungle, ocean, mushroom;
    bool hallow, corruption, crimson, meteor, dungeon;
} npc_spawn_context_t;

static bool player_zone(patch_handle_t player, const char *name) {
    patch_handle_t cls = patchlib_type_get_type("Terraria", "Player");
    patch_handle_t field = patchlib_is_valid(cls)
            ? patchlib_type_get_field(cls, name) : PATCH_NULL;
    bool value = false;
    if (patchlib_is_valid(field))
        patchlib_field_get_value(field, player, &value);
    patchlib_free(field);
    patchlib_free(cls);
    return value;
}

static bool npc_spawn_conditions_match(const terraria_npc_handle_t *h,
                                       const npc_spawn_context_t *ctx) {
    if (h->spawn_time) {
        const uint32_t current = ctx->day ? TEF_NPC_SPAWN_DAY : TEF_NPC_SPAWN_NIGHT;
        if (!(h->spawn_time & current)) return false;
    }
    if (h->spawn_depth) {
        uint32_t current = 0;
        if (ctx->surface) current |= TEF_NPC_SPAWN_SURFACE;
        if (ctx->underground) current |= TEF_NPC_SPAWN_UNDERGROUND;
        if (ctx->cavern) current |= TEF_NPC_SPAWN_CAVERN;
        if (ctx->underworld) current |= TEF_NPC_SPAWN_UNDERWORLD;
        if (!(h->spawn_depth & current)) return false;
    }
    if (h->spawn_biomes) {
        uint32_t current = 0;
        if (ctx->desert) current |= TEF_NPC_SPAWN_DESERT;
        if (ctx->snow) current |= TEF_NPC_SPAWN_SNOW;
        if (ctx->jungle) current |= TEF_NPC_SPAWN_JUNGLE;
        if (ctx->ocean) current |= TEF_NPC_SPAWN_OCEAN;
        if (ctx->mushroom) current |= TEF_NPC_SPAWN_MUSHROOM;
        if (ctx->hallow) current |= TEF_NPC_SPAWN_HALLOW;
        if (ctx->corruption) current |= TEF_NPC_SPAWN_CORRUPTION;
        if (ctx->crimson) current |= TEF_NPC_SPAWN_CRIMSON;
        if (ctx->meteor) current |= TEF_NPC_SPAWN_METEOR;
        if (ctx->dungeon) current |= TEF_NPC_SPAWN_DUNGEON;
        /* 森林是没有其他基础群系时的默认环境。 */
        if (!current) current = TEF_NPC_SPAWN_FOREST;
        if (!(h->spawn_biomes & current)) return false;
    }
    return !h->npc_ops.can_spawn || h->npc_ops.can_spawn((terraria_npc_handle_t *)h,
                                                          ctx->player);
}

static bool spawn_an_npc_prefix(patch_handle_t this, void **args,
                                const patch_method_signature_t *sig_info,
                                void *result) {
    (void)sig_info; (void)result;
    if (!args || !args[0] || !args[1] || !args[5]) return false;
    int net_mode = 0;
    patchlib_field_get_value(f_sync_net_mode, PATCH_NULL, &net_mode);
    if (net_mode == 1 || tefstd_vector_size(&g_terraria_npc_registry) == 0)
        return false;

    const int target = *(int *)args[5];
    patch_handle_t players = PATCH_NULL;
    patchlib_field_get_value(f_main_players, PATCH_NULL, &players);
    npc_spawn_context_t ctx = {0};
    if (patchlib_is_valid(players) && target >= 0 &&
        (size_t)target < patchlib_array_length(players))
        patchlib_array_at(players, (size_t)target, &ctx.player);
    if (!patchlib_is_valid(ctx.player)) {
        patchlib_free(players);
        return false;
    }
    bool value = false;
    patchlib_field_get_value(f_spawn_day_time, this, &value); ctx.day = value;
    value = false; patchlib_field_get_value(f_spawn_surface, this, &value); ctx.surface = value;
    value = false; patchlib_field_get_value(f_spawn_underground, this, &value); ctx.underground = value;
    value = false; patchlib_field_get_value(f_spawn_cavern, this, &value); ctx.cavern = value;
    value = false; patchlib_field_get_value(f_spawn_ocean, this, &value); ctx.ocean = value;
    ctx.underworld = player_zone(ctx.player, "ZoneUnderworldHeight");
    if (ctx.underworld) { ctx.surface = ctx.underground = ctx.cavern = false; }
    ctx.desert = player_zone(ctx.player, "ZoneDesert");
    ctx.snow = player_zone(ctx.player, "ZoneSnow");
    ctx.jungle = player_zone(ctx.player, "ZoneJungle");
    ctx.ocean = ctx.ocean || player_zone(ctx.player, "ZoneBeach");
    ctx.mushroom = player_zone(ctx.player, "ZoneGlowshroom");
    ctx.hallow = player_zone(ctx.player, "ZoneHallow");
    ctx.corruption = player_zone(ctx.player, "ZoneCorrupt");
    ctx.crimson = player_zone(ctx.player, "ZoneCrimson");
    ctx.meteor = player_zone(ctx.player, "ZoneMeteor");
    ctx.dungeon = player_zone(ctx.player, "ZoneDungeon");

    const size_t count = tefstd_vector_size(&g_terraria_npc_registry);
    bool *eligible = count ? calloc(count, sizeof(bool)) : NULL;
    if (count && !eligible) {
        patchlib_free(ctx.player);
        patchlib_free(players);
        return false;
    }
    float total = 1.0f; /* 原版 SpawnAnNPC 的回退权重。 */
    for (size_t i = 0; i < count; ++i) {
        terraria_npc_handle_t **pp = tefstd_vector_at(&g_terraria_npc_registry, i);
        if (pp && *pp && (*pp)->runtime_id >= 0 && (*pp)->spawn_weight > 0.0f &&
            npc_spawn_conditions_match(*pp, &ctx)) {
            eligible[i] = true;
            total += (*pp)->spawn_weight;
        }
    }
    terraria_npc_handle_t *selected = NULL;
    if (total > 1.0f) {
        patch_handle_t random = PATCH_NULL;
        patchlib_field_get_value(f_main_rand, PATCH_NULL, &random);
        /* Main.rand 是 UnifiedRandom，并不继承 System.Random；必须按实际
         * 声明类型查找 NextDouble，否则 Mono 反射会拒绝该目标实例。 */
        patch_handle_t random_cls = patchlib_type_get_type("Terraria.Utilities", "UnifiedRandom");
        patch_handle_t next_double = patchlib_is_valid(random_cls)
                ? patchlib_type_get_method_by_param_count(random_cls, "NextDouble", 0)
                : PATCH_NULL;
        double roll = 0.0;
        if (patchlib_is_valid(random) && patchlib_is_valid(next_double) &&
            patchlib_method_invoke_args(next_double, random, &roll, NULL)) {
            double cursor = roll * total;
            if (cursor >= 1.0) {
                cursor -= 1.0;
                for (size_t i = 0; i < count; ++i) {
                    terraria_npc_handle_t **pp = tefstd_vector_at(&g_terraria_npc_registry, i);
                    if (!eligible[i]) continue;
                    if (cursor < (*pp)->spawn_weight) { selected = *pp; break; }
                    cursor -= (*pp)->spawn_weight;
                }
            }
        }
        patchlib_free(next_double);
        patchlib_free(random_cls);
        patchlib_free(random);
    }

    bool skip = false;
    if (selected) {
        /* 复用已验证的静态 NPC.NewNPC 路径。Spawner.SpawnNPC 的实例
         * runtime-invoke 在桌面 Mono 上会发生目标类型不匹配；NewNPC 同样
         * 设置 spawnNeedsSyncing，返回 TrySpawnAnNPC 后由原版统一同步。 */
        const int x = *(int *)args[0] * 16 + 8;
        const int y = *(int *)args[1] * 16;
        skip = npc_spawn_with_target(selected->runtime_id, (float)x, (float)y,
                                     target) >= 0;
        if (skip)
            TEKLOG_INFO("npc natural spawn: type=%d target=%d tile=(%d,%d)",
                        selected->runtime_id, target,
                        *(int *)args[0], *(int *)args[1]);
    }
    free(eligible);
    patchlib_free(ctx.player);
    patchlib_free(players);
    return skip;
}

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

void terraria_npc_manager_init(void) {
    tefstd_vector_init(&g_terraria_npc_registry, sizeof(terraria_npc_handle_t *));
    npc_town_init();

    npc_class = patchlib_type_get_type("Terraria", "NPC");
    if (!patchlib_is_valid(npc_class)) {
        TEKLOG_ERROR("npc: Terraria.NPC not found");
        return;
    }

    f_type = patchlib_type_get_field(npc_class, "type");
    f_net_id = patchlib_type_get_field(npc_class, "netID");
    f_life = patchlib_type_get_field(npc_class, "life");
    f_life_max = patchlib_type_get_field(npc_class, "lifeMax");
    f_damage = patchlib_type_get_field(npc_class, "damage");
    f_defense = patchlib_type_get_field(npc_class, "defense");
    f_def_life_max = patchlib_type_get_field(npc_class, "defLifeMax");
    f_def_damage = patchlib_type_get_field(npc_class, "defDamage");
    f_def_defense = patchlib_type_get_field(npc_class, "defDefense");
    f_set_frame_size = patchlib_type_get_field(npc_class, "setFrameSize");
    f_ai_style = patchlib_type_get_field(npc_class, "aiStyle");
    patch_handle_t smoothing_id = patchlib_type_get_type("Terraria.ID", "NPCID");
    if (patchlib_is_valid(smoothing_id)) {
        patch_handle_t sets = patchlib_type_get_inner_type(smoothing_id, "Sets");
        if (patchlib_is_valid(sets)) {
            f_no_smoothing_by_type = patchlib_type_get_field(
                    sets, "NoMultiplayerSmoothingByType");
            patchlib_free(sets);
        }
        patchlib_free(smoothing_id);
    }
#if defined(__ANDROID__)
    if (patchlib_is_valid(f_type)) {
        const size_t off = il2cpp_field_get_offset(f_type);
        if (off > 0) g_npc_type_offset = (int) off;
    }
#endif
    f_active = patchlib_type_get_field(npc_class, "active");
    f_npc_boss = patchlib_type_get_field(npc_class, "boss");
#if defined(__ANDROID__)
    f_npc_hide = patchlib_type_get_field(npc_class, "hide");
    f_npc_behind_tiles = patchlib_type_get_field(npc_class, "behindTiles");
#endif

    patch_handle_t id_cls = patchlib_type_get_type("Terraria.ID", "NPCID");
    if (patchlib_is_valid(id_cls)) {
        npc_id_count = patchlib_type_get_field(id_cls, "Count");
        short c = 0;
        patchlib_field_get_value(npc_id_count, NULL, &c);
        if (c > 0) g_npc_base = c;
        patch_handle_t sets = patchlib_type_get_inner_type(id_cls, "Sets");
        if (patchlib_is_valid(sets)) {
            f_boss_head_textures =
                    patchlib_type_get_field(sets, "BossHeadTextures");
            patchlib_free(sets);
        }
        patchlib_free(id_cls);
    }

    patch_handle_t tex_cls =
            patchlib_type_get_type("Terraria.GameContent", "TextureAssets");
    if (patchlib_is_valid(tex_cls)) {
        f_texture_npc = patchlib_type_get_field(tex_cls, "Npc");
        f_npc_head_boss = patchlib_type_get_field(tex_cls, "NpcHeadBoss");
        patchlib_free(tex_cls);
    }

    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    if (patchlib_is_valid(main_cls)) {
        f_npc_frame_count = patchlib_type_get_field(main_cls, "npcFrameCount");
        f_main_players = patchlib_type_get_field(main_cls, "player");
        f_main_rand = patchlib_type_get_field(main_cls, "rand");
        f_sync_net_mode = patchlib_type_get_field(main_cls, "netMode");
#if defined(__ANDROID__)
        f_main_sprite_batch = patchlib_type_get_field(main_cls, "spriteBatch");
        /* 手机端 screenPosition 是静态属性，不是字段 */
        patch_handle_t sp_prop = patchlib_type_get_property(main_cls, "screenPosition");
        if (patchlib_is_valid(sp_prop)) {
            m_screen_pos_get = patchlib_property_get_get_method(sp_prop);
            patchlib_free(sp_prop);
        }
        f_main_npc_arr = patchlib_type_get_field(main_cls, "npc");
        m_draw_direct = patchlib_type_get_method_by_param_count(
                main_cls, "DrawNPCDirect", 4);
        patch_handle_t draw_npcs = patchlib_type_get_method_by_param_count(
                main_cls, "DrawNPCs", 1);
        if (patchlib_is_valid(draw_npcs) && patchlib_is_valid(m_draw_direct) &&
            patchlib_is_valid(f_main_sprite_batch) &&
            patchlib_is_valid(m_screen_pos_get) &&
            patchlib_is_valid(f_main_npc_arr))
            h_draw_npcs = patchlib_install_prepost_hook(draw_npcs, NULL,
                                                        draw_npcs_postfix);
        TEKLOG_INFO("npc: android DrawNPCs hook=%d drawDirect=%p sb=%p sp=%p arr=%p hide=%p behind=%p",
                    (int) h_draw_npcs, (void *) m_draw_direct,
                    (void *) f_main_sprite_batch, (void *) m_screen_pos_get,
                    (void *) f_main_npc_arr, (void *) f_npc_hide,
                    (void *) f_npc_behind_tiles);
#endif
        patchlib_free(main_cls);
    }

    patch_handle_t spawner_cls = patchlib_type_get_inner_type(npc_class, "Spawner");
    if (patchlib_is_valid(spawner_cls)) {
        f_spawn_day_time = patchlib_type_get_field(spawner_cls, "dayTime");
        f_spawn_surface = patchlib_type_get_field(spawner_cls, "surfaceSpawn");
        f_spawn_underground = patchlib_type_get_field(spawner_cls, "underGround");
        f_spawn_cavern = patchlib_type_get_field(spawner_cls, "deeperThanRockLayer");
        f_spawn_ocean = patchlib_type_get_field(spawner_cls, "isOcean");
        patch_handle_t spawn_an_npc = patchlib_type_get_method_by_param_count(
                spawner_cls, "SpawnAnNPC", 6);
        if (patchlib_is_valid(spawn_an_npc))
            h_spawn_an_npc = patchlib_install_prepost_hook(
                    spawn_an_npc, spawn_an_npc_prefix, NULL);
        patchlib_free(spawn_an_npc);
        patchlib_free(spawner_cls);
        TEKLOG_INFO("npc: natural spawn pool hook=%d", (int)h_spawn_an_npc);
    }

    patch_handle_t set_defaults = patchlib_type_get_method_by_param_count(
            npc_class, "SetDefaults", 2);
    if (patchlib_is_valid(set_defaults)) {
        h_set_defaults = patchlib_install_prepost_hook(set_defaults, NULL,
                                                       set_defaults_postfix);
        TEKLOG_INFO("npc: hooked NPC.SetDefaults (%d)", (int) h_set_defaults);
    } else {
        TEKLOG_ERROR("npc: NPC.SetDefaults(int,NPCSpawnParams) not found");
    }

    patch_handle_t player_cls = patchlib_type_get_type("Terraria", "Player");
    if (patchlib_is_valid(player_cls)) {
        f_player_no_aggro = patchlib_type_get_field(player_cls, "npcTypeNoAggro");
        /* Avoid detouring the very large Player.Update method: Mono crashes
         * while installing that hook on the supported desktop build. */
        patch_handle_t update = patchlib_type_get_method_by_param_count(player_cls, "Update_NPCCollision", 0);
        if (patchlib_is_valid(update))
            h_player_update = patchlib_install_prepost_hook(update, player_update_prefix, NULL);
        TEKLOG_INFO("npc: hooked Player.Update_NPCCollision (%d)", (int) h_player_update);
        patchlib_free(player_cls);
    }

    patch_handle_t trm_cls = patchlib_type_get_type("Terraria.GameContent",
                                                    "TownRoomManager");
    if (patchlib_is_valid(trm_cls)) {
        f_has_room = patchlib_type_get_field(trm_cls, "_hasRoom");
#if defined(__ANDROID__)
        patch_handle_t reset = patchlib_type_get_method_by_param_count(trm_cls, ".ctor", 0);
#else
        patch_handle_t world = patchlib_type_get_type("Terraria", "WorldGen");
        patch_handle_t reset = patchlib_is_valid(world)
                ? patchlib_type_get_method_by_param_count(world, "clearWorld", 0) : PATCH_NULL;
        patchlib_free(world);
#endif
        if (patchlib_is_valid(reset)) {
            h_town_room_reset = patchlib_install_prepost_hook(reset, NULL, town_room_reset_postfix);
            patchlib_free(reset);
        }
        patchlib_free(trm_cls);
    }

    patch_handle_t loot = patchlib_type_get_method_by_param_count(npc_class,
                                                                  "NPCLoot", 0);
    if (patchlib_is_valid(loot)) {
        h_npc_loot = patchlib_install_prepost_hook(
                loot, NULL, npc_loot_postfix);
        TEKLOG_INFO("npc: hooked NPC.NPCLoot (%d)", (int) h_npc_loot);
    }

    patch_handle_t ai = patchlib_type_get_method_by_param_count(npc_class, "AI", 0);
    if (patchlib_is_valid(ai)) {
#if defined(__ANDROID__)
        if (patchlib_install_typed_hook(ai, (void *) npc_ai_detour,
                                        (void **) &g_orig_npc_ai)) {
            TEKLOG_INFO("npc: fast-path typed hook installed for NPC.AI");
        } else {
            h_ai = patchlib_install_prepost_hook(ai, ai_prefix, ai_postfix);
            TEKLOG_INFO("npc: hooked NPC.AI via prepost (%d)", (int) h_ai);
        }
#else
        h_ai = patchlib_install_prepost_hook(ai, ai_prefix, ai_postfix);
        TEKLOG_INFO("npc: hooked NPC.AI (%d)", (int) h_ai);
#endif
    }

    /* 城镇 NPC 朝向/走帧兜底（见 find_frame_postfix）。
     * 必须惰性安装：FindFrame 的 IL 里（死代码）引用了
     * TownNPCProfiles.Instance，hook 安装会强制 JIT 原方法，Mono 对引用
     * 静态字段的代码会提前运行类型构造器 → TownNPCProfiles..cctor 在
     * Main.Assets 创建前执行 → LegacyNPCProfile 构造里 Main.Assets.Request
     * 空引用崩溃。等 Main.Assets 就绪（SetDefaults 后缀里探测）再装。 */

#if defined(__ANDROID__)
    {
        patch_handle_t lang_cls = patchlib_type_get_type("Terraria", "Lang");
        if (patchlib_is_valid(lang_cls)) {
            patch_handle_t get_name = patchlib_type_get_method_by_param_count(
                    lang_cls, "GetNPCName", 1);
            if (patchlib_is_valid(get_name)) {
                h_lang_get_npc_name = patchlib_install_prepost_hook(
                        get_name, lang_get_npc_name_prefix, NULL);
                patchlib_free(get_name);
                TEKLOG_INFO("npc: hooked Lang.GetNPCName (%d)",
                            (int)h_lang_get_npc_name);
            }
            patchlib_free(lang_cls);
        }
    }
#endif

    TEKLOG_INFO("npc: init done (base=%d, custom=%zu)",
                g_npc_base,
                tefstd_vector_size(&g_terraria_npc_registry));
}

/* 惰性安装 FindFrame 钩子（时机说明见 init 末尾注释）。
 * 由 set_defaults_postfix 触发，但第一次 SetDefaults 仍可能早于
 * Main.Assets 赋值（Main..ctor 里才创建），所以先探测 Main.Assets，
 * 未就绪就返回、等下一次 SetDefaults 再试。 */
static void ensure_find_frame_hook(void) {
    if (h_find_frame != PATCH_HOOK_INVALID_ID)
        return;
    static patch_handle_t f_main_assets = PATCH_NULL;
    static bool assets_resolved = false;
    if (!assets_resolved) {
        assets_resolved = true;
        patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
        if (patchlib_is_valid(main_cls)) {
            f_main_assets = patchlib_type_get_field(main_cls, "Assets");
            patchlib_free(main_cls);
        }
    }
    if (patchlib_is_valid(f_main_assets)) {
        patch_handle_t assets = PATCH_NULL;
        patchlib_field_get_value(f_main_assets, NULL, &assets);
        const bool ready = patchlib_is_valid(assets);
        patchlib_free(assets);
        if (!ready)
            return;   /* Main.Assets 还没创建，下次再试 */
    }
    if (g_find_frame_tried)
        return;
    g_find_frame_tried = true;
    patch_handle_t find_frame = patchlib_type_get_method_by_param_count(
            npc_class, "FindFrame", 0);
    if (patchlib_is_valid(find_frame)) {
        h_find_frame = patchlib_install_prepost_hook(find_frame, NULL,
                                                    find_frame_postfix);
        TEKLOG_INFO("npc: hooked NPC.FindFrame (lazy, %d)", (int) h_find_frame);
    } else {
        TEKLOG_ERROR("npc: NPC.FindFrame not found");
    }
    patchlib_free(find_frame);
}

void terraria_npc_manager_destroy(void) {
    npc_town_destroy();
    if (h_spawn_an_npc != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_spawn_an_npc);
        h_spawn_an_npc = PATCH_HOOK_INVALID_ID;
    }
    if (h_set_defaults != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_set_defaults);
        h_set_defaults = PATCH_HOOK_INVALID_ID;
    }
#if defined(__ANDROID__)
    if (h_lang_get_npc_name != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_lang_get_npc_name);
        h_lang_get_npc_name = PATCH_HOOK_INVALID_ID;
    }
    if (h_draw_npcs != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_draw_npcs);
        h_draw_npcs = PATCH_HOOK_INVALID_ID;
    }
#endif
    if (h_npc_loot != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_npc_loot);
        h_npc_loot = PATCH_HOOK_INVALID_ID;
    }
    if (h_town_room_reset != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_town_room_reset);
        h_town_room_reset = PATCH_HOOK_INVALID_ID;
    }
    if (h_player_update != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_player_update);
        h_player_update = PATCH_HOOK_INVALID_ID;
    }
    if (h_find_frame != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_find_frame);
        h_find_frame = PATCH_HOOK_INVALID_ID;
    }
#if defined(__ANDROID__)
    if (g_orig_npc_ai) {
        patch_handle_t ai = patchlib_type_get_method_by_param_count(npc_class, "AI", 0);
        if (patchlib_is_valid(ai)) {
            patchlib_uninstall_typed_hook(ai);
            patchlib_free(ai);
        }
        g_orig_npc_ai = NULL;
    }
#endif
    if (h_ai != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_ai);
        h_ai = PATCH_HOOK_INVALID_ID;
    }
    tefstd_vector_destroy(&g_terraria_npc_registry);
}
