/*******************************************************************************
 * tefkernel - projectile_manager
 *
 * 自定义弹幕（Projectile）：注册 / ID 分配 / 贴图 / SetDefaults / AI 分发。
 * 结构与 item_manager 同构。
 *
 * 设计要点：
 *   · ID：base = ProjectileID.Count（原版数量），runtime_id = base + 注册表下标；
 *     注册表按 (loader, mod, name) 排序后分配，保证客户端/服务端一致。
 *   · 扩容：所有「长度 == ProjectileID.Count、按弹幕 type 索引」的静态表都要扩：
 *     TextureAssets.Projectile[]、ProjectileID.Sets.*、Main.projFrames/projPet/
 *     projHook/projHostile、Player.ownedProjectileCounts[]。
 *     唯一例外是 Projectile.perIDStaticNPCImmunity（uint[Count, MaxNPCs]）：
 *     patchlib 没有扩二维数组第一维的能力，见其处理函数的注释。
 *   · SetDefaults：postfix，给自定义类型的实例套用 Mod 默认值。
 *   · AI：**prefix**（void 方法，桌面加载器不会读返回缓冲），只对自定义类型接管，
 *     返回 true 跳过原版 AI；其余类型立即返回 false 走原版。
 *******************************************************************************/

#include "internal/terraria/content/projectile_manager.h"

#include "internal/log.h"
#include "patchlib/field.h"
#include "patchlib/method.h"
#include "patchlib/struct/array.h"
#include "patchlib/struct/dictionary.h"
#include "patchlib/type.h"
#include "patchlib/il2cpp_api.h"
#include "terraria/asset.h"
#include "terraria/texture2d.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "internal/terraria/entity.h"
#include "terraria/language_manager.h"

/* 桌面端的 hook 句柄在回调返回后会被自动释放，跨回调保存必须浅拷贝；
 * Android 的句柄是持久引用，patchlib_free 为空操作。 */
#if __ANDROID__
#  define TEF_PROJ_HANDLE_PERSIST(h) (h)
#else
#  define TEF_PROJ_HANDLE_PERSIST(h) patchlib_handle_copy(h)
#endif

tefstd_vector_t g_terraria_projectile_registry;

static patch_handle_t projectile_class = PATCH_NULL;
static patch_handle_t f_type = PATCH_NULL;       // Projectile.type (int)
static patch_handle_t f_active = PATCH_NULL;     // Projectile.active (bool)

static patch_handle_t f_proj_name_cache = PATCH_NULL;      // Lang._projectileNameCache

/* Projectile.type 字段偏移（dump.cs 确认实际偏移为 0x64），初始化时尝试通过 IL2CPP API 动态获取 */
static int g_proj_type_offset = 0x64;

static inline int get_projectile_type(void *instance) {
    if (!instance) return -1;
#if defined(__ANDROID__)
    /* Android 的 patch_handle_t 就是对象指针，可以直接按偏移读 */
    if (g_proj_type_offset >= 0) {
        return *(const int *)((const char *)instance + g_proj_type_offset);
    }
#endif
    /* 桌面端是 GCHandle，必须走字段 API 解引用 */
    int type = -1;
    if (patchlib_is_valid(f_type)) {
        patchlib_field_get_value(f_type, instance, &type);
    }
    return type;
}

static patch_handle_t projectile_id_count = PATCH_NULL;   // ProjectileID.Count (short)
static patch_handle_t f_texture_projectile = PATCH_NULL;  // TextureAssets.Projectile

static patch_hook_id_t h_set_defaults = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_ai = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_kill = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_damage = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_strike_npc = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_hurt = PATCH_HOOK_INVALID_ID;
static patch_hook_id_t h_move = PATCH_HOOK_INVALID_ID;
static bool g_ids_assigned = false;

static patch_handle_t f_velocity = PATCH_NULL;  // Projectile.velocity (Vector2)

/* Damage() 可能嵌套（炸弹在 Kill() 里再调 Damage），用浅栈保存当前结算弹幕。 */
#define TEF_MAX_DAMAGE_DEPTH 8
static patch_handle_t g_damage_stack[TEF_MAX_DAMAGE_DEPTH];
static int g_damage_depth = 0;

/* HandleMovement(Vector2) 的碰撞前速度快照。 */
static patch_handle_t g_move_projectile = PATCH_NULL;
static bool g_move_pending = false;
static float g_move_vx = 0.0f;
static float g_move_vy = 0.0f;

/* Player.UpdateProjectileCaches 会做 ownedProjectileCounts[projectile.type]++，
 * 而游戏进入世界时会替换本地玩家实例（拿到的是原版长度的数组）。
 * 生成自定义弹幕时顺手把玩家数组补齐，避免每帧越界（异常会被
 * Main.cs 的 player[i].Update(i) try/catch 吞掉，表现就是"玩家被定格"）。 */
static patch_handle_t f_main_players = PATCH_NULL;  // Main.player (Player[])
static patch_handle_t f_owned_counts = PATCH_NULL;  // Player.ownedProjectileCounts (int[])
static patch_handle_t f_proj_frames = PATCH_NULL;   // Main.projFrames (int[])
static patch_handle_t f_proj_hook = PATCH_NULL;     // Main.projHook (bool[])
static patch_handle_t f_proj_hostile = PATCH_NULL;  // Main.projHostile (bool[])
static patch_handle_t f_ai_style = PATCH_NULL;      // Projectile.aiStyle (int)
static patch_handle_t f_hostile = PATCH_NULL;       // Projectile.hostile (bool)

/* Projectile.perIDStaticNPCImmunity 是按 type 索引的二维表，见
 * clamp_static_immunity_identity()。 */
static patch_handle_t f_per_id_static_immunity = PATCH_NULL;
static patch_handle_t f_uses_id_static = PATCH_NULL;
static patch_handle_t f_immunity_identity = PATCH_NULL;
static bool g_immunity_array_expanded = false;

static void ensure_player_owned_counts(const int new_size) {
    if (!patchlib_is_valid(f_main_players) || !patchlib_is_valid(f_owned_counts))
        return;
    patch_handle_t players = PATCH_NULL;
    patchlib_field_get_value(f_main_players, NULL, &players);
    if (!patchlib_is_valid(players))
        return;

    const size_t n = patchlib_array_length(players);
    int patched = 0;
    for (size_t i = 0; i < n; ++i) {
        patch_handle_t player = PATCH_NULL;
        if (!patchlib_array_at(players, i, &player) || !patchlib_is_valid(player))
            continue;

        patch_handle_t counts = PATCH_NULL;
        patchlib_field_get_value(f_owned_counts, player, &counts);
        if (patchlib_is_valid(counts) &&
            patchlib_array_length(counts) < (size_t) new_size) {
            patch_handle_t bigger =
                    patchlib_array_resize(counts, (size_t) new_size, NULL);
            if (patchlib_is_valid(bigger)) {
                patchlib_field_set_value(f_owned_counts, player, &bigger);
                patched++;
                patchlib_free(bigger);
            } else {
                TEKLOG_ERROR("projectile: ownedProjectileCounts resize 失败 (player %zu)", i);
            }
        }
        if (patchlib_is_valid(counts))
            patchlib_free(counts);
        patchlib_free(player);
    }
    patchlib_free(players);

    if (patched > 0)
        TEKLOG_INFO("projectile: ownedProjectileCounts 补齐 %d 个玩家 -> %d",
                    patched, new_size);
}

