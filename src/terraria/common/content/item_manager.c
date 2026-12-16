/*******************************************************************************
 * tefkernel - item_manager
 * Copyright (C) 2026 eternalfuture-e38299
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 *
 * Author: eternalfuture-e38299
 * GitHub: https://github.com/eternalfuture-e38299
 * Created: 2026/8/26
 *******************************************************************************/

#include "internal/terraria/content/item_manager.h"
#include "internal/terraria/content/npc_manager.h"
#include "internal/terraria/entity.h"
#include "terraria/language_manager.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "internal/crash_handler.h"
#include "internal/log.h"
#include "patchlib/field.h"
#include "patchlib/il2cpp_api.h"
#include "patchlib/method.h"
#include "patchlib/scope.h"
#include "patchlib/struct/array.h"
#include "patchlib/struct/dictionary.h"
#include "patchlib/struct/list.h"
#include "patchlib/struct/string.h"
#include "terraria/asset.h"
#include "terraria/texture2d.h"


tefstd_vector_t g_terraria_item_registry; // 存储 terraria_item_handle_t*
static bool g_ids_assigned = false;

/* 外观贴图要等 AssetInitializer.LoadTextures（桌面）/
 * 资源初始化完成后再写 TextureAssets.Acc*，否则会触发磁盘加载。 */
static bool g_accessory_assets_loaded = false;
static void apply_pending_accessories_now(void);

static patch_handle_t item_id_count;
static terraria_item_handle_t unknown_item;

/*
static const char *unknown_item_text(language_culture_t l) {
    if (l == LANGUAGE_ENGLISH)
        return "{"
                "\"item_name_tefkernel_tefkernel\": {"
                "\"unknown\": \"英文\""
                "}"
                "}";


    return "{"
            "\"item_name_tefkernel_tefkernel\": {"
            "\"unknown\": \"不知道什么语言所以UNKNOWN\""
            "},"
            "\"item_tooltip_tefkernel_tefkernel\": {"
            "\"unknown\": \"傻逼泰拉代码\""
            "}"
            "}";
}
*/

// UNKNOWN 占位物不再加合成配方（会出现在合成表里，还可以用 1 个木材刷 9999 个）
/*static void unknown_item_recipe() {
     terraria_recipe_set_result(unknown_item.runtime_id, 9999);
     terraria_recipe_set_material((int[2]){9, 1}, 1);
     terraria_recipe_add();
}*/

/*
static void unknown_item_early_init(terraria_item_handle_t *current) {
    (void) current;
    // terraria_recipe_manager_register_callback(unknown_item_recipe);
    // terraria_language_manager_register_callback(unknown_item_text);
}
*/

// 未知物品的属性设置
static void unknown_item_set_defaults(terraria_item_handle_t *current,
                                      patch_handle_t instance) {
    (void)current;
    patch_scope {
        patch_own(item_class, patchlib_type_get_type("Terraria", "Item"));
        if (!patchlib_is_valid(item_class))
            break;

        patch_own(f_name_override,
                  patchlib_type_get_field(item_class, "_nameOverride"));
        patch_own(f_bestiary_notes,
                  patchlib_type_get_field(item_class, "BestiaryNotes"));
        if (!patchlib_is_valid(f_name_override))
            break;

        patch_own(name, patchlib_string_create("UNKNOWN"));
        patchlib_field_set_value(f_name_override, instance, &name);
        if (patchlib_is_valid(f_bestiary_notes))
            patchlib_field_set_value(f_bestiary_notes, instance, &name);
    }
}

// 生成未知物品纹理
static patch_handle_t
unknown_item_get_texture(terraria_item_handle_t *current) {
    const int SIZE = 64;
    const size_t PIXEL_COUNT = SIZE * SIZE;
    const size_t DATA_SIZE = PIXEL_COUNT * 4;

    uint8_t *pixels = malloc(DATA_SIZE);
    if (!pixels) {
        return 0;
    }

    // 预定义颜色值（直接使用 32-bit 整数，减少 memcpy 开销）
    const uint32_t COLOR_DARK_PURPLE = 0xFFA45067; // RGBA: 103,80,164,255
    const uint32_t COLOR_BLACK = 0xFF000000;
    const uint32_t DIVIDER_COLOR = 0xFF323232;

    const int CELL_SIZE = SIZE / 2;
    const int ROW_SIZE = SIZE * 4;

#if defined(__ANDROID__) || defined(ANDROID)
    // Android: Y 轴翻转
    for (int y = 0; y < SIZE; y++) {
        int src_y = SIZE - 1 - y;
        uint32_t *row = (uint32_t *) (pixels + y * ROW_SIZE);

        for (int x = 0; x < SIZE; x++) {
            if (x == CELL_SIZE || src_y == CELL_SIZE) {
                row[x] = DIVIDER_COLOR;
            } else {
                const bool isLeft = x < CELL_SIZE;
                const bool isTop = src_y < CELL_SIZE;
                row[x] = (isTop && isLeft) || (!isTop && !isLeft)
                             ? COLOR_BLACK
                             : COLOR_DARK_PURPLE;
            }
        }
    }
#else
    // 桌面: 正常坐标
    for (int y = 0; y < SIZE; y++) {
        uint32_t *row = (uint32_t *) (pixels + y * ROW_SIZE);

        for (int x = 0; x < SIZE; x++) {
            if (x == CELL_SIZE || y == CELL_SIZE) {
                row[x] = DIVIDER_COLOR;
            } else {
                const bool isLeft = x < CELL_SIZE;
                const bool isTop = y < CELL_SIZE;
                row[x] = (isTop && isLeft) || (!isTop && !isLeft)
                             ? COLOR_BLACK
                             : COLOR_DARK_PURPLE;
            }
        }
    }
#endif

    patch_handle_t texture = terraria_texture2d_create(
        SIZE, SIZE, TEXTURE_FORMAT_RGBA32, pixels, DATA_SIZE);

    free(pixels);

    patch_handle_t texture_type = terraria_texture2d_get_class();
    patch_handle_t asset = terraria_asset_create(texture_type, texture);

    patchlib_free(texture_type);
    patchlib_free(texture);

    return asset;
}

// 创建未知物品实例
static terraria_item_handle_t unknown_item = {
    .parent_modloader_id = "tefkernel",
    .parent_id = "tefkernel",
    .internal_name = "unknown",
    .has_tooltip = false,
    .runtime_id = -1,
    .sacrifice_count = 9999,
    .item_ops = {
        .early_init = NULL /*unknown_item_early_init*/,
        .init_static = NULL,
        .set_defaults = unknown_item_set_defaults,
        .can_use = NULL,
        .get_texture = unknown_item_get_texture
    }
};



static patch_handle_t f_type = PATCH_NULL;
static patch_handle_t f_stack = PATCH_NULL;
static patch_handle_t f_material = PATCH_NULL;       // Item.material (bool)
static patch_handle_t f_is_a_material = PATCH_NULL;  // ItemID.Sets.IsAMaterial (bool[])
static patch_handle_t m_reset_stats = PATCH_NULL;
static patch_handle_t m_rebuild_tooltip = PATCH_NULL; // void RebuildTooltip()
static patch_handle_t f_item_animations = PATCH_NULL; // Main.itemAnimations (DrawAnimation[])

static patch_handle_t f_texture_item = PATCH_NULL;
static patch_handle_t f_texture_item_flame = PATCH_NULL;

static patch_handle_t f_item_name_cache = PATCH_NULL;
static patch_handle_t f_item_tooltip_cache = PATCH_NULL;
static patch_handle_t f_item_sorting_whitelists = PATCH_NULL;
static patch_handle_t f_item_sorting_layer_indexes = PATCH_NULL;
static patch_handle_t f_item_sorting_layer_count = PATCH_NULL;

/* 实例级/懒加载的「按物品 type 索引」数组。
 * 这些字段句柄长期缓存，所属 class 句柄绝对不能提前释放（桌面 Mono 上
 * field 句柄依附 class 弱句柄，见 resolve_prefix_sets 的说明），故一并常驻。 */
static patch_handle_t g_emergency_stacking_class = PATCH_NULL;
static patch_handle_t f_emergency_group_lookup = PATCH_NULL;  // EmergencyStacking._groupLookup
static patch_handle_t f_emergency_group_default = PATCH_NULL; // EmergencyStacking+Group.Default
static bool g_emergency_group_lookup_checked = false;

static patch_handle_t g_misc_fallback_class = PATCH_NULL;
static patch_handle_t f_quickstack_first_entry = PATCH_NULL;
static patch_handle_t f_misc_fallback_fits = PATCH_NULL; // ItemFilters+MiscFallback._fitsFilterByItemType

static patch_handle_t g_loot_counter_class = PATCH_NULL;
static patch_handle_t f_loot_counter_counts = PATCH_NULL;        // _itemCountsObtained
static patch_handle_t f_loot_counter_counts_expert = PATCH_NULL; // _itemCountsObtainedExpert

static patch_handle_t m_from_language_key = PATCH_NULL; // static ItemTooltip FromLanguageKey(short id, string key)

// 自定义物品通用字段/方法句柄（通过 terraria_item_manager_get_item_ops 提供给存档等模块）
static patch_handle_t f_item_prefix = PATCH_NULL; // Item.prefix (byte)
static patch_handle_t m_item_net_defaults = PATCH_NULL; // Item.netDefaults(int)
static patch_handle_t m_item_prefix = PATCH_NULL; // Item.Prefix(int)
static patch_handle_t m_get_rollable = PATCH_NULL; // Item.GetRollablePrefixes()

/* ------------------------------------------------------------------
 * 自定义物品的"可重铸类别"
 *
 * 哥布林工匠能不能重铸，只看 Item.GetRollablePrefixes()：
 *   PrefixLegacy.ItemSets.{SwordsHammersAxesPicks, SpearsMacesChainsawsDrillsPunchCannon,
 *                         GunsBows, Magic, Summon, BoomerangsChakrams,
 *                         ItemsThatCanHaveLegendary2}[type] == true
 *   饰品走 IsAPrefixableAccessory() → ItemID.Sets.CanGetPrefixes[type]
 *
 * 这几张表我们早就按 ItemID.Count 扩过容（否则会越界），但新槽位是 false，
 * 于是自定义物品永远"不可重铸"。这里按物品自身属性自动归类并置 true，
 * Mod 不需要额外声明。
 * ------------------------------------------------------------------ */
static patch_handle_t f_pref_swords = PATCH_NULL;
static patch_handle_t f_pref_spears = PATCH_NULL;
static patch_handle_t f_pref_guns = PATCH_NULL;
static patch_handle_t f_pref_magic = PATCH_NULL;
static patch_handle_t f_pref_summon = PATCH_NULL;
static patch_handle_t f_pref_boomerang = PATCH_NULL;
static patch_handle_t f_pref_legendary2 = PATCH_NULL;
static patch_handle_t f_can_get_prefixes = PATCH_NULL;
static int g_prefix_sets_state = -1; // -1 未解析 / 0 失败 / 1 就绪
static patch_handle_t f_accessory = PATCH_NULL;
static patch_handle_t f_vanity = PATCH_NULL;

/* Mod 声明的"可重铸类别"。按**句柄**记录（注册后立即声明，不依赖 runtime_id
 * 何时分配）。0 = 未声明 = 不可重铸（内核不做推断，尊重作者意图）。 */
#define TEF_PREFIX_DECL_MAX 512
typedef struct {
  terraria_item_handle_t *handle;
  unsigned char cls;
} tef_prefix_decl_t;
static tef_prefix_decl_t g_prefix_decls[TEF_PREFIX_DECL_MAX];
static int g_prefix_decl_count;

static int prefix_decl_lookup(const terraria_item_handle_t *h) {
  for (int i = 0; i < g_prefix_decl_count; ++i)
    if (g_prefix_decls[i].handle == h)
      return (int)g_prefix_decls[i].cls;
  return 0;
}

static void prefix_decl_remove(const terraria_item_handle_t *h) {
  for (int i = 0; i < g_prefix_decl_count; ++i) {
    if (g_prefix_decls[i].handle == h) {
      g_prefix_decls[i] = g_prefix_decls[--g_prefix_decl_count];
      return;
    }
  }
}

/* 前置声明（定义在下面） */
static void prefix_set_entry(patch_handle_t field, int type, const char *name);

/* 类别 → 词缀池 */
static void prefix_set_by_class(const int cls, const int type, const char *name) {
  switch (cls) {
    case 1: prefix_set_entry(f_pref_swords, type, "Swords"); break;
    case 2: prefix_set_entry(f_pref_spears, type, "Spears"); break;
    case 3: prefix_set_entry(f_pref_guns, type, "GunsBows"); break;
    case 4: prefix_set_entry(f_pref_magic, type, "Magic"); break;
    case 5: prefix_set_entry(f_pref_summon, type, "Summon"); break;
    case 6: prefix_set_entry(f_pref_boomerang, type, "Boomerang"); break;
    case 7: prefix_set_entry(f_can_get_prefixes, type, "CanGetPrefixes"); break;
    default: prefix_set_entry(f_pref_swords, type, name); break;
  }
}

void terraria_item_manager_set_prefix_class(terraria_item_handle_t *item_handle,
                                            const int prefix_class) {
  if (!item_handle || prefix_class < 0 || prefix_class > 7)
    return;
  for (int i = 0; i < g_prefix_decl_count; ++i) {
    if (g_prefix_decls[i].handle == item_handle) {
      g_prefix_decls[i].cls = (unsigned char)prefix_class;
      return;
    }
  }
  if (g_prefix_decl_count >= TEF_PREFIX_DECL_MAX) {
    TEKLOG_WARN("prefix: too many declarations (max %d)", TEF_PREFIX_DECL_MAX);
    return;
  }
  g_prefix_decls[g_prefix_decl_count].handle = item_handle;
  g_prefix_decls[g_prefix_decl_count].cls = (unsigned char)prefix_class;
  g_prefix_decl_count++;
}


static int resolve_prefix_sets(void) {
    if (g_prefix_sets_state >= 0)
        return g_prefix_sets_state;
    g_prefix_sets_state = 0;

    patch_scope {
        patch_own(pl, patchlib_type_get_type("Terraria.GameContent.Prefixes", "PrefixLegacy"));
        if (!patchlib_is_valid(pl)) {
            TEKLOG_WARN("prefix: PrefixLegacy not found");
            break;
        }

        patch_own(sets, patchlib_type_get_inner_type(pl, "ItemSets"));
        if (!patchlib_is_valid(sets)) {
            TEKLOG_WARN("prefix: PrefixLegacy+ItemSets not found");
            break;
        }

        f_pref_swords = patchlib_type_get_field(sets, "SwordsHammersAxesPicks");
        f_pref_spears = patchlib_type_get_field(sets, "SpearsMacesChainsawsDrillsPunchCannon");
        f_pref_guns = patchlib_type_get_field(sets, "GunsBows");
        f_pref_magic = patchlib_type_get_field(sets, "Magic");
        f_pref_summon = patchlib_type_get_field(sets, "Summon");
        f_pref_boomerang = patchlib_type_get_field(sets, "BoomerangsChakrams");
        f_pref_legendary2 = patchlib_type_get_field(sets, "ItemsThatCanHaveLegendary2");

        patch_own(itemid, patchlib_type_get_type("Terraria.ID", "ItemID"));
        if (patchlib_is_valid(itemid)) {
            patch_own(idsets, patchlib_type_get_inner_type(itemid, "Sets"));
            if (patchlib_is_valid(idsets))
                f_can_get_prefixes = patchlib_type_get_field(idsets, "CanGetPrefixes");
        }

        if (!patchlib_is_valid(f_pref_swords) || !patchlib_is_valid(f_can_get_prefixes)) {
            TEKLOG_WARN("prefix: cannot resolve prefix sets (swords=%p canGetPrefixes=%p)",
                        (void *)f_pref_swords, (void *)f_can_get_prefixes);
            break;
        }
        g_prefix_sets_state = 1;
        TEKLOG_INFO("prefix: rollable-prefix sets resolved");
    }
    return g_prefix_sets_state;
}

static bool prefix_set_contains(patch_handle_t field, int type) {
    if (!patchlib_is_valid(field))
        return false;
    patch_handle_t array = PATCH_NULL;
    bool value = false;
    // 借用静态字段内的数组。初始化和扩容都可能替换它。
    patchlib_field_get_value(field, PATCH_NULL, &array);
    return array && patchlib_is_valid(array) && (size_t)type < patchlib_array_length(array) &&
           patchlib_array_at(array, (size_t)type, &value) && value;
}

terraria_prefix_category_t terraria_item_manager_get_prefix_category(patch_handle_t item) {
    if (!item || !patchlib_is_valid(f_type) || resolve_prefix_sets() != 1)
        return TERRARIA_PREFIX_CAT_NONE;

    int type = 0;
    patchlib_field_get_value(f_type, item, &type);
    if (type <= 0)
        return TERRARIA_PREFIX_CAT_NONE;

    // 顺序与原版 Item.GetRollablePrefixes 一致。
    const patch_handle_t weapon_sets[] = {
        f_pref_swords, f_pref_spears, f_pref_guns, f_pref_magic, f_pref_summon, f_pref_boomerang
    };
    for (size_t i = 0; i < sizeof(weapon_sets) / sizeof(weapon_sets[0]); ++i) {
        if (prefix_set_contains(weapon_sets[i], type))
            return (terraria_prefix_category_t)(TERRARIA_PREFIX_CAT_MELEE + i);
    }
    if (prefix_set_contains(f_pref_legendary2, type))
        return TERRARIA_PREFIX_CAT_BOOMERANG;

    if (prefix_set_contains(f_can_get_prefixes, type) &&
        patchlib_is_valid(f_accessory) && patchlib_is_valid(f_vanity)) {
        bool accessory = false, vanity = false;
        patchlib_field_get_value(f_accessory, item, &accessory);
        patchlib_field_get_value(f_vanity, item, &vanity);
        if (accessory && !vanity)
            return TERRARIA_PREFIX_CAT_ACCESSORY;
    }
    return TERRARIA_PREFIX_CAT_NONE;
}

/* 静态 bool[] 字段的第 type 位置 true（每次现取数组对象：
 * 扩容会替换数组实例，缓存句柄会失效） */
static void prefix_set_entry(patch_handle_t field, const int type,
                             const char *name) {
  if (!patchlib_is_valid(field) || type < 0)
    return;

  /* ⚠ 这里拿到的 arr 是**引擎静态字段里的数组句柄**：
   *  - 桌面(Mono) 下 patch_handle_t 是托管的弱引用 GCHandle，
   *    释放它会让引擎侧那份引用失效 → 游戏之后读取时
   *    SIGSEGV 在 mono_gchandle_is_in_domain（fault 0x8c）。
   *  - Android 下 il2cpp_free 是空实现，所以历史上一直没暴露。
   * 结论：本函数内 **一律不释放 arr**（即使是扩容前的旧句柄）。 */
  patch_handle_t arr = PATCH_NULL;
  patchlib_field_get_value(field, NULL, &arr);
  if (!patchlib_is_valid(arr)) {
    /* 静态数组尚未初始化（C# 静态字段在类型首次访问时才创建）。 */
    static int warned_null = 0;
    if (warned_null < 4) {
      warned_null++;
      TEKLOG_DEBUG("prefix: %s is null (not initialized yet) - will retry", name);
    }
    return;
  }

  size_t len = patchlib_array_length(arr);
  const int need = terraria_item_id_get_count() +
                   (int)tefstd_vector_size(&g_terraria_item_registry);
  if ((int)len < need) {
    /* 自愈：这些静态数组在扩容时还不存在（或被初始化成原版长度），
     * 首次用到时按需要补长。新槽位填 0(false)。 */
    patch_handle_t bigger = patchlib_array_resize(arr, (size_t)need, NULL);
    if (patchlib_is_valid(bigger)) {
      patchlib_field_set_value(field, NULL, &bigger);
      TEKLOG_INFO("prefix: %s grown %zu -> %d (lazy)", name, len, need);
      arr = bigger;                    /* 旧句柄不释放（引擎可能仍持有） */
      len = patchlib_array_length(arr);
    } else {
      TEKLOG_WARN("prefix: %s grow failed (len=%zu need=%d)", name, len, need);
      return;
    }
  }

  if ((size_t)type >= len) {
    TEKLOG_WARN("prefix: %s still too short (len=%zu type=%d)", name, len, type);
    return;
  }

  unsigned char one = 1;
  if (!patchlib_array_set(arr, (size_t)type, &one)) {
    TEKLOG_WARN("prefix: %s set failed (type=%d)", name, type);
  } else {
    static unsigned char logged[8192];
    if (type < (int)sizeof(logged) && !logged[type]) {
      logged[type] = 1;
      TEKLOG_INFO("prefix: %s[%d] = true (len=%zu)", name, type, len);
    }
  }
}


/* 确保 Main.itemAnimations 句柄可用；返回 false = 无法验证（此时别乱注册） */
static bool ensure_item_animations_handle(void) {
    if (patchlib_is_valid(f_item_animations))
        return true;
    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    if (!patchlib_is_valid(main_cls))
        return false;
    f_item_animations =
            patchlib_type_get_field(main_cls, "itemAnimations");
    /* 桌面端 field 句柄依附 class：这里绝不能 free main_cls，
     * 否则之后使用 f_item_animations 会 SIGSEGV 在 mono_gchandle_is_in_domain。
     * Android 的 patchlib_free 是空操作，所以历史上没暴露。 */
    return patchlib_is_valid(f_item_animations);
}

/* 保证 Main.itemAnimations 至少 need+1 长（注册自定义 id 前必须先扩容，
 * 否则 itemAnimations[index] = anim 会 IndexOutOfRangeException） */
static bool ensure_item_animations_length(int need) {
    if (!ensure_item_animations_handle())
        return false;
    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_item_animations, NULL, &arr);
    if (!patchlib_is_valid(arr))
        return false;
    if ((size_t) need >= patchlib_array_length(arr)) {
        patch_handle_t bigger =
                patchlib_array_resize(arr, (size_t) need + 1, NULL);
        if (!patchlib_is_valid(bigger)) {
            TEKLOG_ERROR("item anim: itemAnimations grow failed (need=%d)", need);
            return false;
        }
        patchlib_field_set_value(f_item_animations, NULL, &bigger);
        patchlib_free(bigger);
        TEKLOG_INFO("item anim: itemAnimations grown to %d", need + 1);
    }
    return true;
}

/* itemAnimations[type] 是否已有动画对象。
 * 游戏的 InitializeItemAnimations() 会整表清空后只重注册原版动画，
 * 所以自定义物品的注册不能只做一次，要按现状自愈。 */
static bool item_animation_registered(int type) {
    if (!ensure_item_animations_handle())
        return true; /* 无法验证：当作已注册，避免反复重建 */
    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_item_animations, NULL, &arr);
    if (!patchlib_is_valid(arr))
        return true;
    bool has = true;
    if ((size_t) type < patchlib_array_length(arr)) {
        patch_handle_t v = PATCH_NULL;
        has = patchlib_array_at(arr, (size_t) type, &v) && patchlib_is_valid(v);
    }
    return has;
}

/* 给物品注册 DrawAnimationVertical 帧动画 */
static void register_item_animation(terraria_item_handle_t *ih, int type) {
    if (ih)
        tefkernel_crumb("item anim register type=%d frames=%d ticks=%d",
                        type, ih->anim_frames, ih->anim_ticks);
    if (!ensure_item_animations_length(type))
        return;

    patch_handle_t anim_cls = patchlib_type_get_type(
            "Terraria.DataStructures", "DrawAnimationVertical");
    if (!patchlib_is_valid(anim_cls)) {
        TEKLOG_WARN("item anim: DrawAnimationVertical not found");
        return;
    }

    patch_handle_t ctor =
            patchlib_type_get_method_by_param_count(anim_cls, ".ctor", 3);
    if (patchlib_is_valid(ctor)) {
        int ticks = ih->anim_ticks > 0 ? ih->anim_ticks : 8;
        int frames = ih->anim_frames;
        unsigned char pingpong = 0;
        void *ca[3] = {&ticks, &frames, &pingpong};
        patch_handle_t anim = PATCH_NULL;
        if (patchlib_constructor_invoke(ctor, &anim, ca) &&
            patchlib_is_valid(anim)) {
            patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
            patch_handle_t reg = patchlib_is_valid(main_cls)
                    ? patchlib_type_get_method_by_param_count(
                              main_cls, "RegisterItemAnimation", 2)
                    : PATCH_NULL;
            if (patchlib_is_valid(reg)) {
                void *ra[2] = {&type, &anim};
                if (patchlib_method_invoke_args(reg, NULL, NULL, ra)) {
                    ih->anim_registered = true;
                    TEKLOG_INFO("item anim: %s registered "
                                "(%d frames / %d ticks, type=%d)",
                                ih->internal_name ? ih->internal_name : "?",
                                frames, ticks, type);
                } else {
                    TEKLOG_WARN("item anim: %s RegisterItemAnimation 失败",
                                ih->internal_name ? ih->internal_name : "?");
                }
                patchlib_free(reg);
            }
            patchlib_free(main_cls);
            /* 动画对象所有权交给引擎数组；注册失败的对象这里没有根，
             * Android 下 free 是空操作，桌面由 GC 回收 */
        }
        patchlib_free(ctor);
    }
    patchlib_free(anim_cls);
}

/* Main.InitializeItemAnimations postfix：游戏清空动画表后，把自定义物品的
 * 动画重新注册回去 */
static void initialize_item_animations_postfix(patch_handle_t this, void **args,
                                               void *result,
                                               const patch_method_signature_t *sig_info) {
    (void) this; (void) args; (void) result; (void) sig_info;
    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_item_handle_t **pp =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (!pp || !*pp)
            continue;
        terraria_item_handle_t *ih = *pp;
        if (ih->anim_frames <= 0 || ih->runtime_id < 0)
            continue;
        if (!item_animation_registered(ih->runtime_id))
            register_item_animation(ih, ih->runtime_id);
    }
}

/* 按物品属性决定它能掷出哪一类词缀；对自定义物品幂等（重复调用无害） */

/* 按需归类（唯一的归类入口）：
 * 游戏在判定重铸/掷前缀时会调用 Item.GetRollablePrefixes()，
 * 那一刻：
 *   - 手里是真实 Item 实例（能读到 damage/accessory 等真实属性）
 *   - PrefixLegacy.ItemSets.* 这个静态类已经被游戏自己访问过 → 数组非 null
 * 千万不要在 SetDefaults 里做这件事：那时静态数组还是 null，
 * 桌面(Mono) 上 `field_get_value` 会返回"包着 null 的句柄"，
 * 随后 array_length() 去读 null 对象 → SIGSEGV（fault 0x8c）。 */
/* 启动时一次性给自定义物品归类（可重铸类别）。
 *
 * 为什么不用钩子：Item.GetRollablePrefixes() 的调用时机（掷前缀，例如挖掉方块
 * 掉落物品时）正是崩溃高发点，而桌面加载器在钩子编组阶段就会把未清零的返回
 * 缓冲按 GCHandle 解读 → SIGSEGV(fault 0x8c)。改为这里主动做一次。
 *
 * 为什么要先调一次 GetRollablePrefixes：PrefixLegacy 是 C# 静态类，
 * ItemSets.* 字段在类型首次被访问前是 null；桌面端对 null 字段取出的句柄
 * 调 array_length 会崩，所以必须先用一次真实调用强制它完成初始化。
 */
void terraria_item_manager_apply_prefix_classes(void) {
    static int applied = 0;
    if (applied)
        return;
    applied = 1;

    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    if (count == 0)
        return;
    if (g_prefix_decl_count == 0) {
        TEKLOG_INFO("prefix: no item declared a prefix class, nothing to do");
        return;
    }
    if (resolve_prefix_sets() != 1) {
        TEKLOG_WARN("prefix: sets unresolved, skip classification");
        return;
    }

    patch_scope {
        patch_own(item_cls, patchlib_type_get_type("Terraria", "Item"));
        if (!patchlib_is_valid(item_cls) || !patchlib_is_valid(m_get_rollable))
            break;

        patch_own(ctor, patchlib_type_get_method_by_param_count(item_cls, ".ctor", 2));
        if (!patchlib_is_valid(ctor))
            break;

        int any_id = 0;
        patch_own(item, PATCH_NULL);

        patch_handle_t variant = PATCH_NULL;
        void *ca[2] = {(void *)&any_id, &variant};
        patchlib_constructor_invoke(ctor, &item, ca);
        if (patchlib_is_valid(item)) {
            patch_own(ro, PATCH_NULL);
            patchlib_method_invoke_args(m_get_rollable, item, &ro, NULL);
        }
    }

    int done = 0;
    for (size_t i = 0; i < count; ++i) {
        terraria_item_handle_t **pp = tefstd_vector_at(&g_terraria_item_registry, i);
        if (!pp || !*pp) continue;
        const terraria_item_handle_t *h = *pp;
        if (h->runtime_id < 0) continue;
        const int cls = prefix_decl_lookup(h);
        if (cls <= 0) continue;
        prefix_set_by_class(cls, h->runtime_id, h->internal_name);
        done++;
    }
    TEKLOG_INFO("prefix: %d declared item(s) classified", done);
}

static bool item_tooltip_cache_ready(const int type) {
    if (!patchlib_is_valid(f_item_tooltip_cache) || type < 0) return false;
    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_item_tooltip_cache, PATCH_NULL, &arr);
    if (!patchlib_is_valid(arr)) return false;
    patch_handle_t text = PATCH_NULL;
    const bool ok = patchlib_array_at(arr, (size_t) type, &text) &&
                    patchlib_is_valid(text);
    if (patchlib_is_valid(text)) patchlib_free(text);
    patchlib_free(arr);
    return ok;
}

static void set_defaults_postfix(patch_handle_t this, void **args, void *result,
                                 const patch_method_signature_t *sig_info) {
    // 检查 args 是否有效
    if (!args || !args[0] || !this) {
        return; // 非原版物品不打印日志
    }

    const int args_type = *(int *) args[0];
    const int base_count = terraria_item_id_get_count();
    const size_t custom_count = tefstd_vector_size(&g_terraria_item_registry);

    // 只处理自定义物品（超出原版范围的 ID）
    const int nid = args_type - base_count;
    if (nid < 0 || nid >= (int) custom_count) {
        return; // 非原版物品不打印日志
    }

    TEKLOG_INFO("set_defaults_postfix: custom nid=%d, applying defaults", nid);
    tefkernel_crumb("item SetDefaults custom id=%d nid=%d", args_type, nid);

    // ⭐ 关键：强制恢复 type（SetDefaults 内部可能把它清空了）
    TEKLOG_INFO("item defaults: [1] restore type");
    patchlib_field_set_value(f_type, this, args[0]);

    /* 1.4.6 的 Item.SetDefaults 会先把 >= ItemID.Count 的 type 置 0，
     * 之后才执行 material = ItemID.Sets.IsAMaterial[type]，于是所有自定义
     * 物品的 material 恒为 false。手机端向导的“材料选择”列表
     * （GUICraftGuide.RefreshItems）只看 item.material，导致 Mod 材料不出现。
     * 这里在 type 恢复后按原始 id 重新同步一次。 */
    if (patchlib_is_valid(f_material) && patchlib_is_valid(f_is_a_material) &&
        args_type >= 0) {
        patch_handle_t materials = PATCH_NULL;
        patchlib_field_get_value(f_is_a_material, PATCH_NULL, &materials);
        if (patchlib_is_valid(materials)) {
            const size_t len = patchlib_array_length(materials);
            if ((size_t) args_type < len) {
                bool is_material = false;
                if (patchlib_array_at(materials, (size_t) args_type,
                                      &is_material))
                    patchlib_field_set_value(f_material, this, &is_material);
            }
            patchlib_free(materials);
        }
    }

    // 设置堆叠数
    TEKLOG_INFO("item defaults: [2] stack");
    int stack = 1;
    patchlib_field_set_value(f_stack, this, &stack);

    // 调用自定义物品的 set_defaults
    TEKLOG_INFO("item defaults: [3] custom callback");
    terraria_item_handle_t **item_handle_ptr =
            tefstd_vector_at(&g_terraria_item_registry, nid);
    if (item_handle_ptr && *item_handle_ptr) {
        terraria_item_handle_t *item_handle = *item_handle_ptr;
        if (item_handle->item_ops.set_defaults) {
            item_handle->item_ops.set_defaults(item_handle, this);
        }
    }
    TEKLOG_INFO("item defaults: [4] custom callback done");

    /* 帧动画：物品声明了 anim_frames 就按需注册。
     * 注意游戏 InitializeItemAnimations() 会把 itemAnimations 整表清空，
     * 所以这里不能靠一次性标志，而是查现状：槽位为空才注册（自愈）。 */
    if (item_handle_ptr && *item_handle_ptr) {
        terraria_item_handle_t *ih = *item_handle_ptr;
        if (ih->anim_frames > 0 && !item_animation_registered(args_type))
            register_item_animation(ih, args_type);
    }

    /* Lang 缓存还没填到自定义 id 时不要调 RebuildTooltip，否则 GetTooltip
     * 返回 null → NullReferenceException（ContentSamples 阶段必现）。 */
    const bool tip_ready = item_tooltip_cache_ready(args_type);
    TEKLOG_INFO("item defaults: [5] tooltip cache ready=%d", tip_ready ? 1 : 0);
    if (patchlib_is_valid(m_rebuild_tooltip) && tip_ready) {
        TEKLOG_INFO("item defaults: [6] RebuildTooltip");
        patchlib_method_invoke_args(m_rebuild_tooltip, this, PATCH_NULL, NULL);
        TEKLOG_INFO("item defaults: [7] RebuildTooltip done");
    }
}

/* GetRollablePrefixes 钩子：自定义物品按需补归类（数组此时已扩容） */

static bool
item_check_check_can_use_inner_prefix(patch_handle_t this, void **args,
                                      const patch_method_signature_t *sig_info,
                                      void *result) {

  if (!args || !args[0] || !this) {
    return false; // 非原版物品不打印日志
  }

  bool ignore_cursed = false;
  if (args[1]) {
    ignore_cursed = *(bool *)args[1];
  }

  patch_handle_t args_item = *(patch_handle_t *)args[0];
  int current_item_type = 0;
  patchlib_field_get_value(f_type, args_item, &current_item_type);

  const int base_count = terraria_item_id_get_count();
  const size_t custom_count = tefstd_vector_size(&g_terraria_item_registry);

  // 只处理自定义物品（超出原版范围的 ID）
  const int nid = current_item_type - base_count;
  if (nid < 0 || nid >= (int)custom_count) {
    return false; // 非原版物品不打印日志
  }

  // 调用自定义物品的 can_use
  terraria_item_handle_t **item_handle_ptr =
      tefstd_vector_at(&g_terraria_item_registry, nid);
  if (item_handle_ptr && *item_handle_ptr) {
    terraria_item_handle_t *item_handle = *item_handle_ptr;
    if (item_handle->item_ops.can_use) {
      *(bool *)result = item_handle->item_ops.can_use(item_handle, this,
                                                      args_item, ignore_cursed);
      return true;
    }
  }

  return false;
}