/* ------------------------------------------------------------------ */
/* 注册表                                                              */
/* ------------------------------------------------------------------ */

static int compare_projectile(const void *a, const void *b) {
    const terraria_projectile_handle_t *pa =
            *(const terraria_projectile_handle_t **) a;
    const terraria_projectile_handle_t *pb =
            *(const terraria_projectile_handle_t **) b;

    int cmp = strcmp(pa->parent_modloader_id, pb->parent_modloader_id);
    if (cmp != 0) return cmp;
    cmp = strcmp(pa->parent_id, pb->parent_id);
    if (cmp != 0) return cmp;
    return strcmp(pa->internal_name, pb->internal_name);
}

bool terraria_projectile_manager_register_projectile(
        terraria_projectile_handle_t *projectile_handle) {
    if (!projectile_handle || !projectile_handle->parent_modloader_id ||
        !projectile_handle->parent_id || !projectile_handle->internal_name)
        return false;

    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_projectile_handle_t **existing =
                tefstd_vector_at(&g_terraria_projectile_registry, i);
        if (!existing || !*existing)
            continue;
        if (strcmp((*existing)->parent_modloader_id,
                   projectile_handle->parent_modloader_id) == 0 &&
            strcmp((*existing)->parent_id, projectile_handle->parent_id) == 0 &&
            strcmp((*existing)->internal_name,
                   projectile_handle->internal_name) == 0) {
            TEKLOG_ERROR("duplicate projectile registration rejected: %s.%s",
                         projectile_handle->parent_id,
                         projectile_handle->internal_name);
            return false;
        }
    }

    if (g_ids_assigned) {
        TEKLOG_WARN("projectile registered after IDs assigned: %s.%s "
                    "(runtime_id stays -1 until re-init)",
                    projectile_handle->parent_id,
                    projectile_handle->internal_name);
    }

    return tefstd_vector_push_back(&g_terraria_projectile_registry,
                                   &projectile_handle);
}

bool terraria_projectile_manager_unregister_projectile_by_id(
        const int runtime_id) {
    if (runtime_id < 0)
        return false;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_projectile_handle_t **pp =
                tefstd_vector_at(&g_terraria_projectile_registry, i);
        if (!pp || !*pp)
            continue;
        if ((*pp)->runtime_id == runtime_id) {
            const bool removed =
                    tefstd_vector_erase(&g_terraria_projectile_registry, i, NULL);
            if (removed)
                terraria_projectile_manager_assign_ids(
                        terraria_projectile_id_get_count());
            return removed;
        }
    }
    return false;
}

bool terraria_projectile_manager_unregister_projectile(
        terraria_projectile_handle_t *projectile_handle) {
    if (!projectile_handle)
        return false;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_projectile_handle_t **pp =
                tefstd_vector_at(&g_terraria_projectile_registry, i);
        if (!pp || *pp != projectile_handle)
            continue;
        const bool removed =
                tefstd_vector_erase(&g_terraria_projectile_registry, i, NULL);
        if (removed && g_ids_assigned)
            terraria_projectile_manager_assign_ids(
                    terraria_projectile_id_get_count());
        return removed;
    }
    return false;
}

bool terraria_projectile_manager_assign_ids(const int base_id) {
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    if (count == 0) {
        g_ids_assigned = true;
        return true;
    }
    terraria_projectile_handle_t **items = g_terraria_projectile_registry.data;
    qsort(items, count, sizeof(terraria_projectile_handle_t *),
          compare_projectile);
    for (size_t i = 0; i < count; ++i)
        items[i]->runtime_id = base_id + (int) i;
    g_ids_assigned = true;
    return true;
}

static int g_projectile_base_count = 0;

int terraria_projectile_id_get_count() {
    if (g_projectile_base_count > 0)
        return g_projectile_base_count;
    short count = 0;
    if (patchlib_is_valid(projectile_id_count)) {
        patchlib_field_get_value(projectile_id_count, NULL, &count);
        if (count > 0)
            g_projectile_base_count = count;
    }
    return count;
}

terraria_projectile_handle_t *terraria_projectile_manager_get_projectile(
        const int runtime_id) {
    const int base = terraria_projectile_id_get_count();
    const int nid = runtime_id - base;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    if (nid < 0 || nid >= (int) count)
        return NULL;
    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    return pp ? *pp : NULL;
}

tefstd_vector_t *terraria_projectile_manager_get_projectiles() {
    return &g_terraria_projectile_registry;
}