/* Player.ItemCheck_StartActualUse(Item)：真正的「开始使用」入口，比看
 * itemAnimation 更可靠（ItemCheck 返回前 animation 已经 -1 了，
 * 之前用 anim == itemAnimationMax 永远不成立）。 */
static void start_actual_use_postfix(patch_handle_t this, void **args, void *result,
                                     const patch_method_signature_t *sig_info) {
    (void) this;
    (void) result;
    (void) sig_info;
    if (!args || !args[0]) return;
    patch_handle_t item = *(patch_handle_t *) args[0];
    if (!item) return;

    int item_type = 0;
    patchlib_field_get_value(f_type, item, &item_type);
    const int nid = item_type - terraria_item_id_get_count();
    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    if (nid < 0 || nid >= (int) count) return;

    terraria_item_handle_t **pp =
            tefstd_vector_at(&g_terraria_item_registry, (size_t) nid);
    if (!pp || !*pp) return;
    TEKLOG_DEBUG("item use: type=%d", item_type);
    if ((*pp)->item_ops.use)
        (*pp)->item_ops.use(*pp, this, item);
}

static void get_item_name_postfix(patch_handle_t this, void **args,
                                  void *result,
                                  const patch_method_signature_t *sig_info) {
    const int current_item_type = *(int *) args[0];
    const int base_count = terraria_item_id_get_count();
    const size_t custom_count = tefstd_vector_size(&g_terraria_item_registry);

    const int nid = current_item_type - base_count;
    if (nid < 0 || nid >= (int) custom_count) {
        return;
    }

    /* 桌面端 array_at 每次都会新分配一个 GCHandle；逐帧调用会持续泄漏，
     * 而且返回给游戏的句柄没有稳定生命周期。这里按 item type 缓存：
     * 数组句柄只取一次，元素句柄每种类型只取一次，之后复用。 */
    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f_item_name_cache, NULL, &arr);
    if (arr == PATCH_NULL) return;
    patch_handle_t cached_name = PATCH_NULL;
    if (patchlib_array_at(arr, current_item_type, &cached_name) &&
        patchlib_is_valid(cached_name) && result) {
        *(patch_handle_t *) result = cached_name;
    }
    patchlib_free(arr);
}

/* 原版循环只覆盖 ItemID.Count，自定义物品需要逐个补入后置处理列表。
 * Initialize 已建立 ItemsByType；这里再刷一次样本，与原版的延迟物品一致。 */
static void register_items_after_normal_content_sample(void) {
    patch_scope {
        patch_own(item_id, patchlib_type_get_type("Terraria.ID", "ItemID"));
        patch_own(sets, patchlib_type_get_inner_type(item_id, "Sets"));
        if (!patchlib_is_valid(sets)) break;
        patch_own(field, patchlib_type_get_field(
                sets, "ItemsThatAreProcessedAfterNormalContentSample"));
        patch_handle_t list = PATCH_NULL;
        if (patchlib_is_valid(field))
            patchlib_field_get_value(field, PATCH_NULL, &list);
        if (!patchlib_is_valid(list)) break;
        const size_t count = tefstd_vector_size(&g_terraria_item_registry);
        int added = 0;
        for (size_t i = 0; i < count; ++i) {
            terraria_item_handle_t **pp = tefstd_vector_at(&g_terraria_item_registry, i);
            if (pp && *pp && (*pp)->runtime_id >= 0) {
                int id = (*pp)->runtime_id;
                if (patchlib_list_add(list, &id)) added++;
            }
        }
        patchlib_free(list);
        TEKLOG_INFO("registered %d items for post-normal ContentSamples", added);
    }
}

static void content_samples_initialize_postfix(patch_handle_t this, void **args,
                                               void *result,
                                               const patch_method_signature_t *sig_info) {
    (void)this; (void)args; (void)result; (void)sig_info;

    patch_scope {
        patch_own(item_type, patchlib_type_get_type("Terraria", "Item"));
        patch_own(cs_type, patchlib_type_get_type("Terraria.ID", "ContentSamples"));
        if (!patchlib_is_valid(item_type) || !patchlib_is_valid(cs_type)) {
            TEKLOG_ERROR("ContentSamples/Item type not found");
            break;
        }

        /* ---------- 三个字典的字段与类型句柄 ---------- */
        patch_own(f1, patchlib_type_get_field(cs_type, "ItemsByType"));
        patch_own(f2, patchlib_type_get_field(cs_type, "ItemNetIdsByPersistentIds"));
        patch_own(f3, patchlib_type_get_field(cs_type, "ItemPersistentIdsByNetIds"));

        patch_handle_t dict_by_type = PATCH_NULL;
        patch_handle_t dict_net_ids = PATCH_NULL;
        patch_handle_t dict_persist_ids = PATCH_NULL;

        patch_own(t_by_type, PATCH_NULL);
        patch_own(t_net_ids, PATCH_NULL);
        patch_own(t_persist_ids, PATCH_NULL);

        if (patchlib_is_valid(f1)) {
            patchlib_field_get_value(f1, PATCH_NULL, &dict_by_type);
            t_by_type = patchlib_field_get_type_handle(f1);
        }
        if (patchlib_is_valid(f2)) {
            patchlib_field_get_value(f2, PATCH_NULL, &dict_net_ids);
            t_net_ids = patchlib_field_get_type_handle(f2);
        }
        if (patchlib_is_valid(f3)) {
            patchlib_field_get_value(f3, PATCH_NULL, &dict_persist_ids);
            t_persist_ids = patchlib_field_get_type_handle(f3);
        }

        patch_own(m_ctor,
                  patchlib_type_get_method_by_param_count(item_type, ".ctor", 2));

        /* ---------- ItemID.Search 内部字典 ---------- */
        patch_handle_t search_dict = PATCH_NULL;
        patch_handle_t dict_name_to_id = PATCH_NULL;
        patch_handle_t dict_id_to_name = PATCH_NULL;

        patch_own(f_search, PATCH_NULL);
        patch_own(f_name_to_id, PATCH_NULL);
        patch_own(f_id_to_name, PATCH_NULL);
        patch_own(t_name_to_id, PATCH_NULL);
        patch_own(t_id_to_name, PATCH_NULL);

        patch_own(item_id_cls, patchlib_type_get_type("Terraria.ID", "ItemID"));
        if (patchlib_is_valid(item_id_cls)) {
            f_search = patchlib_type_get_field(item_id_cls, "Search");
            if (patchlib_is_valid(f_search))
                patchlib_field_get_value(f_search, PATCH_NULL, &search_dict);

            patch_own(id_dict_cls,
                      patchlib_type_get_type("ReLogic.Reflection", "IdDictionary"));
            if (patchlib_is_valid(id_dict_cls)) {
                f_name_to_id = patchlib_type_get_field(id_dict_cls, "_nameToId");
                f_id_to_name = patchlib_type_get_field(id_dict_cls, "_idToName");
                if (patchlib_is_valid(f_name_to_id))
                    t_name_to_id = patchlib_field_get_type_handle(f_name_to_id);
                if (patchlib_is_valid(f_id_to_name))
                    t_id_to_name = patchlib_field_get_type_handle(f_id_to_name);
            }

            if (patchlib_is_valid(search_dict)) {
                if (patchlib_is_valid(f_name_to_id))
                    patchlib_field_get_value(f_name_to_id, search_dict, &dict_name_to_id);
                if (patchlib_is_valid(f_id_to_name))
                    patchlib_field_get_value(f_id_to_name, search_dict, &dict_id_to_name);
            }
        }

        /* ---------- 遍历自定义物品 ---------- */
        const size_t custom_count = tefstd_vector_size(&g_terraria_item_registry);
        int registered = 0;

        for (size_t i = 0; i < custom_count; ++i) {
            terraria_item_handle_t **pp =
                    tefstd_vector_at(&g_terraria_item_registry, i);
            if (!pp || !*pp) continue;

            const terraria_item_handle_t *h = *pp;
            if (h->runtime_id < 0) continue;

            int item_id = h->runtime_id;

            patch_handle_t item = PATCH_NULL;
            patch_handle_t variant = PATCH_NULL;
            void *ctor_args[2] = { &item_id, &variant };
            patchlib_constructor_invoke(m_ctor, &item, ctor_args);

            if (!patchlib_dictionary_set_value_typed(dict_by_type, t_by_type,
                                                     &item_id, &item))
                TEKLOG_WARN("ItemsByType set failed: id=%d", item_id);

            const char *loader = h->parent_modloader_id ? h->parent_modloader_id : "?";
            const char *mod    = h->parent_id           ? h->parent_id           : "?";
            const char *name   = h->internal_name       ? h->internal_name       : "?";

            const size_t persist_len =
                    strlen(loader) + 1 + strlen(mod) + 1 + strlen(name) + 1;
            char *persist_id = malloc(persist_len);
            if (!persist_id) {
                TEKLOG_WARN("malloc persist_id failed: id=%d", item_id);
                patchlib_free(item);
                continue;
            }
            snprintf(persist_id, persist_len, "%s_%s_%s", loader, mod, name);

            patch_handle_t str_obj = patchlib_string_create(persist_id);
            free(persist_id);

            if (patchlib_is_valid(str_obj)) {
                if (!patchlib_dictionary_set_value_typed(dict_net_ids, t_net_ids,
                                                         &str_obj, &item_id))
                    TEKLOG_WARN("NetIds set failed: id=%d", item_id);

                if (!patchlib_dictionary_set_value_typed(dict_persist_ids,
                                                         t_persist_ids, &item_id,
                                                         &str_obj))
                    TEKLOG_WARN("PersistIds set failed: id=%d", item_id);

                if (patchlib_is_valid(dict_name_to_id) &&
                    patchlib_is_valid(t_name_to_id)) {
                    if (!patchlib_dictionary_set_value_typed(dict_name_to_id,
                                                             t_name_to_id, &str_obj,
                                                             &item_id))
                        TEKLOG_WARN("Search nameToId set failed: id=%d", item_id);
                }
                if (patchlib_is_valid(dict_id_to_name) &&
                    patchlib_is_valid(t_id_to_name)) {
                    if (!patchlib_dictionary_set_value_typed(dict_id_to_name,
                                                             t_id_to_name, &item_id,
                                                             &str_obj))
                        TEKLOG_WARN("Search idToName set failed: id=%d", item_id);
                }
            }

            patchlib_free(str_obj);
            patchlib_free(item);

            registered++;
        }

        TEKLOG_INFO("registered %d custom items into ContentSamples", registered);
        register_items_after_normal_content_sample();
    }
}

/* RebuildItemCreativeSortingIDsAfterRecipesAreSetUp 会清空整个字典，
 * 所以必须在其 postfix 中为自定义物品重新构造排序值。 */
static void rebuild_item_creative_sorting_postfix(
        patch_handle_t this, void **args, void *result,
        const patch_method_signature_t *sig_info) {
    (void)this; (void)args; (void)result; (void)sig_info;
    patch_scope {
        patch_own(cs, patchlib_type_get_type("Terraria.ID", "ContentSamples"));
        patch_own(f_sort, patchlib_type_get_field(cs, "ItemCreativeSortingId"));
        patch_handle_t sort = PATCH_NULL;
        if (patchlib_is_valid(f_sort))
            patchlib_field_get_value(f_sort, PATCH_NULL, &sort);
        patch_own(t_sort, patchlib_is_valid(f_sort)
                ? patchlib_field_get_type_handle(f_sort) : PATCH_NULL);
        if (!patchlib_is_valid(sort) || !patchlib_is_valid(t_sort)) {
            patchlib_free(sort);
            break;
        }
        const size_t count = tefstd_vector_size(&g_terraria_item_registry);
        int added = 0;
        for (size_t i = 0; i < count; ++i) {
            terraria_item_handle_t **pp = tefstd_vector_at(&g_terraria_item_registry, i);
            if (!pp || !*pp || (*pp)->runtime_id < 0) continue;
            int id = (*pp)->runtime_id;
            /* GetItemGroup 的 out 参数及值类型构造函数都会经过桌面 Mono
             * 的不安全 runtime-invoke 路径。EverythingElse=11000，排序值 0；
             * 使用固定回退可保证自定义物品稳定出现在创意菜单末尾。 */
            int value[3] = { id, 11000, 0 };
            if (patchlib_dictionary_set_value_typed(sort, t_sort, &id, value))
                added++;
        }
        patchlib_free(sort);
        TEKLOG_INFO("registered %d custom item creative sorting entries", added);
    }
}

#if !defined(__ANDROID__)
/* Older desktop loaders return the managed bool but do not copy out int
 * values back to native memory. Let Terraria count if that happens. */
static bool add_research_progress(patch_handle_t query, patch_handle_t tracker,
                                  int id, int *researched, int *total) {
    int have = -1, needed = -1;
    bool eligible = false;
    void *args[] = { &id, &have, &needed };
    if (!patchlib_method_invoke_args(query, tracker, &eligible, args))
        return false;
    if (!eligible) return true;
    if (have < 0 || needed <= 0) return false;
    ++*total;
    if (have >= needed) ++*researched;
    return true;
}

/* PC 的 Harmony postfix 不能安全写 out 参数，因此用 prefix 完整复刻原统计，
 * 写完两个 out 后跳过原方法。 */
static bool count_fully_researched_items_prefix(
        patch_handle_t this, void **args,
        const patch_method_signature_t *sig_info, void *result) {
    (void)result; (void)sig_info;
    if (!patchlib_is_valid(this) || !args || !args[0] || !args[1]) return false;
    bool completed = false;
    patch_scope {
        patch_own(cls, patchlib_type_get_type("Terraria.GameContent.Creative",
                                               "ItemsSacrificedUnlocksTracker"));
        patch_own(m_try, patchlib_type_get_method_by_param_count(
                cls, "TryGetSacrificeNumbers", 3));
        if (!patchlib_is_valid(m_try)) break;
        int researched = 0, total = 0;
        const int base = terraria_item_id_get_count();
        bool valid = true;
        for (int id = 0; valid && id < base; ++id)
            valid = add_research_progress(m_try, this, id, &researched, &total);
        const size_t count = tefstd_vector_size(&g_terraria_item_registry);
        for (size_t i = 0; valid && i < count; ++i) {
            terraria_item_handle_t **pp = tefstd_vector_at(&g_terraria_item_registry, i);
            if (!pp || !*pp || (*pp)->runtime_id < 0 || (*pp)->sacrifice_count <= 0)
                continue;
            valid = add_research_progress(m_try, this, (*pp)->runtime_id, &researched, &total);
        }
        if (!valid || total == 0) break;
        **(int **)args[0] = researched;
        **(int **)args[1] = total;
        completed = true;
    }
    return completed;
}
#endif

static void creative_item_sacrifices_catalog_initialize_postfix(
        patch_handle_t this, void **args, void *result,
        const patch_method_signature_t *sig_info)
{
    (void)args; (void)result; (void)sig_info;

    if (!patchlib_is_valid(this)) {
        TEKLOG_ERROR("CreativeItemSacrificesCatalog.Initialize: this invalid");
        return;
    }

    patch_handle_t cls = patchlib_type_get_type(
        "Terraria.GameContent.Creative", "CreativeItemSacrificesCatalog");
    if (!patchlib_is_valid(cls)) {
        TEKLOG_ERROR("CreativeItemSacrificesCatalog type not found");
        return;
    }

    patch_handle_t field = patchlib_type_get_field(
        cls, "_sacrificeCountNeededByItemId");
    if (!patchlib_is_valid(field)) {
        TEKLOG_ERROR("field _sacrificeCountNeededByItemId not found");
        patchlib_free(cls);
        return;
    }

    patch_handle_t dict = PATCH_NULL;
    patchlib_field_get_value(field, this, &dict);
    if (!patchlib_is_valid(dict)) {
        TEKLOG_ERROR("failed to get sacrifice dict");
        patchlib_free(field);
        patchlib_free(cls);
        return;
    }

    // 字典的闭合泛型类型句柄（用于 set_Item，避免 il2cpp_object_get_class）
    patch_handle_t dict_type = patchlib_field_get_type_handle(field);

    /* ---------- 遍历所有自定义物品 ---------- */
    const size_t custom_count = tefstd_vector_size(&g_terraria_item_registry);
    int registered = 0;

    for (size_t i = 0; i < custom_count; ++i) {
        terraria_item_handle_t **pp =
            tefstd_vector_at(&g_terraria_item_registry, i);
        if (!pp || !*pp) continue;

        terraria_item_handle_t *h = *pp;
        if (h->runtime_id < 0) continue;

        int item_id = h->runtime_id;
        int sacrifice_count = h->sacrifice_count;

        /* 研究数量 <= 0 的物品不注册（不可研究） */
        if (sacrifice_count <= 0) {
            TEKLOG_DEBUG("skip sacrifice reg: id=%d count=%d",
                         item_id, sacrifice_count);
            continue;
        }

        if (patchlib_dictionary_set_value_typed(dict, dict_type, &item_id,
                                                &sacrifice_count))
            registered++;
        else
            TEKLOG_WARN("sacrifice set failed: id=%d", item_id);
    }

    TEKLOG_INFO("registered %d sacrifice entries", registered);

    /* ---------- 清理 ----------
       注意：dict 是从字段读出的引用，由游戏持有，不要 free */
    patchlib_free(dict_type);
    patchlib_free(field);
    patchlib_free(cls);
}

// 比较函数（用于 qsort）
static int compare_item(const void *a, const void *b) {
    const terraria_item_handle_t *item_a = *(const terraria_item_handle_t **) a;
    const terraria_item_handle_t *item_b = *(const terraria_item_handle_t **) b;

    /* 先按 modloader 字典序 */
    int cmp = strcmp(item_a->parent_modloader_id, item_b->parent_modloader_id);
    if (cmp != 0)
        return cmp;

    /* 同一 modloader 内按 mod id 字典序 */
    cmp = strcmp(item_a->parent_id, item_b->parent_id);
    if (cmp != 0)
        return cmp;

    /* 同一 mod 内按 internal_name 字典序 */
    return strcmp(item_a->internal_name, item_b->internal_name);
}

// 初始化

static void resize_array(const char *ns, const char *cls, const char *fid,
                         patch_handle_t type, int nsize, void *dvalue,
                         bool allow_create);

static void install_instance_item_array_hooks(void);

#if !__ANDROID__
// PC端：AssetInitializer.LoadTextures 会按 TextureAssets.Item 的新长度遍历，
// 并读取 ItemID.Sets.TextureCopyLoad[i]（原版长度只有 ItemID.Count），
// 导致 IndexOutOfRangeException 中断整个贴图加载（表现为游戏无贴图）。
// 同时该函数会用原版 Images/Item_x 覆盖自定义物品贴图。
// 因此：1) resize 时同步扩充 TextureCopyLoad；2) LoadTextures
// 之后重新写入自定义贴图。
static void load_textures_postfix(patch_handle_t this, void **args,
                                  void *result,
                                  const patch_method_signature_t *sig_info) {
    TEKLOG_INFO("AssetInitializer.LoadTextures postfix: re-applying custom item "
        "textures");
    terraria_item_manager_init_texture2d();
    /* LoadTextures 会用 Images/NPC_x / Projectile_x 把整个数组覆盖一遍，
     * 自定义 id 没有对应文件，必须在这里重新写回。 */
    terraria_npc_manager_init_texture2d();

    /* 外观贴图必须等这里结束再写 Acc*，否则 AssetInitializer 会去找
     * 不存在的 Images/Acc_Back_<i>。 */
    g_accessory_assets_loaded = true;
    apply_pending_accessories_now();
}
#endif

// 一次性扩容 ItemID.Sets 中所有长度为 ItemID.Count 的静态数组。
// 游戏代码大量按 item.type
// 索引这些集合（ItemIconPulse、TrapSigned、TextureCopyLoad 等），
// 任何一个没扩容都会导致绘制自定义物品时
// IndexOutOfRangeException（表现为图标"透明"或崩溃）。 一次性扩容 ItemID.Sets
// 中所有长度为 ItemID.Count 的静态数组。 游戏代码大量按 item.type
// 索引这些集合（ItemIconPulse、TrapSigned、TextureCopyLoad 等），
// 任何一个没扩容都会导致绘制自定义物品时
// IndexOutOfRangeException（表现为图标"透明"或崩溃）。
// 扩容后把新槽位填成“该集合的默认值”。
// SetFactory 生成的集合大多有非 0 默认值（ToolTipDamageMultiplier=1、
// BonusMeleeSpeedMultiplier=1、SortingPriority*=-1 等），而 array_resize 只把
// 新槽清零，会导致自定义物品“伤害显示 0 / 攻击速度 0 / 不能排序”。
// 这里用原数组里出现次数最多的元素作为默认值填充（对 bool/int/float 集合即 factory 默认值）。
static void fill_new_slots_with_modal(patch_handle_t old_array,
                                      patch_handle_t new_array,
                                      const size_t old_len,
                                      const size_t new_len) {
    enum { MAX_UNIQ = 64, EBUF = 256 };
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
    for (int j = 1; j < nu; ++j) {
        if (counts[j] > counts[best])
            best = j;
    }
    for (size_t i = old_len; i < new_len; ++i) {
        if (!patchlib_array_set(new_array, i, vals[best]))
            break; // 某些结构/引用元素无法写入，保持默认(0/null)即可
    }
}

static void resize_all_class_sets(const char *ns, const char *cls,
                                  const char *inner, const int base_count,
                                  const int new_size) {
    patch_handle_t sets_class = patchlib_type_get_type(ns, cls);
    if (inner) {
        patch_handle_t new_sets_class =
                patchlib_type_get_inner_type(sets_class, inner);
        patchlib_free(sets_class);
        sets_class = new_sets_class;
    }

    if (!patchlib_is_valid(sets_class)) {
        TEKLOG_ERROR("resize_all_class_sets: Failed to get %s.%s", ns, cls);
        return;
    }

    tefstd_vector_t fields;
    tefstd_vector_init(&fields, sizeof(patch_handle_t));
    patchlib_type_get_fields(sets_class, false, &fields);
    if (!fields.data || fields.size <= 0) {
        TEKLOG_ERROR("resize_all_class_sets: Failed to get fields of %s.%s", ns,
                     cls);
        patchlib_free(sets_class);
        tefstd_vector_destroy(&fields);
        return;
    }

    // ⭐ 需要排除的字段名称（非数组、List、长度不等于 ItemID.Count 的数组等）
    //
    // 注意：FoodParticleColors / DrinkParticleColors（Color[][]）以及若干可空数组
    // （NetUseSoundSync 等）也按 type 索引、长度等于 ItemID.Count，**必须一起扩容**；
    // 否则游戏用自定义 id 索引时会抛 IndexOutOfRangeException，被
    // Main.ignoreErrors 静默吞掉，导致 ItemCheck 半途中断（近战命中、射击等失效）。

    int resized = 0;
    int skipped = 0;
    int error = 0;
    int skip_excluded = 0, skip_invalid = 0, skip_len = 0;
    char skip_sample[256];
    skip_sample[0] = 0;

    for (size_t i = 0; i < fields.size; i++) {
        const char *EXCLUDED_FIELDS[] = {
            // 非数组
            "Factory", "DD2BannerEffect", "DefaultKillsForBannerNeeded", "Count",

            // List<T> 类型
            "ItemsThatAreProcessedAfterNormalContentSample", "NonColorfulDyeItems",

            // Dictionary<int, Dictionary<int, int>>（AmmoID.Sets）：不是数组，
            // 也不按物品 type 索引（键是弹药 type，值是发射器 -> 弹幕的映射）。
            // 若被当成数组做 array_length/array_resize，移动端会按对象内存布局
            // 读出一个假的 "长度"，最坏情况把字典字段替换成数组。
            "SpecificLauncherAmmoProjectileMatches",

            // 按「染料 shader id」索引，不是物品 type：
            // DyeInitializer.Load 把它重建为 new bool[shaderId+1]，
            // Player.IsColorfulDye(int dye) 传入的是 Player.dye 槽里的 shader id。
            "ColorfulDyeValues",

            // 长度不等于 ItemID.Count 的数组
            "ItemsForStuffCannon", "Workbenches"
        };
        patch_handle_t field = *(patch_handle_t *) tefstd_vector_at(&fields, i);
        if (!patchlib_is_valid(field)) {
            error++;
            continue;
        }

        const char *name = patchlib_field_get_name(field);

        // ⭐ 检查是否在排除列表中
        bool excluded = false;
        for (size_t j = 0; j < sizeof(EXCLUDED_FIELDS) / sizeof(EXCLUDED_FIELDS[0]);
             j++) {
            if (name && strcmp(name, EXCLUDED_FIELDS[j]) == 0) {
                excluded = true;
                break;
            }
        }

        if (excluded) {
            TEKLOG_DEBUG("resize_all_itemid_sets: skipping excluded field: %s",
                         name ? name : "?");
            patchlib_free(field);
            skipped++;
            skip_excluded++;
            {
                size_t used = strlen(skip_sample);
                if (used < sizeof(skip_sample)) {
                    snprintf(skip_sample + used, sizeof(skip_sample) - used,
                             "%s(excl) ", name ? name : "?");
                }
            }
            continue;
        }

        // 获取字段值（数组实例）
        patch_handle_t array = PATCH_NULL;
        patchlib_field_get_value(field, NULL, &array);

        if (!array) {
            TEKLOG_DEBUG("resize_all_itemid_sets: invalid array for %s",
                         name ? name : "?");
            patchlib_free(field);
            skipped++;
            skip_invalid++;
            {
                size_t used = strlen(skip_sample);
                if (used < sizeof(skip_sample)) {
                    snprintf(skip_sample + used, sizeof(skip_sample) - used,
                             "%s(null) ", name ? name : "?");
                }
            }
            continue;
        }

        // 检查数组长度是否匹配 base_count。
        // 允许 ±8 的偏差：1.4.5.8 里有几张表长度是 6195/6197，
        // 严格相等会漏掉它们；自定义 id 一索引就 IndexOutOfRange，
        // 异常被 Main.ignoreErrors 吞掉，表现为 ItemCheck 半途中断。
        const size_t len = patchlib_array_length(array);
        const bool near_base =
                len + 8 >= (size_t) base_count && len < (size_t) new_size;
        if (!near_base) {
            if (len < (size_t) new_size && len + 32 >= (size_t) base_count) {
                TEKLOG_WARN("ItemID.Sets.%s len=%zu (base=%d) 未扩容",
                            name ? name : "?", len, base_count);
            } else {
                TEKLOG_DEBUG("resize_all_itemid_sets: skipping %s (len=%zu, expected=%d)",
                             name ? name : "?", len, base_count);
            }
            patchlib_free(field);
            patchlib_free(array);
            skipped++;
            skip_len++;
            {
                size_t used = strlen(skip_sample);
                if (used < sizeof(skip_sample)) {
                    snprintf(skip_sample + used, sizeof(skip_sample) - used,
                             "%s(len%zu) ", name ? name : "?", len);
                }
            }
            continue;
        }

        // ⭐ 执行扩容（传入默认值）
        patch_handle_t new_array = patchlib_array_resize(array, new_size, NULL);

        if (patchlib_is_valid(new_array)) {
            /* ForceConsumption 是 bool?[]：自定义槽必须保持 null，表示继续走
             * Player 的普通 consumable 判定。true/false 都会强制覆盖该判定。 */
            if (!name || strcmp(name, "ForceConsumption") != 0)
                fill_new_slots_with_modal(array, new_array, len, (size_t) new_size);
            patchlib_field_set_value(field, NULL, &new_array);
            if (len != (size_t) base_count)
                TEKLOG_INFO("ItemID.Sets.%s len=%zu -> %d (near-base)",
                            name ? name : "?", len, new_size);
            TEKLOG_DEBUG(
                "resize_all_itemid_sets: ✅ resized ItemID.Sets.%s (%zu -> %d)",
                name ? name : "?", len, new_size);
            patchlib_free(new_array);
            resized++;
        } else {
            TEKLOG_ERROR("resize_all_itemid_sets: failed to resize %s",
                         name ? name : "?");
            error++;
        }

        patchlib_free(field);
        patchlib_free(array);
    }

    tefstd_vector_destroy(&fields);

    TEKLOG_INFO("resize_all_class_sets: %s.%s resized=%d skipped=%d "
                "(excluded=%d invalid=%d lenMismatch=%d base=%d) errors=%d",
                ns, cls, resized, skipped, skip_excluded, skip_invalid,
                skip_len, base_count, error);
    if (skipped && skip_sample[0])
        TEKLOG_DEBUG("  skip sample: %s", skip_sample);
    patchlib_free(sets_class);
}

// 一次性扩容所有按 ItemID.Count 定长、按物品 type 索引的静态集合类：
// - ItemID.Sets：116 个集合（ItemIconPulse、TrapSigned、TextureCopyLoad 等）
// - PrefixLegacy+ItemSets：7 个 bool[]（Item.Prefix 掷前缀路径，无边界检查，
//   合成产物 Prefix(-1) 时越界导致材料消耗但物品消失）
// - AmmoID+Sets：3 个 bool[]（弹药类型判断，无边界检查）
static void resize_all_itemid_sets(const int base_count, const int new_size) {
    resize_all_class_sets("Terraria.ID", "ItemID", "Sets", base_count, new_size);
    resize_all_class_sets("Terraria.GameContent.Prefixes", "PrefixLegacy",
                          "ItemSets", base_count, new_size);
    resize_all_class_sets("Terraria.ID", "AmmoID", "Sets", base_count, new_size);
}

// Main.itemAnimations 是 DrawAnimation[ItemID.Count]，
// 绘制自定义物品图标（ItemSlot.DrawItemIcon / Main.LoadItem /
// 更新动画等）时会按 type 索引，必须同步扩容。 新增区域为
// null，表示自定义物品没有动画帧，符合预期。
static void resize_item_animations(const int new_size, const bool allow_create) {
    patch_handle_t draw_animation_class =
            patchlib_type_get_type("Terraria.DataStructures", "DrawAnimation");
    if (!patchlib_is_valid(draw_animation_class)) {
        TEKLOG_ERROR("resize_item_animations: Failed to get DrawAnimation class");
        return;
    }

    patch_handle_t main_class = patchlib_type_get_type("Terraria", "Main");
    if (!patchlib_is_valid(main_class)) {
        TEKLOG_ERROR("resize_item_animations: Failed to get Main class");
        patchlib_free(draw_animation_class);
        return;
    }

    patch_handle_t field = patchlib_type_get_field(main_class, "itemAnimations");
    if (patchlib_is_valid(field)) {
        resize_array("Terraria", "Main", "itemAnimations", draw_animation_class,
                     new_size, NULL, allow_create);
        patchlib_free(field);
    } else {
        TEKLOG_ERROR(
            "resize_item_animations: Failed to get Main.itemAnimations field");
    }

    patchlib_free(main_class);
    patchlib_free(draw_animation_class);
}

// Lang._itemTooltipCache / _itemNameCache 按 ItemID.Count 定长，且
// GetTooltip 无边界检查，自定义物品悬停取 tooltip 时直接越界。
// 扩容后 _itemTooltipCache 新槽位填充 ItemTooltip.None，避免返回 null 引发
// NRE。
static void resize_lang_caches(const int base_count, const int new_size,
                               const bool allow_create) {
    patch_handle_t tooltip_class =
            patchlib_type_get_type("Terraria.UI", "ItemTooltip");
    patch_handle_t name_class =
            patchlib_type_get_type("Terraria.Localization", "LocalizedText");
    if (!patchlib_is_valid(tooltip_class) || !patchlib_is_valid(name_class)) {
        TEKLOG_ERROR(
            "resize_lang_caches: Failed to get ItemTooltip/LocalizedText class");
        if (patchlib_is_valid(tooltip_class))
            patchlib_free(tooltip_class);
        if (patchlib_is_valid(name_class))
            patchlib_free(name_class);
        return;
    }

    patch_handle_t f_none = patchlib_type_get_field(tooltip_class, "None");
    patch_handle_t none = PATCH_NULL;
    if (patchlib_is_valid(f_none))
        patchlib_field_get_value(f_none, NULL, &none);
    // 新槽位必须填充 ItemTooltip.None，否则 Lang.GetTooltip() 会返回 null，
    // 经 Item.RebuildTooltip() 写入 ToolTip 后在渲染提示时 NRE。
    resize_array("Terraria", "Lang", "_itemTooltipCache", tooltip_class,
                 new_size, none ? &none : NULL, allow_create);

    if (none)
        patchlib_free(none);
    if (patchlib_is_valid(f_none))
        patchlib_free(f_none);

    // _itemNameCache: LocalizedText[]，新槽位填 LocalizedText.Empty
    // （GetItemName 的钩子会读取该数组，null 会被写回到返回值）。
    patch_handle_t f_empty = patchlib_type_get_field(name_class, "Empty");
    patch_handle_t empty = PATCH_NULL;
    if (patchlib_is_valid(f_empty))
        patchlib_field_get_value(f_empty, NULL, &empty);
    resize_array("Terraria", "Lang", "_itemNameCache", name_class, new_size,
                 empty ? &empty : NULL, allow_create);
    if (empty)
        patchlib_free(empty);
    if (patchlib_is_valid(f_empty))
        patchlib_free(f_empty);

    // _layerIndexForItemType: int[]（GetSortingLayerIndex 无边界检查，
    // 物品进背包触发排序时按 type 索引，越界导致物品"消失"）
    patch_handle_t int32_type = patchlib_get_basic_type(PATCH_INT32);
    resize_array("Terraria.UI", "ItemSorting", "_layerIndexForItemType",
                 int32_type, new_size, NULL, allow_create);
    patchlib_free(int32_type);

    patchlib_free(tooltip_class);
    patchlib_free(name_class);
}