terraria_projectile_handle_t *terraria_projectile_manager_find_projectile(
        const char *loader, const char *mod, const char *name) {
    if (!loader || !mod || !name)
        return NULL;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_projectile_handle_t **pp =
                tefstd_vector_at(&g_terraria_projectile_registry, i);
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
/* 扩容                                                                */
/* ------------------------------------------------------------------ */

/* 用原数组里出现次数最多的元素填充新槽位。
 * ProjectileID.Sets 里不少集合有非 0 默认值（TrailCacheLength=10、
 * TrailWidth、IDStaticNPCHitCooldown 等），array_resize 只会清零。 */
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

/* ProjectileID.Sets.Factory._size 是 SetFactory 创建新集合时使用的长度，
 * 不会随 Sets 里的静态数组一起扩到 ProjectileID.Count + custom，
 * Mod 用 Factory.Create*Set 自建集合时仍只有基础长度。 */
static void resize_projectile_set_factory(const int new_size) {
    patch_handle_t pid = patchlib_type_get_type("Terraria.ID", "ProjectileID");
    if (!patchlib_is_valid(pid)) return;
    patch_handle_t sets = patchlib_type_get_inner_type(pid, "Sets");
    patchlib_free(pid);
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
    TEKLOG_INFO("projectile resize: ProjectileID.Sets.Factory._size -> %d",
                new_size);
}

/* 把某个"按 ProjectileID 索引"的静态数组扩到 new_size（长度必须等于 base 才动）。
 * modal = 用原数组众数填充新槽（ProjectileID.Sets 的默认值大多不是 0）；
 * fill_with_int = 用固定 int 填充新槽（Main.projFrames 必须 >= 1）。 */
static void resize_static_array(patch_handle_t field, const char *name,
                                const int base, const int new_size,
                                const bool modal, const int int_fill,
                                const bool fill_with_int) {
    if (!patchlib_is_valid(field)) {
        TEKLOG_WARN("projectile resize: field %s not found", name ? name : "?");
        return;
    }
    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(field, NULL, &array);
    if (!patchlib_is_valid(array)) {
        TEKLOG_DEBUG("projectile resize: %s is null, skip", name ? name : "?");
        return;
    }
    const size_t len = patchlib_array_length(array);
    if (len + 8 < (size_t) base || len >= (size_t) new_size) {
        TEKLOG_DEBUG("projectile resize: %s len=%zu != base=%d, skip",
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
        TEKLOG_INFO("projectile resize: %s %zu -> %d", name ? name : "?", len,
                    new_size);
        patchlib_free(bigger);
    } else {
        TEKLOG_ERROR("projectile resize: %s resize failed", name ? name : "?");
    }
    patchlib_free(array);
}

void terraria_projectile_manager_resize() {
    const size_t custom = tefstd_vector_size(&g_terraria_projectile_registry);
    if (custom == 0)
        return;
    const int base = terraria_projectile_id_get_count();
    if (base <= 0)
        return;
    const int new_size = base + (int) custom;

    /* perIDStaticNPCImmunity 是二维 uint[Count, MaxNPCs]，扩第一维。
     * 三维及以上数组不适用 patchlib_array_resize_dimension。 */
    if (patchlib_is_valid(f_per_id_static_immunity)) {
        patch_handle_t immunity = PATCH_NULL;
        patchlib_field_get_value(f_per_id_static_immunity, NULL, &immunity);
        if (patchlib_is_valid(immunity)) {
            patch_handle_t expanded = patchlib_array_resize_dimension(
                    immunity, 0, (size_t)new_size, NULL);
            if (patchlib_is_valid(expanded)) {
                patchlib_field_set_value(f_per_id_static_immunity, NULL, &expanded);
                g_immunity_array_expanded = true;
                TEKLOG_INFO("projectile resize: perIDStaticNPCImmunity 第一维 -> %d",
                            new_size);
            }
        }
        /* 多维数组句柄由运行时持有；此处不释放，避免旧版 GCHandle
         * 在静态字段替换后被重复回收。 */
    }

    /* 1) TextureAssets.Projectile[]
     *    引用数组不做众数填充：array_at 取到的是借用句柄（每个元素一个新
     *    GCHandle），跨到 resize 里既不会命中同一个 key，也不会被释放；
     *    新槽留 null，稍后 init_texture2d() 会写入扩展贴图/占位图。
     *    （与 npc_manager 对 TextureAssets.Npc 的处理一致。） */
    resize_static_array(f_texture_projectile, "TextureAssets.Projectile", base,
                        new_size, false, 0, false);

    /* 2) ProjectileID.Sets.* */
    patch_handle_t id_cls = patchlib_type_get_type("Terraria.ID", "ProjectileID");
    if (!patchlib_is_valid(id_cls)) {
        TEKLOG_ERROR("projectile resize: ProjectileID not found");
        return;
    }
    patch_handle_t sets = patchlib_type_get_inner_type(id_cls, "Sets");
    patchlib_free(id_cls);
    if (!patchlib_is_valid(sets)) {
        TEKLOG_ERROR("projectile resize: ProjectileID+Sets not found");
        return;
    }

    tefstd_vector_t fields;
    tefstd_vector_init(&fields, sizeof(patch_handle_t));
    patchlib_type_get_fields(sets, false, &fields);
    int resized = 0;
    for (size_t i = 0; i < fields.size; ++i) {
        patch_handle_t field = *(patch_handle_t *) tefstd_vector_at(&fields, i);
        if (!patchlib_is_valid(field)) {
            continue;
        }
        const char *name = patchlib_field_get_name(field);

        // ProjectileID.Sets 里有 public const int（如 FixedDamageForRockets = 60）
        // 这种"字段"不是数组；直接当句柄用会读 60+偏移，fault 0x8c。
        if (!patchlib_field_is_static(field) || patchlib_field_is_const(field)) {
            TEKLOG_DEBUG("projectile resize: skip const/non-static %s",
                         name ? name : "?");
            patchlib_free(field);
            continue;
        }

        if (name && (strcmp(name, "Factory") == 0 ||
                     strcmp(name, "Count") == 0)) {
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
                TEKLOG_ERROR("projectile resize: %s (%zu -> %d) 失败",
                             name ? name : "?", len, new_size);
            }
        } else {
            TEKLOG_DEBUG("projectile resize: %s len=%zu != base=%d，跳过",
                         name ? name : "?", len, base);
        }
        patchlib_free(array);
        patchlib_free(field);
    }
    tefstd_vector_destroy(&fields);
    /* 2.5) ProjectileID.Sets.Factory._size 也要扩，否则 Mod 用 Factory 自建
     * 按 type 索引的集合时长度仍停留在原版 Count。 */
    resize_projectile_set_factory(new_size);
    patchlib_free(sets);
    TEKLOG_INFO("projectile resize: %d set array(s) resized (base=%d -> %d)",
                resized, base, new_size);

    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    if (!patchlib_is_valid(main_cls)) {
        TEKLOG_ERROR("projectile resize: Main not found");
        return;
    }

    /* 3) Main 上按弹幕 type 索引的静态表
     *    Projectile.Draw 会直接读 Main.projPet[type] / Main.projFrames[type]，
     *    Item.CheckItemUse 会读 Main.projHook[shoot]，不扩容会越界。
     *
     *    projFrames 必须显式填 1：扩容发生在 Main.Initialize 的 prefix，此时
     *    Initialize_TileAndNPCData1 还没把原版槽位刷成 1（数组全是 0），
     *    众数填充会把新槽填成 0；而绘制里是 Height / projFrames[type]，
     *    0 会直接 DivideByZeroException。 */
    static const char *main_fields[] = {
            "projFrames", "projPet", "projHook", "projHostile"};
    for (size_t i = 0; i < sizeof(main_fields) / sizeof(main_fields[0]); ++i) {
        patch_handle_t field = patchlib_type_get_field(main_cls, main_fields[i]);
        if (!patchlib_is_valid(field))
            continue;
        if (i == 0 && !patchlib_is_valid(f_proj_frames))
            f_proj_frames = field;   /* 保留句柄给帧图写入用 */
        else if (i == 2 && !patchlib_is_valid(f_proj_hook))
            f_proj_hook = field;
        else if (i == 3 && !patchlib_is_valid(f_proj_hostile))
            f_proj_hostile = field;
        if (i == 0)
            resize_static_array(field, main_fields[i], base, new_size, false, 1,
                                true);
        else
            resize_static_array(field, main_fields[i], base, new_size, true, 0,
                                false);
        if (!((i == 0 && f_proj_frames == field) ||
              (i == 2 && f_proj_hook == field) ||
              (i == 3 && f_proj_hostile == field)))
            patchlib_free(field);
    }

    /* 4) Player.ownedProjectileCounts（Player.Update 里按 projectile.type 自增） */
    patch_handle_t player_cls = patchlib_type_get_type("Terraria", "Player");
    patch_handle_t f_owned = PATCH_NULL;
    patch_handle_t f_players = PATCH_NULL;
    if (patchlib_is_valid(player_cls))
        f_owned = patchlib_type_get_field(player_cls, "ownedProjectileCounts");
    f_players = patchlib_type_get_field(main_cls, "player");

    if (patchlib_is_valid(f_owned) && patchlib_is_valid(f_players)) {
        patch_handle_t players = PATCH_NULL;
        patchlib_field_get_value(f_players, NULL, &players);
        if (patchlib_is_valid(players)) {
            const size_t n = patchlib_array_length(players);
            int patched = 0;
            for (size_t i = 0; i < n; ++i) {
                patch_handle_t player = PATCH_NULL;
                if (!patchlib_array_at(players, i, &player) || !player)
                    continue;
                patch_handle_t counts = PATCH_NULL;
                patchlib_field_get_value(f_owned, player, &counts);
                if (counts &&
                    patchlib_array_length(counts) == (size_t) base) {
                    patch_handle_t bigger = patchlib_array_resize(
                            counts, (size_t) new_size, NULL);
                    if (patchlib_is_valid(bigger)) {
                        patchlib_field_set_value(f_owned, player, &bigger);
                        patched++;
                    }
                }
                if (patchlib_is_valid(counts))
                    patchlib_free(counts);
                patchlib_free(player);
            }
            patchlib_free(players);
            TEKLOG_INFO("projectile resize: ownedProjectileCounts %d/%zu players",
                        patched, n);
        }
    } else {
        TEKLOG_WARN("projectile resize: ownedProjectileCounts handles unavailable");
    }
    if (patchlib_is_valid(f_owned))
        patchlib_free(f_owned);
    if (patchlib_is_valid(f_players))
        patchlib_free(f_players);
    if (patchlib_is_valid(player_cls))
        patchlib_free(player_cls);
    patchlib_free(main_cls);
}

/* ------------------------------------------------------------------ */
/* 贴图                                                                */
/* ------------------------------------------------------------------ */

static patch_handle_t make_placeholder_texture() {
    const int SIZE = 32;
    const size_t DATA = (size_t) SIZE * SIZE * 4;
    uint8_t *px = malloc(DATA);
    if (!px)
        return PATCH_NULL;
    for (int y = 0; y < SIZE; ++y) {
        for (int x = 0; x < SIZE; ++x) {
            uint8_t *p = px + ((size_t) y * SIZE + x) * 4;
            /* 紫色方块 + 简单描边，避免"什么都不画" */
            const bool border = (x < 2 || y < 2 || x >= SIZE - 2 || y >= SIZE - 2);
            p[0] = border ? 40 : 190;
            p[1] = border ? 20 : 90;
            p[2] = border ? 60 : 230;
            p[3] = 255;
        }
    }
    patch_handle_t tex = terraria_texture2d_create(
            SIZE, SIZE, TEXTURE_FORMAT_RGBA32, px, DATA);
    free(px);
    if (!patchlib_is_valid(tex))
        return PATCH_NULL;

    /* TextureAssets.Projectile[] 的元素是 Asset<Texture2D>，必须包一层，
     * 否则游戏读 .Value 时拿到的是 Texture2D 对象 → 画不出来（或崩）。 */
    patch_handle_t tex_type = terraria_texture2d_get_class();
    patch_handle_t asset = terraria_asset_create(tex_type, tex);
    if (patchlib_is_valid(tex_type))
        patchlib_free(tex_type);
    if (patchlib_is_valid(tex))
        patchlib_free(tex);
    return asset;
}

void terraria_projectile_manager_init_texture2d() {
    const size_t custom = tefstd_vector_size(&g_terraria_projectile_registry);
    if (custom == 0 || !patchlib_is_valid(f_texture_projectile))
        return;

    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(f_texture_projectile, NULL, &array);
    if (!patchlib_is_valid(array))
        return;
    const size_t len = patchlib_array_length(array);
    const int base = terraria_projectile_id_get_count();

    patch_handle_t placeholder = PATCH_NULL;
    int done = 0;
    for (size_t i = 0; i < custom; ++i) {
        terraria_projectile_handle_t **pp =
                tefstd_vector_at(&g_terraria_projectile_registry, i);
        if (!pp || !*pp)
            continue;
        terraria_projectile_handle_t *h = *pp;
        if (h->runtime_id < 0 || (size_t) h->runtime_id >= len)
            continue;

        patch_handle_t tex = PATCH_NULL;
        if (h->projectile_ops.get_texture)
            tex = h->projectile_ops.get_texture(h);
        if (!patchlib_is_valid(tex)) {
            if (!patchlib_is_valid(placeholder)) {
                placeholder = make_placeholder_texture();
                if (!patchlib_is_valid(placeholder))
                    break;
            }
            tex = placeholder;
        }
        patchlib_array_set(array, (size_t) h->runtime_id, &tex);
        /* tex 写进引擎数组后不要再 free（桌面 GCHandle 语义） */
        done++;
    }
    patchlib_free(array);
    TEKLOG_INFO("projectile textures: %d set (base=%d)", done, base);
}

static patch_handle_t expand_proj_name_cache(patch_handle_t field,
                                             patch_handle_t element_type,
                                             const int base, const int extra) {
    if (field == PATCH_NULL || element_type == PATCH_NULL || extra <= 0)
        return PATCH_NULL;

    patch_handle_t old_arr = PATCH_NULL;
    patchlib_field_get_value(field, PATCH_NULL, &old_arr);
    if (old_arr == PATCH_NULL)
        return PATCH_NULL;

    const size_t old_len = patchlib_array_length(old_arr);
    const size_t new_len = (size_t) base + (size_t) extra;
    if (new_len <= old_len) {
        patchlib_free(old_arr);
        return PATCH_NULL;   /* 已够大，不重复扩容 */
    }

    patch_handle_t new_arr = patchlib_array_create(new_len, element_type);
    if (new_arr == PATCH_NULL) {
        patchlib_free(old_arr);
        return PATCH_NULL;
    }

    for (size_t i = 0; i < old_len; ++i) {
        patch_handle_t elem = PATCH_NULL;
        if (patchlib_array_at(old_arr, i, &elem) && elem != PATCH_NULL) {
            patchlib_array_set(new_arr, i, &elem);
            patchlib_free(elem);
        }
    }

    patchlib_field_set_value(field, PATCH_NULL, &new_arr);
    patchlib_free(old_arr);
    return new_arr;
}

void terraria_projectile_manager_init_localized_text(void) {
    const int base = terraria_projectile_id_get_count();
    const int custom_count = (int) tefstd_vector_size(&g_terraria_projectile_registry);
    if (custom_count <= 0 || base <= 0)
        return;

    patch_handle_t localized_text_cls =
            patchlib_type_get_type("Terraria.Localization", "LocalizedText");
    if (localized_text_cls == PATCH_NULL) {
        TEKLOG_WARN("projectile l10n: LocalizedText type not found");
        return;
    }

    patch_handle_t name_cache = expand_proj_name_cache(
            f_proj_name_cache, localized_text_cls, base, custom_count);
    patchlib_free(localized_text_cls);

    if (name_cache == PATCH_NULL) {
        TEKLOG_WARN("projectile l10n: expand _projectileNameCache failed");
        return;
    }

    for (int i = 0; i < custom_count; ++i) {
        terraria_projectile_handle_t **pp =
                tefstd_vector_at(&g_terraria_projectile_registry, (size_t) i);
        if (!pp || !*pp)
            continue;
        terraria_projectile_handle_t *h = *pp;
        const int target_index = base + i;

        char *key = terraria_entity_make_key(TEF_ENTITY(h), "proj_name");
        if (!key)
            continue;

        patch_handle_t lt = terraria_language_manager_get_localized_text(key);
        if (patchlib_is_valid(lt))
            patchlib_array_set(name_cache, target_index, &lt);
        patchlib_free(lt);
        free(key);
    }

    patchlib_free(name_cache);
    TEKLOG_INFO("projectile l10n: %d custom projectiles localized (base=%d)",
                custom_count, base);
}

/* ------------------------------------------------------------------ */
/* 钩子                                                                */
/* ------------------------------------------------------------------ */

/**
 * 自定义弹幕的 ai / localAI 数组在部分平台（对象池/未初始化分配）上可能是空的。
 * 原版 AI 一进来就会读写 ai[]，空指针会直接抛异常，所以必须在 SetDefaults
 * 阶段就把数组补出来（与具体扩展无关，属于内核职责）。
 */
static void ensure_projectile_ai_arrays(patch_handle_t inst) {
    static patch_handle_t f_ai = PATCH_NULL;
    static patch_handle_t f_local_ai = PATCH_NULL;
    static patch_handle_t f_max_ai = PATCH_NULL;
    static bool resolved = false;

    if (!resolved) {
        resolved = true;
        patch_handle_t cls = patchlib_type_get_type("Terraria", "Projectile");
        if (patchlib_is_valid(cls)) {
            f_ai = patchlib_type_get_field(cls, "ai");
            f_local_ai = patchlib_type_get_field(cls, "localAI");
            f_max_ai = patchlib_type_get_field(cls, "maxAI");
            patchlib_free(cls);
        }
    }

    if (!patchlib_is_valid(f_ai) || !patchlib_is_valid(f_local_ai))
        return;

    /* PE 的 ai / localAI 是 12 字节内联结构（Float_FixedArray_3），
     * 不是 float[]；往里写托管数组指针会破坏 ai[0]/ai[1]。 */
    if (patchlib_field_get_type(f_ai) != PATCH_OBJECT)
        return;

    int n = 3;
    if (patchlib_is_valid(f_max_ai))
        patchlib_field_get_value(f_max_ai, NULL, &n);
    if (n < 1) n = 3;

    patch_handle_t float_type = patchlib_get_basic_type(PATCH_FLOAT);
    if (!patchlib_is_valid(float_type))
        return;

    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_ai, inst, &arr);
    if (!patchlib_is_valid(arr)) {
        arr = patchlib_array_create((size_t) n, float_type);
        if (patchlib_is_valid(arr))
            patchlib_field_set_value(f_ai, inst, &arr);
    }

    arr = PATCH_NULL;
    patchlib_field_get_value(f_local_ai, inst, &arr);
    if (!patchlib_is_valid(arr)) {
        arr = patchlib_array_create((size_t) n, float_type);
        if (patchlib_is_valid(arr))
            patchlib_field_set_value(f_local_ai, inst, &arr);
    }
}