// ArmorSetBonuses.SetsContaining 是锯齿数组 ArmorSetBonus[ItemID.Count][]，
// tooltip 生成直接按 item.type 索引且无边界检查。
// 扩容后新槽位填充 vanilla BuildLookup 使用的共享空数组（取 [0] 复用），否则
// foreach null 会 NRE。
static void resize_armor_set_bonuses(const int base_count, const int new_size) {
    patch_handle_t bonus_class =
            patchlib_type_get_type("Terraria.DataStructures", "ArmorSetBonuses");
    if (!patchlib_is_valid(bonus_class)) {
        TEKLOG_ERROR(
            "resize_armor_set_bonuses: Failed to get ArmorSetBonuses class");
        return;
    }

    patch_handle_t f_sets =
            patchlib_type_get_field(bonus_class, "SetsContaining");
    if (!patchlib_is_valid(f_sets)) {
        TEKLOG_ERROR(
            "resize_armor_set_bonuses: Failed to get SetsContaining field");
        patchlib_free(bonus_class);
        return;
    }

    patch_handle_t old_array = PATCH_NULL;
    patchlib_field_get_value(f_sets, NULL, &old_array);
    if (old_array) {
        if ((size_t) base_count == patchlib_array_length(old_array)) {
            patch_handle_t empty = PATCH_NULL;
            if (patchlib_array_at(old_array, 0, &empty) && empty) {
                patch_handle_t new_array =
                        patchlib_array_resize(old_array, (size_t) new_size, NULL);
                if (patchlib_is_valid(new_array)) {
                    for (int i = base_count; i < new_size; i++) {
                        patchlib_array_set(new_array, (size_t) i, &empty);
                    }
                    patchlib_field_set_value(f_sets, NULL, &new_array);
                    TEKLOG_INFO("resize_armor_set_bonuses: ✅ SetsContaining resized to "
                                "%d (empty slots filled)",
                                new_size);
                    patchlib_free(new_array);
                }
                patchlib_free(empty);
            } else {
                TEKLOG_ERROR(
                    "resize_armor_set_bonuses: Failed to read SetsContaining[0]");
            }
        }
        patchlib_free(old_array);
    }

    patchlib_free(f_sets);
    patchlib_free(bonus_class);
}

// ============================================================================
// 背包「整理」(ItemSorting) 兼容
//
// ItemSorting.SetupWhiteLists 只用原版物品构建 _layerWhiteLists；
// ItemSortingLayer.Validate 会按白名单过滤，自定义物品 type 不在任何白名单里
// 就会被所有分类层丢弃，变成“剩余项”。而 Sort 的放置循环按各分类层的计数
// (_sort_counts) 递减，剩余项不在计数内 —— 无处安放时 _sort_counts[0] 越界抛
// 异常，此时背包已被清空、物品还在缓存里，表现为“整理后物品消失”。
//
// 在每次 SetupWhiteLists 之后把自定义 type 追加进兜底层白名单即可。
static void inject_sorting_whitelists() {
    if (!patchlib_is_valid(f_item_sorting_whitelists))
        return;

    patch_handle_t dict = PATCH_NULL;
    patchlib_field_get_value(f_item_sorting_whitelists, PATCH_NULL, &dict);
    if (!patchlib_is_valid(dict))
        return;

    // 兜底两层：Not Trash（按稀有度）与 Trash（无条件收尾）
    static const char *names[] = {"Last - Not Trash", "Last - Trash"};

#if defined(__ANDROID__)
    // Android：用内核封装的字典/列表 API（内部走 il2cpp_object_get_class，手机端可用）
    for (size_t n = 0; n < sizeof(names) / sizeof(names[0]); ++n) {
        patch_handle_t key = patchlib_string_create(names[n]);
        if (!patchlib_is_valid(key))
            continue;
        patch_handle_t list = PATCH_NULL;
        if (patchlib_dictionary_get_value(dict, &key, &list) &&
            patchlib_is_valid(list)) {
            for (size_t i = 0;
                 i < tefstd_vector_size(&g_terraria_item_registry); ++i) {
                terraria_item_handle_t **pp =
                        tefstd_vector_at(&g_terraria_item_registry, i);
                if (!pp || !*pp || (*pp)->runtime_id < 0)
                    continue;
                const int id = (*pp)->runtime_id;
                patchlib_list_add(list, &id);
            }
            patchlib_free(list);
        }
        patchlib_free(key);
    }
#else
    // 桌面端：il2cpp_object_get_class 对泛型实例会返回坏句柄 → 崩。
    // 改用字段类型句柄取 get_Item，再用其返回类型句柄取 Add，自行 invoke。
    patch_handle_t dict_type =
            patchlib_field_get_type_handle(f_item_sorting_whitelists);
    if (!patchlib_is_valid(dict_type)) {
        patchlib_free(dict);
        return;
    }
    patch_handle_t m_get =
            patchlib_type_get_method_by_param_count(dict_type, "get_Item", 1);
    if (!patchlib_is_valid(m_get)) {
        patchlib_free(dict_type);
        patchlib_free(dict);
        return;
    }

    patch_method_signature_t sig;
    const bool sig_ok = patchlib_method_get_signature(m_get, &sig);
    patch_handle_t m_add = PATCH_NULL;
    if (sig_ok && patchlib_is_valid(sig.return_type_handle))
        m_add = patchlib_type_get_method_by_param_count(sig.return_type_handle,
                                                        "Add", 1);

    for (size_t n = 0; n < sizeof(names) / sizeof(names[0]); ++n) {
        patch_handle_t key = patchlib_string_create(names[n]);
        if (!patchlib_is_valid(key))
            continue;
        patch_handle_t list = PATCH_NULL;
        void *gargs[1] = {&key};
        const bool got = patchlib_method_invoke_args(m_get, dict, &list, gargs);
        if (got && patchlib_is_valid(list)) {
            if (patchlib_is_valid(m_add)) {
                for (size_t i = 0;
                     i < tefstd_vector_size(&g_terraria_item_registry); ++i) {
                    terraria_item_handle_t **pp =
                            tefstd_vector_at(&g_terraria_item_registry, i);
                    if (!pp || !*pp || (*pp)->runtime_id < 0)
                        continue;
                    int id = (*pp)->runtime_id;
                    void *aargs[1] = {&id};
                    patchlib_method_invoke_args(m_add, list, PATCH_NULL, aargs);
                }
            }
            patchlib_free(list);
        }
        patchlib_free(key);
    }

    if (patchlib_is_valid(m_add))
        patchlib_free(m_add);
    if (sig_ok)
        patchlib_method_signature_free(&sig);
    patchlib_free(m_get);
    patchlib_free(dict_type);
#endif

    patchlib_free(dict);
}

static void setup_white_lists_postfix(patch_handle_t this, void **args,
                                      void *result,
                                      const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    inject_sorting_whitelists();

    /* SetupWhiteLists 只给原版物品写索引；扩容新槽默认是 0，会被快速
     * 堆叠误判成最高优先级。自定义物品统一落到最后的兜底层。 */
    if (!patchlib_is_valid(f_item_sorting_layer_indexes) ||
        !patchlib_is_valid(f_item_sorting_layer_count))
        return;
    patch_handle_t indexes = PATCH_NULL;
    int layer_count = 0;
    patchlib_field_get_value(f_item_sorting_layer_indexes, PATCH_NULL, &indexes);
    patchlib_field_get_value(f_item_sorting_layer_count, PATCH_NULL, &layer_count);
    if (!patchlib_is_valid(indexes) || layer_count <= 0) {
        if (patchlib_is_valid(indexes))
            patchlib_free(indexes);
        return;
    }
    const int fallback = layer_count - 1;
    const size_t length = patchlib_array_length(indexes);
    for (size_t i = 0; i < tefstd_vector_size(&g_terraria_item_registry); ++i) {
        terraria_item_handle_t **pp =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (pp && *pp && (*pp)->runtime_id >= 0 &&
            (size_t) (*pp)->runtime_id < length)
            patchlib_array_set(indexes, (size_t) (*pp)->runtime_id,
                               (void *) &fallback);
    }
    patchlib_free(indexes);
}

void terraria_item_manager_init() {
    if (!tefstd_vector_init(&g_terraria_item_registry,
                            sizeof(terraria_item_handle_t *)))
        return;

    terraria_item_manager_register_item(&unknown_item);


    {
        patch_handle_t content_samples =
                patchlib_type_get_type("Terraria.ID", "ContentSamples");

        // 获取 Initialize 方法
        //    Initialize 通常是静态无参方法
        patch_handle_t init_method =
                patchlib_type_get_method_by_param_count(content_samples, "Initialize", 0);

        // 安装 Postfix Hook（prefix 传 NULL，只要 postfix）
        patchlib_install_prepost_hook(init_method,
                                      NULL, // 不需要 prefix
                                      content_samples_initialize_postfix); // postfix
        patch_handle_t rebuild_sort = patchlib_type_get_method_by_param_count(
                content_samples, "RebuildItemCreativeSortingIDsAfterRecipesAreSetUp", 0);
        patchlib_install_prepost_hook(rebuild_sort, NULL,
                                      rebuild_item_creative_sorting_postfix);
        patchlib_free(rebuild_sort);
    }

#if !defined(__ANDROID__)
    /* 手机端没有研究菜单；保留原版统计即可。Android 的 libil2cpp 直接
     * ABI 在带多个 out 参数的研究查询上会崩溃，不能复用桌面 prefix。 */
    patch_handle_t research_tracker = patchlib_type_get_type(
            "Terraria.GameContent.Creative", "ItemsSacrificedUnlocksTracker");
    patch_handle_t count_researched = patchlib_type_get_method_by_param_count(
            research_tracker, "CountFullyResearchedItems", 2);
    patchlib_install_prepost_hook(count_researched,
                                  count_fully_researched_items_prefix, NULL);
    patchlib_free(count_researched);
    patchlib_free(research_tracker);
#endif

    patch_handle_t creative_item_sacrifices_catalog_cls = patchlib_type_get_type("Terraria.GameContent.Creative", "CreativeItemSacrificesCatalog");
    patch_handle_t creative_item_sacrifices_catalog_initialize = patchlib_type_get_method_by_param_count(creative_item_sacrifices_catalog_cls, "Initialize", 0);
    patchlib_install_prepost_hook(creative_item_sacrifices_catalog_initialize,
                                  NULL, // 不需要 prefix
                                  creative_item_sacrifices_catalog_initialize_postfix); // postfix

    patchlib_free(creative_item_sacrifices_catalog_cls);
    patchlib_free(creative_item_sacrifices_catalog_initialize);

    patch_handle_t item_id_class =
            patchlib_type_get_type("Terraria.ID", "ItemID");
    item_id_count = patchlib_type_get_field(item_id_class, "Count");

    patch_handle_t item_class = patchlib_type_get_type("Terraria", "Item");
    f_type = patchlib_type_get_field(item_class, "type");
    f_accessory = patchlib_type_get_field(item_class, "accessory");
    f_vanity = patchlib_type_get_field(item_class, "vanity");
    f_stack = patchlib_type_get_field(item_class, "stack");
    f_material = patchlib_type_get_field(item_class, "material");
    {
        patch_handle_t item_id_sets =
                patchlib_type_get_inner_type(item_id_class, "Sets");
        if (patchlib_is_valid(item_id_sets)) {
            f_is_a_material =
                    patchlib_type_get_field(item_id_sets, "IsAMaterial");
            patchlib_free(item_id_sets);
        }
    }
    m_rebuild_tooltip = patchlib_type_get_method_by_param_count(item_class, "RebuildTooltip", 0);
    TEKLOG_INFO("item: RebuildTooltip method=%p", m_rebuild_tooltip);
    m_reset_stats =
            patchlib_type_get_method_by_param_count(item_class, "ResetStats", 1);
    patch_handle_t set_defaults =
            patchlib_type_get_method_by_param_count(item_class, "SetDefaults", 2);

    patchlib_install_prepost_hook(set_defaults, NULL, set_defaults_postfix);

    {
        patch_handle_t t_player = patchlib_type_get_type("Terraria", "Player");
        if (patchlib_is_valid(t_player)) {
            patch_handle_t m_start = patchlib_type_get_method_by_param_count(
                    t_player, "ItemCheck_StartActualUse", 1);
            if (patchlib_is_valid(m_start)) {
                patchlib_install_prepost_hook(m_start, NULL,
                                              start_actual_use_postfix);
                TEKLOG_INFO("item: hooked ItemCheck_StartActualUse (use)");
            } else {
                TEKLOG_WARN("item: ItemCheck_StartActualUse not found");
            }
            patchlib_free(t_player);
        }
    }

    /* 自定义物品的 can_use：Player.ItemCheck_CheckCanUse_Inner(Item, bool) */
    {
        patch_handle_t t_player = patchlib_type_get_type("Terraria", "Player");
        if (patchlib_is_valid(t_player)) {
            patch_handle_t m_can_use = patchlib_type_get_method_by_param_count(
                    t_player, "ItemCheck_CheckCanUse_Inner", 2);
            if (patchlib_is_valid(m_can_use)) {
                patchlib_install_prepost_hook(m_can_use,
                                              item_check_check_can_use_inner_prefix, NULL);
                TEKLOG_INFO("item: hooked Player.ItemCheck_CheckCanUse (can_use)");
            } else {
                TEKLOG_WARN("item: Player.ItemCheck_CheckCanUse not found");
            }
            patchlib_free(t_player);
        }
    }

    /* 游戏会在 Initialize_AlmostEverything 里清空 itemAnimations 整表，
     * 自定义物品的帧动画要在它之后重新注册 */
    {
        patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
        patch_handle_t init_anims = patchlib_is_valid(main_cls)
                ? patchlib_type_get_method_by_param_count(main_cls,
                                                          "InitializeItemAnimations", 0)
                : PATCH_NULL;
        if (patchlib_is_valid(init_anims)) {
            patchlib_install_prepost_hook(init_anims, NULL,
                                          initialize_item_animations_postfix);
            TEKLOG_INFO("item anim: hooked Main.InitializeItemAnimations");
        } else {
            TEKLOG_WARN("item anim: InitializeItemAnimations not found");
        }
        if (patchlib_is_valid(main_cls))
            patchlib_free(main_cls);
    }

    /* 只解析句柄，**不挂钩子**：
     * 这个方法的调用时机（掷前缀，例如挖掉方块掉落物品时）恰好是崩溃高发点，
     * 而桌面加载器在钩子编组阶段本身就会出问题；改为启动时主动调一次，
     * 顺便强制 PrefixLegacy 静态类完成初始化。 */
    m_get_rollable =
            patchlib_type_get_method_by_param_count(item_class, "GetRollablePrefixes", 0);
    if (patchlib_is_valid(m_get_rollable)) {
      TEKLOG_INFO("item_manager: Item.GetRollablePrefixes resolved (no hook)");
    } else {
      TEKLOG_WARN("item_manager: Item.GetRollablePrefixes not found");
    }

    patch_handle_t texture_asset_class =
            patchlib_type_get_type("Terraria.GameContent", "TextureAssets");

    f_texture_item = patchlib_type_get_field(texture_asset_class, "Item");
    f_texture_item_flame =
            patchlib_type_get_field(texture_asset_class, "ItemFlame");

    patch_handle_t lang_cls = patchlib_type_get_type("Terraria", "Lang");
    f_item_name_cache = patchlib_type_get_field(lang_cls, "_itemNameCache");
    f_item_tooltip_cache = patchlib_type_get_field(lang_cls, "_itemTooltipCache");
    patch_handle_t get_item_name =
            patchlib_type_get_method_by_param_count(lang_cls, "GetItemName", 1);

    patchlib_install_prepost_hook(get_item_name, NULL, get_item_name_postfix);

    // 背包整理：自定义物品 type 需注入排序白名单（SetupWhiteLists 仅含原版物品）
    patch_handle_t item_sorting_cls =
            patchlib_type_get_type("Terraria.UI", "ItemSorting");
    if (patchlib_is_valid(item_sorting_cls)) {
        f_item_sorting_whitelists =
                patchlib_type_get_field(item_sorting_cls, "_layerWhiteLists");
        f_item_sorting_layer_indexes = patchlib_type_get_field(
                item_sorting_cls, "_layerIndexForItemType");
        f_item_sorting_layer_count =
                patchlib_type_get_field(item_sorting_cls, "_layerCount");
        patch_handle_t setup_white_lists = patchlib_type_get_method_by_param_count(
                item_sorting_cls, "SetupWhiteLists", 0);
        if (patchlib_is_valid(setup_white_lists)) {
            patchlib_install_prepost_hook(setup_white_lists, NULL,
                                          setup_white_lists_postfix);
            patchlib_free(setup_white_lists);
        }
        patchlib_free(item_sorting_cls);
    }

    /* 实例级/懒加载的按物品 type 索引数组（紧急堆叠分类、创意菜单杂项
     * 过滤缓存、掉落模拟计数器）：在对象构造/getter 返回后自愈扩容。 */
    install_instance_item_array_hooks();

    patch_handle_t item_tooltip_cls = patchlib_type_get_type("Terraria.UI", "ItemTooltip");
    // 两端签名不同：
    //   桌面  FromLanguageKey(string key)              → 1 参
    //   手机  FromLanguageKey(short id, string key)    → 2 参（见 dump/ItemTooltip/FromLanguageKey.txt）
    m_from_language_key = patchlib_type_get_method_by_param_count(
            item_tooltip_cls, "FromLanguageKey",
#if __ANDROID__
            2
#else
            1
#endif
    );

    // ---- 自定义物品常用字段/方法（存档等功能模块通过 get_item_ops 取用）----
    f_item_prefix = patchlib_type_get_field(item_class, "prefix");
    m_item_net_defaults =
            patchlib_type_get_method_by_param_count(item_class, "netDefaults", 1);
    m_item_prefix =
            patchlib_type_get_method_by_param_count(item_class, "Prefix", 1);

    patchlib_free(item_tooltip_cls);
    patchlib_free(get_item_name);
    patchlib_free(lang_cls);
    patchlib_free(texture_asset_class);
    patchlib_free(item_class);
    patchlib_free(set_defaults);
    patchlib_free(item_id_class);

#if !__ANDROID__
    // PC端：在原版贴图加载完成后重新写入自定义物品贴图（原版会覆盖整个数组）
    patch_handle_t asset_initializer_class =
            patchlib_type_get_type("Terraria.Initializers", "AssetInitializer");
    if (patchlib_is_valid(asset_initializer_class)) {
        patch_handle_t load_textures = patchlib_type_get_method_by_param_count(
            asset_initializer_class, "LoadTextures", 1);
        if (patchlib_is_valid(load_textures)) {
            const patch_hook_id_t hook_id = patchlib_install_prepost_hook(
                load_textures, NULL, load_textures_postfix);
            if (hook_id != PATCH_HOOK_INVALID_ID) {
                TEKLOG_INFO(
                    "AssetInitializer.LoadTextures hook installed successfully");
            } else {
                TEKLOG_ERROR("Failed to install AssetInitializer.LoadTextures hook");
            }
            patchlib_free(load_textures);
        } else {
            TEKLOG_ERROR("Failed to get AssetInitializer.LoadTextures method");
        }
        patchlib_free(asset_initializer_class);
    } else {
        TEKLOG_ERROR("Failed to get AssetInitializer class");
    }
#endif
}

void terraria_item_manager_destroy() {
    // 注意：只释放 vector，不释放 item 本身（由调用者管理）
    tefstd_vector_destroy(&g_terraria_item_registry);
    g_ids_assigned = false;
}

bool terraria_item_manager_register_item(terraria_item_handle_t *item_handle) {
    if (!item_handle || !item_handle->parent_modloader_id ||
        !item_handle->parent_id || !item_handle->internal_name)
        return false;

    /* 检查是否已存在 */
    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    for (size_t i = 0; i < count; i++) {
        terraria_item_handle_t **existing =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (!existing || !*existing)
            continue;

        if (strcmp((*existing)->parent_modloader_id,
                   item_handle->parent_modloader_id) == 0 &&
            strcmp((*existing)->parent_id, item_handle->parent_id) == 0 &&
            strcmp((*existing)->internal_name, item_handle->internal_name) == 0) {
            TEKLOG_ERROR("duplicate item registration rejected: %s.%s",
                         item_handle->parent_id ? item_handle->parent_id : "?",
                         item_handle->internal_name ? item_handle->internal_name : "?");
            return false;
        }
    }

    if (g_ids_assigned) {
        // ID 已在 Main.Initialize 分配完成。此时新增物品不会获得有效
        // runtime_id，且按 type 索引的静态数组也不会再扩容，直接使用会越界。
        // 这里只告警；Mod 应在游戏初始化前完成注册。
        TEKLOG_WARN("item registered after IDs assigned: %s.%s.%s "
                    "(runtime_id will stay -1 until re-init)",
                    item_handle->parent_modloader_id ? item_handle->parent_modloader_id : "?",
                    item_handle->parent_id ? item_handle->parent_id : "?",
                    item_handle->internal_name ? item_handle->internal_name : "?");
    }

    /* 加入 registry */
    return tefstd_vector_push_back(&g_terraria_item_registry, &item_handle);
}

bool terraria_item_manager_unregister_item_by_id(const int runtime_id) {
    if (runtime_id < 0)
        return false;

    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    for (size_t i = 0; i < count; i++) {
        terraria_item_handle_t **pp =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (!pp || !*pp)
            continue;
        if ((*pp)->runtime_id == runtime_id) {
            prefix_decl_remove(*pp);
            const bool removed =
                    tefstd_vector_erase(&g_terraria_item_registry, i, NULL);
            // registry 按下标紧凑映射 runtime_id，删除后必须重新分配，
            // 否则 get_item / set_defaults_postfix / 存档的索引都会错位。
            if (removed && g_ids_assigned)
                terraria_item_manager_assign_ids(terraria_item_id_get_count());
            return removed;
        }
    }
    return false;
}

bool terraria_item_manager_unregister_item(terraria_item_handle_t *item_handle) {
    if (!item_handle)
        return false;

    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    for (size_t i = 0; i < count; i++) {
        terraria_item_handle_t **pp =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (!pp || *pp != item_handle)
            continue;
        prefix_decl_remove(item_handle);
        const bool removed =
                tefstd_vector_erase(&g_terraria_item_registry, i, NULL);
        if (removed && g_ids_assigned)
            terraria_item_manager_assign_ids(terraria_item_id_get_count());
        return removed;
    }
    return false;
}

bool terraria_item_manager_assign_ids(const int base_id) {
    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    if (count == 0)
        return true;

    // 获取底层数组指针进行排序
    terraria_item_handle_t **items = g_terraria_item_registry.data;

    // 排序
    qsort(items, count, sizeof(terraria_item_handle_t *), compare_item);

    // 分配 ID（从 base_id 开始紧凑分配）
    for (size_t i = 0; i < count; i++)
        items[i]->runtime_id = base_id + (int) i;

    g_ids_assigned = true;
    return true;
}

int terraria_item_id_get_count() {
    short count = 0;
    patchlib_field_get_value(item_id_count, NULL, &count);
    return count;
}

void terraria_item_manager_init_texture2d() {
    TEKLOG_DEBUG("terraria_item_manager_init_texture2d: starting");
    tefkernel_crumb("item texture init: custom=%zu",
                    tefstd_vector_size(&g_terraria_item_registry));

    // 检查字段是否有效
    if (!patchlib_is_valid(f_texture_item) ||
        !patchlib_is_valid(f_texture_item_flame)) {
        TEKLOG_ERROR("Texture fields not initialized");
        return;
    }

    // 扩容数组
    patch_handle_t texture_type = terraria_texture2d_get_class();
    patch_handle_t asset_type = terraria_asset_get_generic_class(texture_type);

    resize_array("Terraria.GameContent", "TextureAssets", "Item", asset_type,
                 terraria_item_manager_get_count(), NULL, true);
    resize_array("Terraria.GameContent", "TextureAssets", "ItemFlame", asset_type,
                 terraria_item_manager_get_count(), NULL, true);

    patchlib_free(texture_type);
    patchlib_free(asset_type);

    // 初始化
    patch_handle_t texture_item_array = PATCH_NULL;
    patch_handle_t texture_item_flame_array = PATCH_NULL;
    patchlib_field_get_value(f_texture_item, NULL, &texture_item_array);
    patchlib_field_get_value(f_texture_item_flame, NULL,
                             &texture_item_flame_array);

    if (!patchlib_is_valid(texture_item_array) ||
        !patchlib_is_valid(texture_item_flame_array)) {
        TEKLOG_ERROR("Failed to get texture arrays");
        return;
    }

    int base_count = terraria_item_id_get_count();
    size_t custom_count = tefstd_vector_size(&g_terraria_item_registry);
    size_t array_len = patchlib_array_length(texture_item_array);

    TEKLOG_INFO("init_texture2d: array_len=%zu, base_count=%d, custom_count=%zu, "
                "start_index=%d",
                array_len, base_count, custom_count, base_count);

    // 创建默认纹理
    patch_handle_t unknow_texture = unknown_item_get_texture(NULL);
    if (!patchlib_is_valid(unknow_texture)) {
        TEKLOG_ERROR("Failed to create default texture");
        return;
    }
    TEKLOG_DEBUG("Created default texture: %p", unknow_texture);

    int success_count = 0;
    int fail_count = 0;

    for (size_t i = 0; i < custom_count; ++i) {
        const size_t index = (size_t) base_count + i;

        terraria_item_handle_t **item_handle_ptr =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (!item_handle_ptr || !*item_handle_ptr) {
            TEKLOG_WARN("init_texture2d: invalid item_handle at index %zu", i);
            fail_count++;
            continue;
        }

        terraria_item_handle_t *item_handle = *item_handle_ptr;
        tefkernel_crumb("item texture set: %s.%s index=%zu",
                        item_handle->parent_id, item_handle->internal_name, index);
        TEKLOG_DEBUG("init_texture2d: processing item %zu: %s.%s (index=%zu)", i,
                     item_handle->parent_id, item_handle->internal_name, index);

        patch_handle_t itx = PATCH_NULL;
        if (item_handle->item_ops.get_texture) {
            itx = item_handle->item_ops.get_texture(item_handle);
            TEKLOG_DEBUG("init_texture2d: get_texture returned %p for %s.%s", itx,
                         item_handle->parent_id, item_handle->internal_name);
        }

        if (patchlib_is_valid(itx)) {
            if (patchlib_array_set(texture_item_array, index, &itx)) {
                patchlib_array_set(texture_item_flame_array, index, &itx);
                success_count++;
                TEKLOG_DEBUG(
                    "init_texture2d: set custom texture for %s.%s at index %zu",
                    item_handle->parent_id, item_handle->internal_name, index);
            } else {
                TEKLOG_ERROR("init_texture2d: failed to set texture at index %zu",
                             index);
                fail_count++;
            }
            patchlib_free(itx);
        } else {
            // 使用默认纹理
            if (patchlib_array_set(texture_item_array, index, &unknow_texture)) {
                patchlib_array_set(texture_item_flame_array, index, &unknow_texture);
                TEKLOG_DEBUG(
                    "init_texture2d: set default texture for %s.%s at index %zu",
                    item_handle->parent_id, item_handle->internal_name, index);
            } else {
                TEKLOG_ERROR(
                    "init_texture2d: failed to set default texture at index %zu",
                    index);
                fail_count++;
            }
        }
    }

    TEKLOG_INFO("init_texture2d: completed: %d success, %d failed, %zu total "
                "custom items",
                success_count, fail_count, custom_count);

    patchlib_free(unknow_texture);
    patchlib_free(texture_item_array);
    patchlib_free(texture_item_flame_array);

    /* 此时物品/资源贴图已经初始化完成，可以安全扩 Acc* 数组 */
    g_accessory_assets_loaded = true;
    apply_pending_accessories_now();
}

static void resize_array(const char *ns, const char *cls, const char *fid,
                         patch_handle_t type, const int nsize, void *dvalue,
                         const bool allow_create) {
    // 获取类型和字段
    patch_handle_t class_handle = patchlib_type_get_type(ns, cls);
    if (!patchlib_is_valid(class_handle)) {
        TEKLOG_ERROR("resize_array: Failed to get class: %s.%s", ns, cls);
        return;
    }

    patch_handle_t field = patchlib_type_get_field(class_handle, fid);
    if (!patchlib_is_valid(field)) {
        TEKLOG_ERROR("resize_array: Failed to get field: %s.%s.%s", ns, cls, fid);
        patchlib_free(class_handle);
        return;
    }

    // 获取旧数组
    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(field, NULL, &array);

    if (!array) {
        if (!allow_create) {
            /* Main.Initialize 前缀阶段：游戏还没初始化这些缓存，
             * 这里创建的数组之后会被游戏自己的初始化整个替换掉，
             * 属于无用功；留到 Initialize_AlmostEverything / Initialize
             * 的兜底 pass 再做真正的扩容。 */
            TEKLOG_DEBUG("resize_array: %s.%s.%s not initialized yet, "
                         "postpone to later pass", ns, cls, fid);
            patchlib_free(field);
            patchlib_free(class_handle);
            return;
        }
        TEKLOG_WARN(
            "resize_array: Array %s.%s.%s is NULL, creating new array of size %d",
            ns, cls, fid, nsize);
        patch_handle_t narray = patchlib_array_create(nsize, type);
        if (patchlib_is_valid(narray)) {
            if (dvalue) patchlib_array_fill(narray, dvalue);
            patchlib_field_set_value(field, NULL, &narray);
            TEKLOG_INFO("resize_array: Created new array %s.%s.%s of size %d", ns,
                        cls, fid, nsize);
            patchlib_free(narray);
        }
        patchlib_free(field);
        patchlib_free(class_handle);
        return;
    }

    const uint32_t old_len = patchlib_array_length(array);

    if (old_len >= (uint32_t) nsize) {
        TEKLOG_DEBUG("resize_array: %s.%s.%s already large enough: %u >= %d", ns,
                     cls, fid, old_len, nsize);
        patchlib_free(array);
        patchlib_free(field);
        patchlib_free(class_handle);
        return;
    }

    TEKLOG_DEBUG("resize_array: Resizing %s.%s.%s from %u to %d", ns, cls, fid,
                 old_len, nsize);

    // 创建新数组
    patch_handle_t narray = patchlib_array_create(nsize, type);
    if (!patchlib_is_valid(narray)) {
        TEKLOG_ERROR(
            "resize_array: Failed to create new array of size %d for %s.%s.%s",
            nsize, ns, cls, fid);
        patchlib_free(array);
        patchlib_free(field);
        patchlib_free(class_handle);
        return;
    }
    if (dvalue) patchlib_array_fill(narray, dvalue);

    // 复制所有旧数据到新数组
    if (old_len > 0) {
        if (!patchlib_array_copy(narray, array, old_len)) {
            TEKLOG_ERROR("resize_array: Failed to copy data for %s.%s.%s", ns, cls,
                         fid);
        }
    }

    // 更新字段
    patchlib_field_set_value(field, NULL, &narray);
    TEKLOG_INFO("resize_array: ✅ %s.%s.%s resized from %u to %d", ns, cls, fid,
                old_len, nsize);

    // 清理资源
    patchlib_free(narray);
    patchlib_free(array);
    patchlib_free(field);
    patchlib_free(class_handle);
}

// 强制把 ItemID.Sets 中若干“按物品 type 索引、运行时会访问”的集合扩容到
// new_size。与 resize_all_class_sets 不同：这里不要求旧长度恰好等于
// ItemID.Count，只要旧长度 < new_size 就扩容。
//
// 背景：Main.UpdateWorld_Items 对每个 WorldItem.UpdateItem 做 try/catch，
// 一旦自定义物品更新时抛 IndexOutOfRangeException，会被 Main.ignoreErrors
// 静默吞掉并把该槽位换成空 WorldItem（表现为“掉落物存在一帧后消失”）。
// WorldItem.UpdateItem 只会访问这些 ItemID.Sets 数组，因此在最终阶段再兜底
// 强制扩一次，即使前面的批量扩容因静态构造时序/失败被跳过也能兜住。
static void force_resize_itemid_set(const char *name, const int new_size) {
    if (!name || new_size <= 0)
        return;

    patch_handle_t item_id_class =
            patchlib_type_get_type("Terraria.ID", "ItemID");
    if (!patchlib_is_valid(item_id_class)) {
        TEKLOG_WARN("force_resize_itemid_set: ItemID not found");
        return;
    }
    patch_handle_t sets_class =
            patchlib_type_get_inner_type(item_id_class, "Sets");
    patchlib_free(item_id_class);
    if (!patchlib_is_valid(sets_class))
        return;

    patch_handle_t field = patchlib_type_get_field(sets_class, name);
    if (!patchlib_is_valid(field)) {
        patchlib_free(sets_class);
        return;
    }

    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(field, NULL, &array);
    if (patchlib_is_valid(array)) {
        const size_t len = patchlib_array_length(array);
        if (len > 0 && len < (size_t) new_size) {
            patch_handle_t new_array =
                    patchlib_array_resize(array, (size_t) new_size, NULL);
            if (patchlib_is_valid(new_array)) {
                /* Nullable<bool> 的默认 null 才是不覆盖原版消费逻辑。 */
                if (strcmp(name, "ForceConsumption") != 0)
                    fill_new_slots_with_modal(array, new_array, len,
                                              (size_t) new_size);
                patchlib_field_set_value(field, NULL, &new_array);
                TEKLOG_INFO("force_resize_itemid_set: ✅ ItemID.Sets.%s (%zu -> %d)",
                            name, len, new_size);
                patchlib_free(new_array);
            } else {
                TEKLOG_ERROR("force_resize_itemid_set: failed to resize %s", name);
            }
        }
        patchlib_free(array);
    }

    patchlib_free(field);
    patchlib_free(sets_class);
}

// WorldItem.UpdateItem / 拾取 / 绘制路径上真正会被访问到的集合。
static void force_resize_critical_item_sets(const int new_size) {
    static const char *names[] = {
        // WorldItem.UpdateItem
        "ItemNoGravity",
        "RecoverableImportantItem",
        "IsLavaImmuneRegardlessOfRarity",
        "BossBag",
        "Torches",
        "WaterTorches",
        "CommonCoin",
        "CanPassivelyStackInWorldOverride",
        "OnlyNeedOneInInventoryOverride",
        // 拾取 / 背包
        "IsAPickup",
        "IgnoresEncumberingStone",
        "NebulaPickup",
        "ItemsThatShouldNotBeInInventory",
        // 绘制 / 贴图
        "IsFood",
        "AnimatesAsSoul",
        "TrapSigned",
        "DrawUnsafeIndicator",
        "ItemIconPulse",
        "TextureCopyLoad",
        // Item.NewItem / DropSelectedItem
        "IsAMaterial",
        "OverflowProtectionTimeOffset",
        "DropWithGrabDelayForAllPlayers",
        "Deprecated",
        // 曾被排除、但同样按物品 type 索引的集合
        "CanBeQuickusedOnGamepad",
        "ForceConsumption",
        "ForcesBreaksSleeping",
        "LockOnAimCompensation",
        "NetUseSoundSync",
    };

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        force_resize_itemid_set(names[i], new_size);
}