/**
 * perIDStaticNPCImmunity 是 `uint[ProjectileID.Count, InitData.MaxNPCs]`，
 * 第一维按弹幕 type 索引（Projectile.SetDefaults 里 immunityIdentity = type，
 * Damage_PVE / Damage_PVE_Inner 用 immunityIdentity 取行）。
 *
 * 扩容失败时保留 0 号行兜底，兼容旧版 tefloader。
 *
 * 如果扩展打开了 usesIDStaticNPCImmunity，自定义 type 一命中就会用越界下标取行
 * → IndexOutOfRangeException（伤害结算中断）。这里做退化处理：把自定义 type 的
 * 身份收回 0 号行。原版 type 0（None）永远不会产生弹幕，该行在游戏里是空的，
 * 所以不会污染原版弹幕；同一自定义 type 的多个实例仍然共享静态免疫（与原语义
 * 一致），代价只是不同自定义 type 之间不再分组。
 *
 */
static void clamp_static_immunity_identity(patch_handle_t inst) {
    if (!inst || !patchlib_is_valid(f_immunity_identity) ||
        !patchlib_is_valid(f_uses_id_static))
        return;
    if (g_immunity_array_expanded)
        return;
    bool uses_static = false;
    patchlib_field_get_value(f_uses_id_static, inst, &uses_static);
    if (!uses_static)
        return;
    int identity = 0;
    patchlib_field_get_value(f_immunity_identity, inst, &identity);
    const int base = terraria_projectile_id_get_count();
    if (base > 0 && identity >= base) {
        const int fallback = 0;
        patchlib_field_set_value(f_immunity_identity, inst, (void *)&fallback);
    }
}

static void set_defaults_postfix(patch_handle_t this, void **args, void *result,
                                 const patch_method_signature_t *sig_info) {
    (void) result;
    (void) sig_info;
    if (!this || !args || !args[0] || !patchlib_is_valid(f_type))
        return;
    const int type = *(int *) args[0];
    const int base = terraria_projectile_id_get_count();
    const int nid = type - base;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    if (nid < 0 || nid >= (int) count)
        return;

    /* SetDefaults 内部可能清空/改写 type，强制恢复 */
    int current_type = 0;
    patchlib_field_get_value(f_type, this, &current_type);
    if (current_type != type)
        TEKLOG_WARN("projectile SetDefaults 改写了 type：%d -> %d，已恢复",
                    type, current_type);
    patchlib_field_set_value(f_type, this, args[0]);
    TEKLOG_INFO("projectile set_defaults_postfix: custom nid=%d, applying defaults",
                nid);

    /* 原版 SetDefaults 末尾的 else 分支会把未知类型置为 active=false，
     * 自定义弹幕必须在这里重新激活，否则创建后立即失活（不更新、不绘制）。 */
    const bool active = true;
    patchlib_field_set_value(f_active, this, (void *) &active);

    /* ai / localAI 若为空，原版 AI 一进来就会空指针，这里提前补好 */
    ensure_projectile_ai_arrays(this);

    /* 帧图：Main.projFrames[type] 必须 >= 1（绘制里是 Height / projFrames[type]）。
     * 声明了帧数就按声明写，否则写 1 = 单帧整图。 */
    {
        terraria_projectile_handle_t **fp =
                tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
        if (fp && *fp && patchlib_is_valid(f_proj_frames)) {
            patch_handle_t arr = PATCH_NULL;
            patchlib_field_get_value(f_proj_frames, NULL, &arr);
            if (patchlib_is_valid(arr) &&
                (size_t) type < patchlib_array_length(arr)) {
                int frames = (*fp)->frames > 0 ? (*fp)->frames : 1;
                patchlib_array_set(arr, (size_t) type, &frames);
            }
            if (patchlib_is_valid(arr))
                patchlib_free(arr);
        }
    }

    /* 玩家侧缓存：ownedProjectileCounts 会被 Player.UpdateProjectileCaches
     * 按弹幕 type 索引，进入世界后玩家实例可能已换，这里按需补齐。 */
    ensure_player_owned_counts(base + (int) count);

    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    if (pp && *pp && (*pp)->projectile_ops.set_defaults)
        (*pp)->projectile_ops.set_defaults(*pp, this);

    /* Main.Initialize 只遍历原版 ProjectileID.Count。按自定义默认值补上
     * 同等的静态分类，供钩爪识别与联机敌对弹幕校验使用。 */
    int ai_style = 0;
    bool hostile = false;
    if (patchlib_is_valid(f_ai_style))
        patchlib_field_get_value(f_ai_style, this, &ai_style);
    if (patchlib_is_valid(f_hostile))
        patchlib_field_get_value(f_hostile, this, &hostile);
    patch_handle_t classification = PATCH_NULL;
    if (ai_style == 7 && patchlib_is_valid(f_proj_hook)) {
        patchlib_field_get_value(f_proj_hook, PATCH_NULL, &classification);
        if (patchlib_is_valid(classification) &&
            (size_t) type < patchlib_array_length(classification)) {
            const bool value = true;
            patchlib_array_set(classification, (size_t) type, (void *) &value);
        }
        if (patchlib_is_valid(classification))
            patchlib_free(classification);
    }
    classification = PATCH_NULL;
    if (hostile && patchlib_is_valid(f_proj_hostile)) {
        patchlib_field_get_value(f_proj_hostile, PATCH_NULL, &classification);
        if (patchlib_is_valid(classification) &&
            (size_t) type < patchlib_array_length(classification)) {
            const bool value = true;
            patchlib_array_set(classification, (size_t) type, (void *) &value);
        }
        if (patchlib_is_valid(classification))
            patchlib_free(classification);
    }

    /* 扩展可能在 set_defaults 里打开 usesIDStaticNPCImmunity / 改写
     * immunityIdentity，这里（回调之后）再兜一次（见函数注释）。 */
    clamp_static_immunity_identity(this);

}