// ============================================================================
// 实例级「按物品 type 索引」数组的构造后自愈
//
// 有两类原版数组不是静态字段，无法在 terraria_item_manager_resize 里统一扩：
//   1) EmergencyStacking._groupLookup：懒加载（第一次需要紧急堆叠时才建表），
//      长度为 ItemID.Count，用 GroupLookup[stackableItem.type] 取值；
//   2) 每次 new 出来的对象里的实例数组（创意菜单过滤器、掉落模拟计数器）。
// 前者的正确时机是 getter 返回后，后者的正确时机是构造函数返回后，
// 因此统一用 postfix 钩子做「不够长就补长」，可重复调用、幂等。
// ============================================================================

/* 把实例字段上的数组扩到 new_size（新槽保持元素默认值）。返回是否扩过。 */
static bool grow_instance_array_field(patch_handle_t field,
                                      patch_handle_t instance, const int new_size,
                                      const char *label) {
    if (!patchlib_is_valid(field) || new_size <= 0)
        return false;

    patch_handle_t array = PATCH_NULL;
    patchlib_field_get_value(field, instance, &array);
    if (!patchlib_is_valid(array))
        return false;

    /* 桌面端 field_get_value 返回的是弱引用 GCHandle，不代表独立所有权。
     * array 仍由实例字段持有，bigger 在写回后也归实例字段持有；释放它们会
     * 让 Harmony/Mono 返回托管代码时再次校验已释放句柄，进而在
     * mono_gchandle_is_in_domain 崩溃。这里两个句柄都不能 free。 */
    const size_t len = patchlib_array_length(array);
    if (len >= (size_t) new_size)
        return false;

    bool ok = false;
    patch_handle_t bigger = patchlib_array_resize(array, (size_t) new_size, NULL);
    if (patchlib_is_valid(bigger)) {
        patchlib_field_set_value(field, instance, &bigger);
        TEKLOG_INFO("%s: %zu -> %d", label, len, new_size);
        ok = true;
    } else {
        TEKLOG_WARN("%s: grow failed (len=%zu need=%d)", label, len, new_size);
    }
    return ok;
}

static void quickstack_reset_postfix(patch_handle_t this, void **args,
                                       void *result,
                                       const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    grow_instance_array_field(f_quickstack_first_entry, this,
                              terraria_item_manager_get_count(),
                              "QuickStacking.firstEntryForType");
}

/* EmergencyStacking.GroupLookup postfix：
 *   Group obj = GroupLookup[stackableItem.type];   (EmergencyStacking.cs:340)
 * 原版只建 ItemID.Count 项，自定义物品取分类时越界。
 * 新槽位统一填 EmergencyStacking.Group.Default（Contains 恒为 true，
 * DistanceStepSize/StackingPriority 都已由 getter 初始化）。 */
static void emergency_stacking_group_lookup_postfix(
        patch_handle_t this, void **args, void *result,
        const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) sig_info;
    /* GroupLookup 在 FindBestTransfers 的内层循环里被反复读取，
     * 检查过一次（本次 resize 周期内）就短路，避免热路径上反复走
     * field_get_value / array_length 的托管往返。 */
    if (g_emergency_group_lookup_checked)
        return;
    if (!result || !patchlib_is_valid(f_emergency_group_lookup))
        return;

    patch_handle_t array = *(patch_handle_t *) result;
    if (!patchlib_is_valid(array))
        return;

    const int need = terraria_item_manager_get_count();
    const size_t len = patchlib_array_length(array);
    if (len >= (size_t) need) {
        g_emergency_group_lookup_checked = true;
        return;
    }

    patch_handle_t default_group = PATCH_NULL;
    if (patchlib_is_valid(f_emergency_group_default))
        patchlib_field_get_value(f_emergency_group_default, PATCH_NULL,
                                 &default_group);

    /* 兜底：Group.Default 拿不到时复用旧表最后一个非 null 项，
     * 保证新槽位不是 null（否则 obj.DistanceStepSize 会 NRE）。 */
    if (!patchlib_is_valid(default_group)) {
        for (size_t i = len; i-- > 0;) {
            patch_handle_t candidate = PATCH_NULL;
            if (patchlib_array_at(array, i, &candidate) &&
                patchlib_is_valid(candidate)) {
                default_group = candidate;
                break;
            }
            if (patchlib_is_valid(candidate))
                patchlib_free(candidate);
        }
    }
    if (!patchlib_is_valid(default_group)) {
        TEKLOG_WARN("emergency stacking: no default group available, "
                    "skip growing GroupLookup (len=%zu need=%d)", len, need);
        return;
    }

    patch_handle_t bigger = patchlib_array_resize(array, (size_t) need, NULL);
    if (!patchlib_is_valid(bigger)) {
        TEKLOG_WARN("emergency stacking: GroupLookup grow failed "
                    "(len=%zu need=%d)", len, need);
        patchlib_free(default_group);
        return;
    }

    for (size_t i = len; i < (size_t) need; ++i)
        patchlib_array_set(bigger, i, &default_group);
    patchlib_free(default_group);

    /* 写回字段，后续 getter 直接返回长数组，不再重复扩容 */
    patchlib_field_set_value(f_emergency_group_lookup, PATCH_NULL, &bigger);
    /* 返回值交给游戏/loader 读取，句柄不释放 */
    *(patch_handle_t *) result = bigger;
    g_emergency_group_lookup_checked = true;
    TEKLOG_INFO("emergency stacking: GroupLookup %zu -> %d (default group)",
                len, need);
}

/* FitsFilter 入口也要自愈：创意 UI 可能在 Mod 分配物品 ID 之前就创建
 * MiscFallback，此时 ctor postfix 看到的仍是旧 Count，之后研究物品再筛
 * 选会直接在原版的 _fitsFilterByItemType[entry.type] 处越界。 */
static bool misc_fallback_fits_prefix(patch_handle_t this, void **args,
                                      const patch_method_signature_t *sig_info,
                                      void *result) {
    (void)args; (void)result; (void)sig_info;
    if (patchlib_is_valid(this))
        grow_instance_array_field(f_misc_fallback_fits, this,
                                  terraria_item_manager_get_count(),
                                  "ItemFilters.MiscFallback._fitsFilterByItemType");
    return false;
}

/* ItemFilters.MiscFallback..ctor postfix：
 *   bool? flag = _fitsFilterByItemType[entry.type];   (ItemFilters.cs:419)
 * 创意菜单「杂项」页签按物品 type 查缓存，无边界检查。新槽是
 * Nullable<bool> 的默认值（HasValue == false），首次访问时重新计算。 */
static void misc_fallback_ctor_postfix(patch_handle_t this, void **args,
                                       void *result,
                                       const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    if (!patchlib_is_valid(this))
        return;
    grow_instance_array_field(f_misc_fallback_fits, this,
                              terraria_item_manager_get_count(),
                              "ItemFilters.MiscFallback._fitsFilterByItemType");
}

/* LootSimulationItemCounter..ctor postfix：
 *   _itemCountsObtained[itemId] += amount;   (LootSimulationItemCounter.cs:21/25)
 * 只有掉落模拟（开发/测试功能）会用到，但同样按物品 id 直接索引。 */
static void loot_simulation_item_counter_ctor_postfix(
        patch_handle_t this, void **args, void *result,
        const patch_method_signature_t *sig_info) {
    (void) args;
    (void) result;
    (void) sig_info;
    if (!patchlib_is_valid(this))
        return;
    const int need = terraria_item_manager_get_count();
    grow_instance_array_field(f_loot_counter_counts, this, need,
                              "LootSimulationItemCounter._itemCountsObtained");
    grow_instance_array_field(f_loot_counter_counts_expert, this, need,
                              "LootSimulationItemCounter._itemCountsObtainedExpert");
}

/* 安装上述实例数组的自愈钩子。句柄长期缓存，class 句柄不释放。 */
static void install_instance_item_array_hooks(void) {
    {
        patch_handle_t cls = patchlib_type_get_type("Terraria.GameContent", "QuickStacking");
        patch_handle_t nested = patchlib_type_get_inner_type(cls, "MatchingItemTypeDestinationList");
        f_quickstack_first_entry = patchlib_type_get_field(nested, "firstEntryForType");
        patch_handle_t reset = patchlib_type_get_method_by_param_count(nested, "Reset", 0);
        if (patchlib_is_valid(f_quickstack_first_entry) && patchlib_is_valid(reset)) {
            const int hook = patchlib_install_prepost_hook(reset, NULL, quickstack_reset_postfix);
            TEKLOG_INFO("quickstack: Reset array resize hook=%d", (int)hook);
        } else {
            TEKLOG_ERROR("quickstack: firstEntryForType or Reset not found");
        }
        patchlib_free(reset);
        patchlib_free(nested);
        patchlib_free(cls);
    }

    /* EmergencyStacking._groupLookup / EmergencyStacking+Group.Default */
    {
        patch_handle_t cls = patchlib_type_get_type("Terraria.GameContent",
                                                    "EmergencyStacking");
        if (patchlib_is_valid(cls)) {
            g_emergency_stacking_class = cls;
            f_emergency_group_lookup =
                    patchlib_type_get_field(cls, "_groupLookup");

            patch_handle_t group = patchlib_type_get_inner_type(cls, "Group");
            if (patchlib_is_valid(group)) {
                f_emergency_group_default =
                        patchlib_type_get_field(group, "Default");
                patchlib_free(group);
            }

            patch_handle_t getter = patchlib_type_get_method_by_param_count(
                    cls, "get_GroupLookup", 0);
            if (patchlib_is_valid(getter)) {
                if (patchlib_install_prepost_hook(
                            getter, NULL,
                            emergency_stacking_group_lookup_postfix) ==
                    PATCH_HOOK_INVALID_ID)
                    TEKLOG_WARN("emergency stacking: hook install failed");
                patchlib_free(getter);
            } else {
                TEKLOG_WARN("emergency stacking: get_GroupLookup not found");
            }
        } else {
            TEKLOG_DEBUG("emergency stacking: type not found");
        }
    }

    /* ItemFilters+MiscFallback._fitsFilterByItemType */
    {
        patch_handle_t filters = patchlib_type_get_type(
                "Terraria.GameContent.Creative", "ItemFilters");
        if (patchlib_is_valid(filters)) {
            patch_handle_t misc =
                    patchlib_type_get_inner_type(filters, "MiscFallback");
            patchlib_free(filters);
            if (patchlib_is_valid(misc)) {
                g_misc_fallback_class = misc;
                f_misc_fallback_fits = patchlib_type_get_field(
                        misc, "_fitsFilterByItemType");
                patch_handle_t fits = patchlib_type_get_method_by_param_count(
                        misc, "FitsFilter", 1);
                if (patchlib_is_valid(fits)) {
                    patchlib_install_prepost_hook(fits, misc_fallback_fits_prefix, NULL);
                    patchlib_free(fits);
                }
                patch_handle_t ctor =
                        patchlib_type_get_method_by_param_count(misc, ".ctor", 1);
                if (patchlib_is_valid(ctor)) {
                    if (patchlib_install_prepost_hook(
                                ctor, NULL, misc_fallback_ctor_postfix) ==
                        PATCH_HOOK_INVALID_ID)
                        TEKLOG_WARN("creative filters: hook install failed");
                    patchlib_free(ctor);
                } else {
                    TEKLOG_WARN("creative filters: MiscFallback ctor not found");
                }
            } else {
                TEKLOG_DEBUG("creative filters: MiscFallback not found");
            }
        } else {
            TEKLOG_DEBUG("creative filters: ItemFilters not found");
        }
    }

    /* LootSimulationItemCounter._itemCountsObtained(_Expert) */
    {
        patch_handle_t cls = patchlib_type_get_type(
                "Terraria.GameContent.LootSimulation",
                "LootSimulationItemCounter");
        if (patchlib_is_valid(cls)) {
            g_loot_counter_class = cls;
            f_loot_counter_counts =
                    patchlib_type_get_field(cls, "_itemCountsObtained");
            f_loot_counter_counts_expert =
                    patchlib_type_get_field(cls, "_itemCountsObtainedExpert");
            patch_handle_t ctor =
                    patchlib_type_get_method_by_param_count(cls, ".ctor", 0);
            if (patchlib_is_valid(ctor)) {
                if (patchlib_install_prepost_hook(
                            ctor, NULL,
                            loot_simulation_item_counter_ctor_postfix) ==
                    PATCH_HOOK_INVALID_ID)
                    TEKLOG_WARN("loot simulation: hook install failed");
                patchlib_free(ctor);
            } else {
                TEKLOG_WARN("loot simulation: LootSimulationItemCounter ctor "
                            "not found");
            }
        } else {
            TEKLOG_DEBUG("loot simulation: LootSimulationItemCounter not found");
        }
    }
}

void terraria_item_manager_resize(const bool allow_create) {
    const int new_size = terraria_item_manager_get_count();

    /* 允许下一次访问 EmergencyStacking.GroupLookup 时重新校验长度 */
    g_emergency_group_lookup_checked = false;

    patch_handle_t bool_type = patchlib_get_basic_type(PATCH_BOOL);
    patch_handle_t int_type = patchlib_get_basic_type(PATCH_INT32);

    static int d_cached_item_spawns_type = -1;

    // 注意：这些数组在 Terraria 中用于存储物品相关的数据
    resize_array("Terraria", "Item", "claw", bool_type, new_size, NULL, true);
    resize_array("Terraria", "Item", "staff", bool_type, new_size, NULL, true);
    resize_array("Terraria", "Item", "cachedItemSpawnsByType", int_type, new_size, &d_cached_item_spawns_type, true);

#if __ANDROID__
    resize_array("Terraria", "Player", "ItemUsesRightFire", bool_type, new_size, NULL, true);
    resize_array("", "VirtualControllerInputState", "ItemCategories",
                 int_type, new_size, NULL, true);
#endif
    // 一次性扩容 ItemID.Sets 所有按 ItemID.Count 定长的数组
    resize_all_itemid_sets(terraria_item_id_get_count(), new_size);
    // 绘制物品图标时按 type 索引 Main.itemAnimations，必须同步扩充
    resize_item_animations(new_size, allow_create);
    // tooltip/名称缓存与物品排序索引同步扩容（无边界检查，越界会导致物品"消失"）
    resize_lang_caches(terraria_item_id_get_count(), new_size, allow_create);
    // 护甲套装查询锯齿数组同步扩容（tooltip 生成路径）
    resize_armor_set_bonuses(terraria_item_id_get_count(), new_size);
    // 兜底：强制扩容运行时物品更新/拾取/绘制会用到的 ItemID.Sets 集合
    force_resize_critical_item_sets(new_size);

    patchlib_free(bool_type);
    patchlib_free(int_type);
}

int terraria_item_manager_get_count() {
    return (int) tefstd_vector_size(&g_terraria_item_registry) +
           terraria_item_id_get_count();
}

terraria_item_handle_t *terraria_item_manager_get_item(int runtime_id) {
    terraria_item_handle_t **r = tefstd_vector_at(&g_terraria_item_registry, runtime_id - terraria_item_id_get_count());
    if (r && *r)
        return *r;

    return NULL;
}

tefstd_vector_t *terraria_item_manager_get_items() {
    return &g_terraria_item_registry;
}

void terraria_item_manager_get_item_ops(terraria_item_handles_t *out) {
    if (!out)
        return;
    out->f_type = f_type;
    out->f_stack = f_stack;
    out->f_item_prefix = f_item_prefix;
    out->m_net_defaults = m_item_net_defaults;
    out->m_prefix = m_item_prefix;
}

terraria_item_handle_t *terraria_item_manager_find_item(const char *loader,
                                                        const char *mod,
                                                        const char *name) {
    if (!loader || !mod || !name)
        return NULL;
    const size_t count = tefstd_vector_size(&g_terraria_item_registry);
    for (size_t i = 0; i < count; ++i) {
        terraria_item_handle_t **pp =
                tefstd_vector_at(&g_terraria_item_registry, i);
        if (!pp || !*pp)
            continue;
        terraria_item_handle_t *h = *pp;
        if (h->parent_modloader_id && h->parent_id && h->internal_name &&
            strcmp(h->parent_modloader_id, loader) == 0 &&
            strcmp(h->parent_id, mod) == 0 &&
            strcmp(h->internal_name, name) == 0)
            return h;
    }
    return NULL;
}

terraria_item_handle_t *terraria_item_manager_unknown_item() {
    return &unknown_item;
}