#if defined(__ANDROID__)
typedef void (*projectile_ai_fn)(void *this);
static projectile_ai_fn g_orig_projectile_ai = NULL;

static void projectile_ai_detour(void *this) {
    if (!this) return;
    const int type = get_projectile_type(this);
    const int base = terraria_projectile_id_get_count();
    const int nid = type - base;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);

    if (nid < 0 || nid >= (int) count) {
        /* 原版弹幕：超快速旁路，直接调用原函数 */
        g_orig_projectile_ai(this);
        return;
    }

    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    if (!pp || !*pp) {
        g_orig_projectile_ai(this);
        return;
    }
    terraria_projectile_handle_t *h = *pp;
    if (h->no_ai_hook || !h->projectile_ops.ai) {
        g_orig_projectile_ai(this);
        return;
    }

    if (h->ai_after_vanilla) {
        g_orig_projectile_ai(this);
        h->projectile_ops.ai(h, this);
        return;
    }

    h->projectile_ops.ai(h, this);
}
#endif

static bool ai_prefix(patch_handle_t this, void **args,
                      const patch_method_signature_t *sig_info, void *result) {
    (void) args;
    (void) sig_info;
    (void) result;
    if (!this)
        return false;

    const int type = get_projectile_type(this);
    const int base = terraria_projectile_id_get_count();
    const int nid = type - base;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);

    if (nid < 0 || nid >= (int) count)
        return false; /* 原版弹幕：走原版 AI */

    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    if (!pp || !*pp)
        return false;
    terraria_projectile_handle_t *h = *pp;
    if (h->no_ai_hook || !h->projectile_ops.ai)
        return false; /* 沿用原版 aiStyle */

    if (h->ai_after_vanilla)
        return false; /* 先让原版 AI 跑完，ai_postfix 再调用扩展回调 */

    h->projectile_ops.ai(h, this);
    return true; /* 跳过原版 AI */
}

/**
 * 后置 AI 钩子：只处理 ai_after_vanilla 模式。
 * 原版 Projectile.AI()（aiStyle）已经执行完毕，这里再调扩展注册的回调，
 * 扩展只需补充 vanilla 没有的行为（拾取、Buff、额外重力等）。
 */
static void kill_postfix(patch_handle_t this, void **args, void *result,
                         const patch_method_signature_t *sig_info) {
    (void) args; (void) result; (void) sig_info;
    if (!this) return;

    const int type = get_projectile_type(this);
    const int nid = type - terraria_projectile_id_get_count();
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    if (nid < 0 || nid >= (int) count) return;

    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    if (!pp || !*pp) return;
    terraria_projectile_handle_t *h = *pp;
    if (h->projectile_ops.on_kill) h->projectile_ops.on_kill(h, this);
}

/* 由「当前结算中的弹幕」找到自定义句柄；非自定义返回 NULL */
static terraria_projectile_handle_t *custom_projectile_from(patch_handle_t proj) {
    if (!proj) return NULL;

    const int type = get_projectile_type(proj);
    const int nid = type - terraria_projectile_id_get_count();
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    if (nid < 0 || nid >= (int) count) return NULL;

    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    return (pp && *pp) ? *pp : NULL;
}

static patch_handle_t current_damage_projectile(void) {
    if (g_damage_depth <= 0 || g_damage_depth > TEF_MAX_DAMAGE_DEPTH)
        return PATCH_NULL;
    return g_damage_stack[g_damage_depth - 1];
}

/* Projectile.Damage() 前置：标记当前正在结算伤害的弹幕 */
static bool damage_prefix(patch_handle_t this, void **args,
                          const patch_method_signature_t *sig_info,
                          void *result) {
    (void) args;
    (void) sig_info;
    (void) result;
    /* 自定义 type 若开了 ID 静态免疫，原版 Damage 会用 type 索引
     * perIDStaticNPCImmunity 第一维（无法扩容），先收回安全行。 */
    clamp_static_immunity_identity(this);
    if (g_damage_depth < TEF_MAX_DAMAGE_DEPTH) {
        /* this 只在本次 hook 回调内有效，先持久化再跨回调使用 */
        g_damage_stack[g_damage_depth] = TEF_PROJ_HANDLE_PERSIST(this);
    }
    g_damage_depth++;
    return false;
}

static void damage_postfix(patch_handle_t this, void **args, void *result,
                           const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    if (g_damage_depth > 0) {
        g_damage_depth--;
        if (g_damage_depth < TEF_MAX_DAMAGE_DEPTH) {
            patch_handle_t held = g_damage_stack[g_damage_depth];
            g_damage_stack[g_damage_depth] = PATCH_NULL;
            if (held) patchlib_free(held);
        }
    }
}

/* NPC.StrikeNPC(...) 后置：Damage() 内被自定义弹幕命中的 NPC */
static void strike_npc_postfix(patch_handle_t this, void **args, void *result,
                               const patch_method_signature_t *sig_info) {
    (void) result;
    (void) sig_info;
    patch_handle_t proj = current_damage_projectile();
    terraria_projectile_handle_t *h = custom_projectile_from(proj);
    if (!h || !h->projectile_ops.on_hit_npc) return;

    int damage = (args && args[0]) ? *(int *) args[0] : 0;
    int hit_direction = (args && args[2]) ? *(int *) args[2] : 0;
    bool crit = (args && args[3]) ? *(bool *) args[3] : false;
    h->projectile_ops.on_hit_npc(h, proj, this, damage, hit_direction, crit);
}

/* Player.Hurt(...) 后置：Damage() 内被自定义弹幕命中的玩家 */
static void hurt_postfix(patch_handle_t this, void **args, void *result,
                         const patch_method_signature_t *sig_info) {
    (void) result;
    (void) sig_info;
    patch_handle_t proj = current_damage_projectile();
    terraria_projectile_handle_t *h = custom_projectile_from(proj);
    if (!h || !h->projectile_ops.on_hit_player) return;

    int damage = (args && args[1]) ? *(int *) args[1] : 0;
    int hit_direction = (args && args[2]) ? *(int *) args[2] : 0;
    bool pvp = (args && args[3]) ? *(bool *) args[3] : false;
    bool crit = (args && args[5]) ? *(bool *) args[5] : false;
    h->projectile_ops.on_hit_player(h, proj, this, damage, hit_direction, pvp, crit);
}

/* HandleMovement(Vector2) 前置：记录碰撞前速度（句柄持久化到后置） */
static bool handle_movement_prefix(patch_handle_t this, void **args,
                                   const patch_method_signature_t *sig_info,
                                   void *result) {
    (void) args;
    (void) sig_info;
    (void) result;
    if (g_move_projectile) {
        patchlib_free(g_move_projectile);
        g_move_projectile = PATCH_NULL;
    }
    g_move_pending = false;

    if (!this) return false;

    /* 快速旁路过滤：原版弹幕不分配 handle，不读取速度 */
    const int type = get_projectile_type(this);
    const int nid = type - terraria_projectile_id_get_count();
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
    if (nid < 0 || nid >= (int) count) return false;

    g_move_pending = true;
    g_move_vx = 0.0f;
    g_move_vy = 0.0f;
    if (patchlib_is_valid(f_velocity)) {
        float v[2] = {0.0f, 0.0f};
        patchlib_field_get_value(f_velocity, this, v);
        g_move_vx = v[0];
        g_move_vy = v[1];
        g_move_projectile = TEF_PROJ_HANDLE_PERSIST(this);
    }
    return false;
}

/* HandleMovement(Vector2) 后置：自定义 type 不匹配任何原版分支，
 * 速度变化只可能来自 TileCollision / SlopeCollision。 */
static void handle_movement_postfix(patch_handle_t this, void **args, void *result,
                                    const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    if (!g_move_pending) return;
    g_move_pending = false;

    patch_handle_t proj = g_move_projectile;
    g_move_projectile = PATCH_NULL;
    if (!proj) return;

    terraria_projectile_handle_t *h = custom_projectile_from(proj);
    if (h && h->projectile_ops.on_tile_collide) {
        float v[2] = {0.0f, 0.0f};
        patchlib_field_get_value(f_velocity, proj, v);
        if (v[0] != g_move_vx || v[1] != g_move_vy)
            h->projectile_ops.on_tile_collide(h, proj, g_move_vx, g_move_vy);
    }
    patchlib_free(proj);
}

static void ai_postfix(patch_handle_t this, void **args, void *result,
                       const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    if (!this)
        return;

    const int type = get_projectile_type(this);
    const int base = terraria_projectile_id_get_count();
    const int nid = type - base;
    const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);

    if (nid < 0 || nid >= (int) count)
        return;

    terraria_projectile_handle_t **pp =
            tefstd_vector_at(&g_terraria_projectile_registry, (size_t) nid);
    if (!pp || !*pp)
        return;
    terraria_projectile_handle_t *h = *pp;
    if (h->no_ai_hook || !h->ai_after_vanilla || !h->projectile_ops.ai)
        return;

    h->projectile_ops.ai(h, this);
}

/* ContentSamples.Initialize 会先 Clear 再只枚举原版 id。 */
static void content_samples_initialize_postfix(
        patch_handle_t this, void **args, void *result,
        const patch_method_signature_t *sig_info) {
    (void)this; (void)args; (void)result; (void)sig_info;
    patch_handle_t cs = patchlib_type_get_type("Terraria.ID", "ContentSamples");
    patch_handle_t field = patchlib_is_valid(cs)
            ? patchlib_type_get_field(cs, "ProjectilesByType") : PATCH_NULL;
    patch_handle_t dict = PATCH_NULL;
    if (patchlib_is_valid(field))
        patchlib_field_get_value(field, PATCH_NULL, &dict);
    patch_handle_t dict_type = patchlib_is_valid(field)
            ? patchlib_field_get_type_handle(field) : PATCH_NULL;
    patch_handle_t ctor = patchlib_type_get_method_by_param_count(
            projectile_class, ".ctor", 0);
    int added = 0;
    if (patchlib_is_valid(dict) && patchlib_is_valid(dict_type) &&
        patchlib_is_valid(ctor)) {
        const size_t count = tefstd_vector_size(&g_terraria_projectile_registry);
        for (size_t i = 0; i < count; ++i) {
            terraria_projectile_handle_t **pp =
                    tefstd_vector_at(&g_terraria_projectile_registry, i);
            if (!pp || !*pp || (*pp)->runtime_id < 0) continue;
            int id = (*pp)->runtime_id;
            patch_handle_t projectile = PATCH_NULL;
            patch_handle_t set_defaults = patchlib_type_get_method_by_param_count(
                    projectile_class, "SetDefaults", 1);
            if (patchlib_constructor_invoke(ctor, &projectile, NULL) &&
                patchlib_is_valid(projectile)) {
                void *set_args[1] = { &id };
                patchlib_method_invoke_args(set_defaults, projectile, PATCH_NULL, set_args);
                if (patchlib_dictionary_set_value_typed(dict, dict_type, &id, &projectile))
                    added++;
            }
            patchlib_free(set_defaults);
            patchlib_free(projectile);
        }
    }
    patchlib_free(ctor);
    patchlib_free(dict);
    patchlib_free(dict_type);
    patchlib_free(field);
    patchlib_free(cs);
    TEKLOG_INFO("registered %d custom projectiles into ContentSamples", added);
}

#if !__ANDROID__
/* AssetInitializer.LoadTextures 会重建整个 Projectile 数组。 */
static void load_textures_postfix(patch_handle_t this, void **args, void *result,
                                  const patch_method_signature_t *sig_info) {
    (void)this; (void)args; (void)result; (void)sig_info;
    terraria_projectile_manager_init_texture2d();
}
#endif

/* ------------------------------------------------------------------ */
/* 生命周期                                                            */
/* ------------------------------------------------------------------ */