void terraria_item_manager_init_localized_text() {
    patch_handle_t array_item_name_cache = PATCH_NULL;
    patch_handle_t array_item_tooltip_cache = PATCH_NULL;
    patchlib_field_get_value(f_item_name_cache, PATCH_NULL, &array_item_name_cache);
    patchlib_field_get_value(f_item_tooltip_cache, PATCH_NULL, &array_item_tooltip_cache);

    /* _itemTooltipCache 的元素类型是 ItemTooltip（不是 LocalizedText）。
     * 没有 tooltip 的物品必须填 ItemTooltip.None，绝不能写 LocalizedText。 */
    patch_handle_t tooltip_none = PATCH_NULL;
    patch_handle_t tooltip_cls = patchlib_type_get_type("Terraria.UI", "ItemTooltip");
    if (patchlib_is_valid(tooltip_cls)) {
        patch_handle_t f_none = patchlib_type_get_field(tooltip_cls, "None");
        if (patchlib_is_valid(f_none))
            patchlib_field_get_value(f_none, PATCH_NULL, &tooltip_none);
        patchlib_free(f_none);
        patchlib_free(tooltip_cls);
    }

    const int org_count = terraria_item_id_get_count();

    for (int i = 0; i < tefstd_vector_size(&g_terraria_item_registry); ++i) {
        terraria_item_handle_t **pp_current =
                tefstd_vector_at(&g_terraria_item_registry, i);

        if (!pp_current || !*pp_current)
            continue;

        terraria_item_handle_t *current = *pp_current;

        // 生成 item_name key（大小由函数内部计算，不再手工传基数）
        char *item_name_key_buffer = terraria_entity_make_key(TEF_ENTITY(current), "item_name");
        if (!item_name_key_buffer)
            continue;

        int target_index = org_count + i;

        patch_handle_t item_name =
                terraria_language_manager_get_localized_text(item_name_key_buffer);
        patchlib_array_set(array_item_name_cache, target_index, &item_name);
        free(item_name_key_buffer);

        /* 工具提示：不管有没有写 tooltip，都必须放一个非 null 的 LocalizedText。
         * 否则 Lang.GetTooltip(自定义 id) 会返回 null，Item.RebuildTooltip()
         * （内核在 Item.SetDefaults 后置里会调）直接 NullReferenceException。 */
        patch_handle_t item_tooltip = PATCH_NULL;
        if (patchlib_is_valid(m_from_language_key)) {
            char *item_tooltip_key_buffer =
                    terraria_entity_make_key(TEF_ENTITY(current), "item_tooltip");
            if (item_tooltip_key_buffer) {
                patch_handle_t item_tooltip_key_str =
                        patchlib_string_create(item_tooltip_key_buffer);
                patch_handle_t text = PATCH_NULL;
#if __ANDROID__
                int16_t tooltip_id = (int16_t) target_index;
                void *args[2] = {&tooltip_id, &item_tooltip_key_str};
#else
                void *args[1] = {&item_tooltip_key_str};
#endif
                patchlib_method_invoke_args(m_from_language_key, NULL, &text, args);
                if (patchlib_is_valid(text)) item_tooltip = text;
                patchlib_free(item_tooltip_key_str);
                free(item_tooltip_key_buffer);
            }
        }
        const bool tooltip_is_none = !patchlib_is_valid(item_tooltip);
        if (tooltip_is_none) item_tooltip = tooltip_none;  /* ItemTooltip.None */
        if (patchlib_is_valid(item_tooltip))
            patchlib_array_set(array_item_tooltip_cache, target_index, &item_tooltip);
        if (!tooltip_is_none) patchlib_free(item_tooltip);
        patchlib_free(item_name);
    }
    if (patchlib_is_valid(tooltip_none)) patchlib_free(tooltip_none);

    patchlib_free(array_item_tooltip_cache);
    patchlib_free(array_item_name_cache);
}
/* ---------------- 外观饰品槽位 ---------------- */

typedef struct {
    const char *slot;
    const char *texture_field;
    const char *armor_class;
    int template_index;      /* 复制哪一项的 Sets 数据（-1 = 不复制） */
} accessory_slot_t;

static const accessory_slot_t g_accessory_slots[] = {
    {"back",    "AccBack",    "Back",    -1},
    {"front",   "AccFront",   "Front",   -1},
    {"neck",    "AccNeck",    "Neck",    -1},
    {"face",    "AccFace",    "Face",    -1},
    {"handOn",  "AccHandsOn", "HandOn",  -1},
    {"handOff", "AccHandsOff","HandOff", -1},
    {"waist",   "AccWaist",   "Waist",   -1},
    {"shield",  "AccShield",  "Shield",  -1},
    {"wing",    "Wings",      "Wing",    46},  /* 默认复制雏翼 CreativeWings */
};

static const accessory_slot_t *find_accessory_slot(const char *slot) {
    if (!slot) return NULL;
    for (size_t i = 0; i < sizeof(g_accessory_slots) / sizeof(g_accessory_slots[0]); ++i)
        if (strcmp(slot, g_accessory_slots[i].slot) == 0) return &g_accessory_slots[i];
    return NULL;
}

static patch_handle_t accessory_texture_array(const accessory_slot_t *s) {
    if (!s) return PATCH_NULL;
    patch_handle_t ta = patchlib_type_get_type("Terraria.GameContent", "TextureAssets");
    if (!patchlib_is_valid(ta)) return PATCH_NULL;
    patch_handle_t f = patchlib_type_get_field(ta, s->texture_field);
    patchlib_free(ta);
    if (!patchlib_is_valid(f)) return PATCH_NULL;
    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(f, NULL, &arr);
    patchlib_free(f);
    return arr;
}

int terraria_item_manager_reserve_accessory_slot(const char *slot) {
    const accessory_slot_t *s = find_accessory_slot(slot);
    if (!s) return -1;

    patch_handle_t armor = patchlib_type_get_type("Terraria.ID", "ArmorIDs");
    if (!patchlib_is_valid(armor)) {
        TEKLOG_ERROR("equip: ArmorIDs type not found");
        return -1;
    }
    patch_handle_t cls = patchlib_type_get_inner_type(armor, s->armor_class);
    patchlib_free(armor);
    if (!patchlib_is_valid(cls)) {
        TEKLOG_ERROR("equip: ArmorIDs.%s not found", s->armor_class);
        return -1;
    }

#if __ANDROID__
    /* ArmorIDs.X.Count 是 static readonly，mod init 阶段类可能还没初始化，
     * 直接读会得到 0。先触发静态构造，Count/Sets 才是真实值。 */
    if (il2cpp_runtime_class_init)
        il2cpp_runtime_class_init((void *) cls);
#endif

    patch_handle_t f_count = patchlib_type_get_field(cls, "Count");
    int old = -1;
    if (patchlib_is_valid(f_count))
        patchlib_field_get_value(f_count, NULL, &old);
    if (old <= 0) {
        TEKLOG_ERROR("equip: ArmorIDs.%s.Count invalid (%d)", s->armor_class, old);
        patchlib_free(f_count); patchlib_free(cls); return -1;
    }

    /* 只先抬 Count / Sets，不动 TextureAssets.Acc* 数组。
     * AssetInitializer.LoadTextures 会按数组长度从磁盘加载
     * "Images/Acc_Back_<i>"；如果这里先扩容，它会去找不存在的资源。
     * 真正的贴图数组留给 set_accessory_texture 在游戏资源加载完成后扩容。 */
    int new_count = old + 1;
    patchlib_field_set_value(f_count, NULL, &new_count);

    /* ArmorIDs.<X>.Sets 里所有按槽位索引的静态数组，以及 Factory._size */
    patch_handle_t sets = patchlib_type_get_inner_type(cls, "Sets");
    if (patchlib_is_valid(sets)) {
        tefstd_vector_t fields;
        tefstd_vector_init(&fields, sizeof(patch_handle_t));
        if (patchlib_type_get_fields(sets, false, &fields)) {
            for (size_t i = 0; i < tefstd_vector_size(&fields); ++i) {
                patch_handle_t f = *(patch_handle_t *) tefstd_vector_at(&fields, i);
                if (!patchlib_is_valid(f)) continue;

                /* 只处理数组字段；Factory 等对象字段不能调 array_length */
                patch_handle_t ft = patchlib_field_get_type_handle(f);
                const char *tn = patchlib_is_valid(ft)
                        ? patchlib_type_get_name(ft) : NULL;
                const bool is_array = tn && strstr(tn, "[]") != NULL;
                if (patchlib_is_valid(ft)) patchlib_free(ft);
                if (!is_array) continue;

                patch_handle_t a = PATCH_NULL;
                patchlib_field_get_value(f, NULL, &a);
                if (patchlib_is_valid(a) && patchlib_array_length(a) == (size_t) old) {
                    patch_handle_t b = patchlib_array_resize(a, (size_t) new_count, NULL);
                    if (patchlib_is_valid(b)) {
                        patchlib_field_set_value(f, NULL, &b);
                        patchlib_free(b);
                    }
                }
                if (patchlib_is_valid(a)) patchlib_free(a);
            }
        }
        tefstd_vector_destroy(&fields);

        /* 自定义翅膀：复制一份已有的 WingStats（默认鸟妖之翼 = 7），
         * 否则新槽的 FlyTime / 飞行参数全是 0，会出现“有翅膀但不显示/不飞”。 */
        if (s->template_index >= 0 && s->template_index < old) {
            patch_handle_t f_stats = patchlib_type_get_field(sets, "Stats");
            if (patchlib_is_valid(f_stats)) {
                patch_handle_t stats = PATCH_NULL;
                patchlib_field_get_value(f_stats, NULL, &stats);
                if (patchlib_is_valid(stats)) {
                    const size_t elem = patchlib_array_element_size(stats);
                    if (elem > 0 && patchlib_array_length(stats) > (size_t) s->template_index) {
                        void *buf = malloc(elem);
                        if (buf && patchlib_array_at(stats, (size_t) s->template_index, buf)) {
                            patchlib_array_set(stats, (size_t) new_count - 1, buf);
                            TEKLOG_INFO("item equip: %s copied stats from %d",
                                        slot, s->template_index);
                        }
                        free(buf);
                    }
                    patchlib_free(stats);
                }
                patchlib_free(f_stats);
            }
        }

        patch_handle_t f_factory = patchlib_type_get_field(sets, "Factory");
        if (patchlib_is_valid(f_factory)) {
            patch_handle_t factory = PATCH_NULL;
            patchlib_field_get_value(f_factory, NULL, &factory);
            if (patchlib_is_valid(factory)) {
                patch_handle_t sf = patchlib_type_get_type("Terraria.ID", "SetFactory");
                patch_handle_t f_size = patchlib_is_valid(sf)
                        ? patchlib_type_get_field(sf, "_size") : PATCH_NULL;
                if (patchlib_is_valid(f_size))
                    patchlib_field_set_value(f_size, factory, &new_count);
                if (patchlib_is_valid(f_size)) patchlib_free(f_size);
                if (patchlib_is_valid(sf)) patchlib_free(sf);
                patchlib_free(factory);
            }
            patchlib_free(f_factory);
        }
        patchlib_free(sets);
    }

    TEKLOG_INFO("item equip: %s slot %d -> %d", slot, old, new_count);
    patchlib_free(f_count);
    patchlib_free(cls);
    return old;
}

static bool apply_accessory_texture(const accessory_slot_t *s, int index,
                                   patch_handle_t asset) {
    if (!s || index < 0 || !patchlib_is_valid(asset)) {
        TEKLOG_ERROR("equip apply: invalid slot/index/asset");
        return false;
    }
    patch_handle_t arr = accessory_texture_array(s);
    if (!patchlib_is_valid(arr)) {
        TEKLOG_ERROR("equip apply: %s array missing", s->texture_field);
        return false;
    }

    const size_t len = patchlib_array_length(arr);
    TEKLOG_INFO("equip apply: %s index=%d len=%zu asset=%p",
                s->texture_field, index, len, (void *) asset);
    if (len <= (size_t) index) {
        patch_handle_t bigger = patchlib_array_resize(arr, (size_t) index + 1, NULL);
        if (!patchlib_is_valid(bigger)) {
            patchlib_free(arr);
            return false;
        }
        patch_handle_t ta = patchlib_type_get_type(
                "Terraria.GameContent", "TextureAssets");
        patch_handle_t f_tex = patchlib_is_valid(ta)
                ? patchlib_type_get_field(ta, s->texture_field) : PATCH_NULL;
        if (patchlib_is_valid(f_tex)) {
            patchlib_field_set_value(f_tex, NULL, &bigger);
            patchlib_free(f_tex);
        }
        if (patchlib_is_valid(ta)) patchlib_free(ta);
        patchlib_free(arr);
        arr = bigger;
    }

    bool ok = patchlib_array_set(arr, (size_t) index, &asset);
    TEKLOG_INFO("equip apply result: %s index=%d ok=%d", s->texture_field, index,
                ok ? 1 : 0);

    /* 回读校验：确认数组元素、Asset.Value、贴图尺寸和 State 都是对的。
     * 自定义翅膀“看不见”时这行日志能区分是贴图没进数组，还是绘制阶段丢的。 */
    if (ok) {
        patch_handle_t elem = PATCH_NULL;
        if (patchlib_array_at(arr, (size_t) index, &elem) &&
            patchlib_is_valid(elem)) {
            patch_handle_t val = terraria_asset_get_value(elem);
            int tw = patchlib_is_valid(val) ? terraria_texture2d_get_width(val) : -1;
            int th = patchlib_is_valid(val) ? terraria_texture2d_get_height(val) : -1;
            int st = -1;
            patch_handle_t cls = il2cpp_object_get_class(elem);
            patch_handle_t fs = patchlib_type_get_field(cls, "<State>k__BackingField");
            if (!patchlib_is_valid(fs))
                fs = patchlib_type_get_field(cls, "State");
            if (patchlib_is_valid(fs))
                patchlib_field_get_value(fs, elem, &st);
            TEKLOG_INFO("equip verify: %s[%d] elem=%p value=%p %dx%d state=%d",
                        s->texture_field, index, (void *) elem, (void *) val,
                        tw, th, st);
            patchlib_free(fs);
            patchlib_free(cls);
        }
    }

    patchlib_free(arr);
    return ok;
}

typedef struct {
    const accessory_slot_t *slot;
    int index;
    patch_handle_t asset;
} pending_accessory_t;

static pending_accessory_t g_pending_accessories[64];
static int g_pending_accessory_count;

bool terraria_item_manager_cancel_accessory_texture(patch_handle_t asset) {
    if (!patchlib_is_valid(asset)) return false;
    bool removed = false;
    for (int i = 0; i < g_pending_accessory_count;) {
        if (g_pending_accessories[i].asset != asset) {
            ++i;
            continue;
        }
        --g_pending_accessory_count;
        memmove(&g_pending_accessories[i], &g_pending_accessories[i + 1],
                (size_t)(g_pending_accessory_count - i) * sizeof(g_pending_accessories[0]));
        removed = true;
    }
    return removed;
}

static void apply_pending_accessories_now(void) {
    for (int i = 0; i < g_pending_accessory_count; ++i)
        apply_accessory_texture(g_pending_accessories[i].slot,
                                g_pending_accessories[i].index,
                                g_pending_accessories[i].asset);
    g_pending_accessory_count = 0;
}

bool terraria_item_manager_set_accessory_texture(const char *slot, int index,
                                                 patch_handle_t asset) {
    const accessory_slot_t *s = find_accessory_slot(slot);
    if (!s || index < 0 || !patchlib_is_valid(asset)) return false;

    if (g_accessory_assets_loaded)
        return apply_accessory_texture(s, index, asset);

    if (g_pending_accessory_count >=
        (int) (sizeof(g_pending_accessories) / sizeof(g_pending_accessories[0])))
        return false;
    TEKLOG_INFO("equip queue: %s index=%d asset=%p", slot, index, (void *) asset);
    g_pending_accessories[g_pending_accessory_count++] =
            (pending_accessory_t){s, index, asset};
    return true;
}

typedef struct {
    int FlyTime;
    float AccRunSpeedOverride;
    float AccRunAccelerationMult;
    bool HasDownHoverStats;
    float DownHoverSpeedOverride;
    float DownHoverAccelerationMult;
} tef_wing_stats_t;

bool terraria_item_manager_set_wing_stats(const int index, const int fly_time,
                                          const float fly_speed, const float acceleration,
                                          const bool hover, const float hover_speed,
                                          const float hover_acceleration) {
    if (index < 0)
        return false;

    bool ok = false;

    patch_scope {
        patch_own(cls, patchlib_type_get_type("Terraria.ID", "ArmorIDs"));
        patch_own(wing, patchlib_type_get_inner_type(cls, "Wing"));
        patch_own(sets, patchlib_type_get_inner_type(wing, "Sets"));
        patch_own(field, patchlib_type_get_field(sets, "Stats"));

        if (!patchlib_is_valid(field)) {
            TEKLOG_WARN("wing stats: ArmorIDs.Wing.Sets.Stats not found");
            break;
        }

        patch_handle_t arr = PATCH_NULL;
        patchlib_field_get_value(field, PATCH_NULL, &arr);
        if (!patchlib_is_valid(arr)) {
            TEKLOG_WARN("wing stats: Stats array is null");
            break;
        }

        const size_t len = patchlib_array_length(arr);
        if (len <= (size_t) index) {
            TEKLOG_WARN("wing stats: index %d out of range (len=%zu)",
                        index, len);
            break;
        }

        tef_wing_stats_t v = {
            .FlyTime = fly_time,
            .AccRunSpeedOverride = fly_speed,
            .AccRunAccelerationMult = acceleration,
            .HasDownHoverStats = hover,
            .DownHoverSpeedOverride = hover_speed,
            .DownHoverAccelerationMult = hover_acceleration,
        };

        if (!patchlib_array_set(arr, (size_t) index, &v)) {
            TEKLOG_WARN("wing stats: array_set failed (index=%d)", index);
            break;
        }

        TEKLOG_INFO("wing stats[%d]: fly=%d speed=%.2f hover=%d",
                    index, fly_time, fly_speed, hover ? 1 : 0);
        ok = true;
    }

    return ok;
}

bool terraria_item_manager_accessory_texture_ready(const char *slot, int index) {
    const accessory_slot_t *s = find_accessory_slot(slot);
    if (!s || index < 0)
        return false;

    bool ready = false;

    patch_scope {
        patch_handle_t arr = accessory_texture_array(s);
        if (!patchlib_is_valid(arr))
            break;

        if (patchlib_array_length(arr) > (size_t) index) {
            patch_own(asset, PATCH_NULL);
            if (patchlib_array_at(arr, (size_t) index, &asset))
                ready = patchlib_is_valid(asset);
        }
    }

    return ready;
}