void terraria_projectile_manager_init() {
    tefstd_vector_init(&g_terraria_projectile_registry,
                       sizeof(terraria_projectile_handle_t *));

    projectile_class = patchlib_type_get_type("Terraria", "Projectile");
    if (!patchlib_is_valid(projectile_class)) {
        TEKLOG_ERROR("projectile: Terraria.Projectile not found");
        return;
    }

    f_type = patchlib_type_get_field(projectile_class, "type");
#if defined(__ANDROID__)
    if (patchlib_is_valid(f_type)) {
        const size_t off = il2cpp_field_get_offset(f_type);
        if (off > 0) g_proj_type_offset = (int) off;
    }
#endif
    f_active = patchlib_type_get_field(projectile_class, "active");
    f_ai_style = patchlib_type_get_field(projectile_class, "aiStyle");
    f_hostile = patchlib_type_get_field(projectile_class, "hostile");

    f_per_id_static_immunity =
            patchlib_type_get_field(projectile_class, "perIDStaticNPCImmunity");
    f_uses_id_static =
            patchlib_type_get_field(projectile_class, "usesIDStaticNPCImmunity");
    f_immunity_identity =
            patchlib_type_get_field(projectile_class, "immunityIdentity");

    /* 玩家侧缓存字段（见 ensure_player_owned_counts） */
    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    if (patchlib_is_valid(main_cls)) {
        f_main_players = patchlib_type_get_field(main_cls, "player");
        patchlib_free(main_cls);
    }
    patch_handle_t player_cls = patchlib_type_get_type("Terraria", "Player");
    if (patchlib_is_valid(player_cls)) {
        f_owned_counts =
                patchlib_type_get_field(player_cls, "ownedProjectileCounts");
        patchlib_free(player_cls);
    }

    patch_handle_t id_cls = patchlib_type_get_type("Terraria.ID", "ProjectileID");
    if (patchlib_is_valid(id_cls)) {
        projectile_id_count = patchlib_type_get_field(id_cls, "Count");
        patchlib_free(id_cls);
    }

    patch_handle_t tex_cls =
            patchlib_type_get_type("Terraria.GameContent", "TextureAssets");
    if (patchlib_is_valid(tex_cls)) {
        f_texture_projectile = patchlib_type_get_field(tex_cls, "Projectile");
        patchlib_free(tex_cls);
    }

    patch_handle_t set_defaults =
            patchlib_type_get_method_by_param_count(projectile_class,
                                                    "SetDefaults", 1);
    if (patchlib_is_valid(set_defaults)) {
        h_set_defaults =
                patchlib_install_prepost_hook(set_defaults, NULL,
                                              set_defaults_postfix);
        TEKLOG_INFO("projectile: hooked Projectile.SetDefaults (%d)",
                    (int) h_set_defaults);
    }

    /* AI() 是 void 实例方法：Android 上优先使用强类型直接 hook，零 LibFFI 开销 */
    patch_handle_t ai = patchlib_type_get_method_by_param_count(
            projectile_class, "AI", 0);
    if (patchlib_is_valid(ai)) {
#if defined(__ANDROID__)
        if (patchlib_install_typed_hook(ai, (void *) projectile_ai_detour,
                                        (void **) &g_orig_projectile_ai)) {
            TEKLOG_INFO("projectile: fast-path typed hook installed for Projectile.AI");
        } else {
            h_ai = patchlib_install_prepost_hook(ai, ai_prefix, ai_postfix);
            TEKLOG_INFO("projectile: hooked Projectile.AI via prepost (%d)", (int) h_ai);
        }
#else
        h_ai = patchlib_install_prepost_hook(ai, ai_prefix, ai_postfix);
        TEKLOG_INFO("projectile: hooked Projectile.AI (%d)", (int) h_ai);
#endif
    }

    /* Kill()：自定义弹幕销毁回调 */
    patch_handle_t kill = patchlib_type_get_method_by_param_count(
            projectile_class, "Kill", 0);
    if (patchlib_is_valid(kill)) {
        h_kill = patchlib_install_prepost_hook(kill, NULL, kill_postfix);
        TEKLOG_INFO("projectile: hooked Projectile.Kill (%d)", (int) h_kill);
    }

    f_velocity = patchlib_type_get_field(projectile_class, "velocity");

    /* Damage()：命中回调的上下文（Damage 内部才调 StrikeNPC / Hurt） */
    patch_handle_t damage = patchlib_type_get_method_by_param_count(
            projectile_class, "Damage", 0);
    if (patchlib_is_valid(damage)) {
        h_damage = patchlib_install_prepost_hook(damage, damage_prefix,
                                                 damage_postfix);
        TEKLOG_INFO("projectile: hooked Projectile.Damage (%d)", (int) h_damage);
    }

    /* HandleMovement(Vector2)：撞墙回调（Update 每帧调用，早于 Damage） */
    patch_handle_t handle_movement = patchlib_type_get_method_by_param_count(
            projectile_class, "HandleMovement", 1);
    if (patchlib_is_valid(handle_movement)) {
        h_move = patchlib_install_prepost_hook(handle_movement,
                                               handle_movement_prefix,
                                               handle_movement_postfix);
        TEKLOG_INFO("projectile: hooked Projectile.HandleMovement (%d)",
                    (int) h_move);
    }

    /* NPC.StrikeNPC(int,float,int,bool,bool,int)：弹幕命中 NPC 的落点 */
    patch_handle_t npc_cls = patchlib_type_get_type("Terraria", "NPC");
    if (patchlib_is_valid(npc_cls)) {
        patch_handle_t strike_npc = patchlib_type_get_method_by_param_count(
                npc_cls, "StrikeNPC", 6);
        if (patchlib_is_valid(strike_npc)) {
            h_strike_npc = patchlib_install_prepost_hook(strike_npc, NULL,
                                                         strike_npc_postfix);
            TEKLOG_INFO("projectile: hooked NPC.StrikeNPC (%d)",
                        (int) h_strike_npc);
        }
        patchlib_free(npc_cls);
    }

    /* Player.Hurt(...)：PvP 与敌弹打玩家的落点 */
    patch_handle_t hurt_player_cls = patchlib_type_get_type("Terraria", "Player");
    if (patchlib_is_valid(hurt_player_cls)) {
        patch_handle_t hurt = patchlib_type_get_method_by_param_count(
                hurt_player_cls, "Hurt", 8);
        if (patchlib_is_valid(hurt)) {
            h_hurt = patchlib_install_prepost_hook(hurt, NULL, hurt_postfix);
            TEKLOG_INFO("projectile: hooked Player.Hurt (%d)", (int) h_hurt);
        }
        patchlib_free(hurt_player_cls);
    }

    patch_handle_t lang_cls = patchlib_type_get_type("Terraria.Localization", "Lang");
    if (patchlib_is_valid(lang_cls)) {
        f_proj_name_cache = patchlib_type_get_field(lang_cls, "_projectileNameCache");
        patchlib_free(lang_cls);
    }

    patch_handle_t cs = patchlib_type_get_type("Terraria.ID", "ContentSamples");
    if (patchlib_is_valid(cs)) {
        patch_handle_t initialize = patchlib_type_get_method_by_param_count(
                cs, "Initialize", 0);
        if (patchlib_is_valid(initialize))
            patchlib_install_prepost_hook(initialize, NULL,
                                          content_samples_initialize_postfix);
        patchlib_free(initialize);
        patchlib_free(cs);
    }
#if !__ANDROID__
    patch_handle_t asset_initializer = patchlib_type_get_type(
            "Terraria.Initializers", "AssetInitializer");
    if (patchlib_is_valid(asset_initializer)) {
        patch_handle_t load_textures = patchlib_type_get_method_by_param_count(
                asset_initializer, "LoadTextures", 1);
        if (patchlib_is_valid(load_textures))
            patchlib_install_prepost_hook(load_textures, NULL, load_textures_postfix);
        patchlib_free(load_textures);
        patchlib_free(asset_initializer);
    }
#endif

    TEKLOG_INFO("projectile: init done (base=%d, custom=%zu)",
                terraria_projectile_id_get_count(),
                tefstd_vector_size(&g_terraria_projectile_registry));
}

void terraria_projectile_manager_destroy() {
    if (h_set_defaults != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_set_defaults);
        h_set_defaults = PATCH_HOOK_INVALID_ID;
    }
    if (h_kill != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_kill);
        h_kill = PATCH_HOOK_INVALID_ID;
    }
    if (h_hurt != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_hurt);
        h_hurt = PATCH_HOOK_INVALID_ID;
    }
    if (h_strike_npc != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_strike_npc);
        h_strike_npc = PATCH_HOOK_INVALID_ID;
    }
    if (h_move != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_move);
        h_move = PATCH_HOOK_INVALID_ID;
    }
    if (h_damage != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_damage);
        h_damage = PATCH_HOOK_INVALID_ID;
    }
#if defined(__ANDROID__)
    if (g_orig_projectile_ai) {
        patch_handle_t ai = patchlib_type_get_method_by_param_count(projectile_class, "AI", 0);
        if (patchlib_is_valid(ai)) {
            patchlib_uninstall_typed_hook(ai);
            patchlib_free(ai);
        }
        g_orig_projectile_ai = NULL;
    }
#endif
    if (h_ai != PATCH_HOOK_INVALID_ID) {
        patchlib_uninstall_hook(h_ai);
        h_ai = PATCH_HOOK_INVALID_ID;
    }
    tefstd_vector_destroy(&g_terraria_projectile_registry);
}
