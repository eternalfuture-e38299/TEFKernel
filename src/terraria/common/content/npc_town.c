/* 城镇 NPC 的对话、原生商店和入住扩展。 */
#include "internal/terraria/content/npc_town.h"
#include "internal/terraria/content/npc_manager.h"
#include "internal/log.h"
#include "patchlib/field.h"
#include "patchlib/method.h"
#include "patchlib/struct/array.h"
#include "patchlib/struct/list.h"
#include "patchlib/struct/string.h"
#include "patchlib/il2cpp_api.h"
#if defined(__ANDROID__)
#include "internal/terraria/android/content/tile_pe_patch.h"
#endif

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TOWN_FALLBACK_HEAD = 1, /* 向导头像。 */
    TOWN_SHOP_SLOT = 99, /* 1.4.6 原版商店使用 1–25，表容量为 100。 */
    MAX_TOWN_OFFERS = 40,
    TOWN_SPAWN_SUCCESS = 1,
    TOWN_RELOCATED_HOMELESS = 2,
    TOWN_HOUSE_NO_SPAWN = 5,
};

typedef struct {
    terraria_npc_handle_t *npc;
    terraria_npc_town_config_t config;
    size_t next_line;
    patch_handle_t (*get_head)(terraria_npc_handle_t *npc);
    int head_index;
    int reported_priority;
    int reported_room_result;
} town_entry_t;

static tefstd_vector_t towns, handles, hooks;
static bool ready, chat_ready, shop_ready, arrival_ready;
static short vanilla_items;
static patch_handle_t f_type, f_active, f_town, f_friendly, f_homeless;
static patch_handle_t f_npcs, f_net_mode, f_category;
static patch_handle_t f_day_time, f_eclipse, f_invasion_type;
static patch_handle_t f_candidates, f_prioritized, f_spawn_timer, m_any_npcs, m_spawn_town;
static patch_handle_t f_best_x, f_best_y, m_select_town;
static patch_handle_t f_room_manager, f_has_room, f_is_town_pet;
#if !defined(__ANDROID__)
static patch_handle_t f_npc_count;
#endif
static int candidate_limit;
static patch_handle_t f_stock, f_price, f_shop_item, m_defaults;
static patch_handle_t m_local_player, f_main_instance, m_open_shop, m_set_shop;
static patch_handle_t f_price_adjustment, f_happiness, f_town_heads;
#if defined(__ANDROID__)
static patch_handle_t f_head_order;
static patch_handle_t f_talk, f_layout, f_icons, f_shop_icon, m_icon_texture, m_label, m_shops;
static patch_handle_t f_gui, f_pages, m_page_selected, m_open_pages, f_option_count;
static patch_handle_t m_mouse_world, m_inventory_open, f_position, f_width, f_height;
#else
static patch_handle_t m_talk, f_action_index, f_shops;
static patch_handle_t f_head_renderer, f_outline_textures, f_outline_cache;
/* PC 房屋查询 UI 的头像相关表（见 extend_housing_head_sets） */
static patch_handle_t f_head_id_count, f_cannot_draw_housing, f_housing_head_order;
static patch_handle_t f_holds_head_index;
#endif
static _Thread_local const terraria_npc_town_config_t *opening_shop;
static _Thread_local bool stocked;
static _Thread_local int spawn_timer_before;

static town_entry_t *find_town(const terraria_npc_handle_t *npc) {
    if (!npc)
        return NULL;
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        town_entry_t *entry = tefstd_vector_at(&towns, i);
        if (entry->npc == npc)
            return entry;
    }
    return NULL;
}

static int npc_type(patch_handle_t npc) {
    int type = -1;
    if (npc)
        patchlib_field_get_value(f_type, npc, &type);
    return type;
}

static town_entry_t *town_by_instance(patch_handle_t npc) {
    if (!tefstd_vector_size(&towns))
        return NULL;
    return find_town(terraria_npc_manager_get_npc(npc_type(npc)));
}

static patch_handle_t read_object(patch_handle_t field, patch_handle_t instance) {
    patch_handle_t value = PATCH_NULL;
    patchlib_field_get_value(field, instance, &value);
    return value;
}

static bool read_bool(patch_handle_t field, patch_handle_t instance) {
    bool value = false;
    patchlib_field_get_value(field, instance, &value);
    return value;
}

static int read_int(patch_handle_t field, patch_handle_t instance) {
    int value = 0;
    patchlib_field_get_value(field, instance, &value);
    return value;
}

static patch_handle_t array_object_at(patch_handle_t array, int index) {
    patch_handle_t npc = PATCH_NULL;
    if (array && index >= 0 && (size_t)index < patchlib_array_length(array))
        patchlib_array_at(array, (size_t)index, &npc);
    return npc;
}

static town_entry_t *talking_town(void) {
    if (!tefstd_vector_size(&towns))
        return NULL;
    patch_handle_t player = PATCH_NULL;
    if (!patchlib_method_invoke_args(m_local_player, PATCH_NULL, &player, NULL) || !player)
        return NULL;
    int index = -1;
#if defined(__ANDROID__)
    patchlib_field_get_value(f_talk, player, &index);
#else
    patchlib_method_invoke_args(m_talk, player, &index, NULL);
#endif
    patchlib_free(player);
    if (index < 0)
        return NULL;

    patch_handle_t array = read_object(f_npcs, PATCH_NULL);
    patch_handle_t npc = array_object_at(array, index);
    town_entry_t *entry = npc && read_bool(f_active, npc) ? town_by_instance(npc) : NULL;
    patchlib_free(npc);
    patchlib_free(array);
    return entry;
}

void npc_town_apply_defaults(terraria_npc_handle_t *npc, patch_handle_t instance) {
    if (!find_town(npc))
        return;
    bool yes = true;
    patchlib_field_set_value(f_town, instance, &yes);
    patchlib_field_set_value(f_friendly, instance, &yes);
    patchlib_field_set_value(f_homeless, instance, &yes);
}

/* Player.SetTalkNPC 会先登记图鉴聊天记录，再显示台词。自定义 ID 不在原版图鉴表中。 */
static bool town_bestiary_credit_prefix(patch_handle_t instance, void **args,
                                        const patch_method_signature_t *sig, void *result) {
    (void)args;
    (void)sig;
    const town_entry_t *entry = town_by_instance(instance);
    if (!entry || !result)
        return false;

    const terraria_npc_handle_t *npc = entry->npc;
    const char *format = "TEF.NPC/%s/%s/%s";
    const int length = snprintf(NULL, 0, format, npc->parent_modloader_id,
                                npc->parent_id, npc->internal_name);
    if (length < 0)
        return false;
    char *key = malloc((size_t)length + 1);
    if (!key)
        return false;
    snprintf(key, (size_t)length + 1, format, npc->parent_modloader_id,
             npc->parent_id, npc->internal_name);
    patch_handle_t text = patchlib_string_create(key);
    free(key);
    if (!text)
        return false;
    *(patch_handle_t *)result = text;
    return true;
}

#if defined(__ANDROID__)
static bool append_housing_head(int index) {
    patch_handle_t order = read_object(f_head_order, PATCH_NULL);
    const size_t length = order ? patchlib_array_length(order) : 0;
    for (size_t i = length; i > 0; --i) {
        int existing = -1;
        patchlib_array_at(order, i - 1, &existing);
        if (existing == index) {
            patchlib_free(order);
            return true;
        }
    }
    patch_handle_t expanded = order ? patchlib_array_resize(order, length + 1, NULL) : PATCH_NULL;
    const bool added = expanded && patchlib_array_set(expanded, length, &index);
    if (added)
        patchlib_field_set_value(f_head_order, PATCH_NULL, &expanded);
    patchlib_free(expanded);
    patchlib_free(order);
    return added;
}
#else
/* 地图描边渲染器持有旧头像数组；扩容时保留已经生成的描边纹理。 */
static bool sync_town_head_renderer(patch_handle_t heads, size_t count) {
    patch_handle_t renderer = read_object(f_head_renderer, PATCH_NULL);
    if (!renderer)
        return true; /* 渲染器稍后创建时会读取新的头像数组。 */

    patch_handle_t cache = read_object(f_outline_cache, renderer);
    patch_handle_t expanded = cache ? patchlib_array_resize(cache, count, NULL) : PATCH_NULL;
    if (expanded) {
        patchlib_field_set_value(f_outline_textures, renderer, &heads);
        patchlib_field_set_value(f_outline_cache, renderer, &expanded);
    }
    const bool synced = expanded != PATCH_NULL;
    patchlib_free(expanded);
    patchlib_free(cache);
    patchlib_free(renderer);
    return synced;
}

/* PC 房屋查询 UI（Main.DrawNPCHousesInUI）：
 *   · 以 headIndexSafe <= NPCHeadID.Count 为闸门；
 *   · 再索引 CannotBeDrawnInHousingUI 与 Main._npcIndexWhoHoldsHeadIndex
 *     （长度均为 Count = 81）；
 *   · 只遍历 HeadListOrder 里列出的下标。
 * 自定义头像追加在 81 号（== Count）时闸门放行、两张表越界 → 异常被
 * Main 的 ignoreErrors 吞掉 → 整个房屋菜单不画。追加头像时把这些
 * 一起补齐（tML 对 Mod 头像同样抬高 NPCHeadID.Count）。 */
static bool extend_housing_head_sets(int index) {
    const int need = index + 1;

    /* CannotBeDrawnInHousingUI：新槽 false（允许绘制） */
    if (patchlib_is_valid(f_cannot_draw_housing)) {
        patch_handle_t arr = read_object(f_cannot_draw_housing, PATCH_NULL);
        if (arr && (size_t) need > patchlib_array_length(arr)) {
            patch_handle_t bigger = patchlib_array_resize(arr, (size_t) need, NULL);
            if (bigger)
                patchlib_field_set_value(f_cannot_draw_housing, PATCH_NULL, &bigger);
            patchlib_free(bigger);
        }
        patchlib_free(arr);
    }

    /* HeadListOrder：把新头像下标加进绘制顺序（幂等） */
    if (patchlib_is_valid(f_housing_head_order)) {
        patch_handle_t order = read_object(f_housing_head_order, PATCH_NULL);
        const size_t length = order ? patchlib_array_length(order) : 0;
        bool found = false;
        for (size_t i = length; i > 0; --i) {
            int existing = -1;
            if (patchlib_array_at(order, i - 1, &existing) && existing == index) {
                found = true;
                break;
            }
        }
        if (!found) {
            patch_handle_t expanded =
                    order ? patchlib_array_resize(order, length + 1, NULL) : PATCH_NULL;
            if (expanded && patchlib_array_set(expanded, length, &index))
                patchlib_field_set_value(f_housing_head_order, PATCH_NULL, &expanded);
            patchlib_free(expanded);
        }
        patchlib_free(order);
    }

    /* NPCHeadID.Count 抬到 need，闸门才会放行新下标 */
    if (patchlib_is_valid(f_head_id_count)) {
        int count = 0;
        patchlib_field_get_value(f_head_id_count, PATCH_NULL, &count);
        if (count < need) {
            patchlib_field_set_value(f_head_id_count, PATCH_NULL, &need);
        }
    }

    /* Main._npcIndexWhoHoldsHeadIndex（实例字段）扩到 need */
    if (patchlib_is_valid(f_holds_head_index)) {
        patch_handle_t main_inst = read_object(f_main_instance, PATCH_NULL);
        if (main_inst) {
            patch_handle_t arr = read_object(f_holds_head_index, main_inst);
            if (arr && (size_t) need > patchlib_array_length(arr)) {
                patch_handle_t bigger = patchlib_array_resize(arr, (size_t) need, NULL);
                if (bigger)
                    patchlib_field_set_value(f_holds_head_index, main_inst, &bigger);
                patchlib_free(bigger);
            }
            patchlib_free(arr);
            patchlib_free(main_inst);
        }
    }
    return true;
}
#endif

/* 房屋旗帜直接把返回值用作头像下标。每种居民使用独立槽位，
 * 让按头像索引识别居民的界面能区分使用同一张占位图的 NPC。 */
static bool town_head_prefix(patch_handle_t instance, void **args,
                             const patch_method_signature_t *sig, void *result) {
    (void)instance;
    (void)sig;
    if (!args || !args[0] || !result || !tefstd_vector_size(&towns))
        return false;
    town_entry_t *entry = find_town(terraria_npc_manager_get_npc(*(int *)args[0]));
    if (!entry)
        return false;

    patch_handle_t heads = read_object(f_town_heads, PATCH_NULL);
    const size_t count = heads ? patchlib_array_length(heads) : 0;
    if (entry->head_index < 0 || (size_t)entry->head_index >= count) {
        entry->head_index = -1;
        patch_handle_t fallback = array_object_at(heads, TOWN_FALLBACK_HEAD);
        if (fallback) {
            patch_handle_t asset = entry->get_head ? entry->get_head(entry->npc) : PATCH_NULL;
            patch_handle_t expanded = patchlib_array_resize(heads, count + 1, NULL);
            bool added = expanded && patchlib_array_set(expanded, count, asset ? &asset : &fallback);
#if defined(__ANDROID__)
            added = added && append_housing_head((int)count);
#else
            added = added && f_head_renderer && f_outline_textures && f_outline_cache &&
                sync_town_head_renderer(expanded, count + 1) &&
                extend_housing_head_sets((int)count);
#endif
            if (added) {
                patchlib_field_set_value(f_town_heads, PATCH_NULL, &expanded);
                entry->head_index = (int)count;
            }
            patchlib_free(expanded);
            patchlib_free(asset);
            patchlib_free(fallback);
        }
    }
    patchlib_free(heads);
    *(int *)result = entry->head_index >= 0 ? entry->head_index : TOWN_FALLBACK_HEAD;
    return true;
}

static bool chat_prefix(patch_handle_t npc, void **args,
                        const patch_method_signature_t *sig, void *result) {
    (void)args;
    (void)sig;
    town_entry_t *entry = town_by_instance(npc);
    if (!entry || !result)
        return false;
    const size_t count = entry->config.dialogue_count;
    const char *line = count ? entry->config.dialogue[entry->next_line] : "...";
    patch_handle_t text = patchlib_string_create(line);
    if (!text)
        return false;
    *(patch_handle_t *)result = text;
    if (count)
        entry->next_line = (entry->next_line + 1) % count;
    return true;
}

/* 自定义城镇 NPC 没有原版性格和心情文本，使用中性价格。 */
static bool custom_mood_prefix(patch_handle_t helper, void **args,
                               const patch_method_signature_t *sig, void *result) {
    (void)sig;
    (void)result;
    if (!args || !args[1] || !town_by_instance(*(patch_handle_t *)args[1]))
        return false;
    float neutral = 1.0f;
    patch_handle_t empty = patchlib_string_create("");
    patchlib_field_set_value(f_price_adjustment, helper, &neutral);
    patchlib_field_set_value(f_happiness, helper, &empty);
    patchlib_free(empty);
    return true;
}

static void stock_postfix(patch_handle_t storage, void **args, void *result,
                          const patch_method_signature_t *sig) {
    (void)result;
    (void)sig;
    if (!opening_shop || !args || !args[0] || *(int *)args[0] != TOWN_SHOP_SLOT)
        return;

    const terraria_npc_town_config_t *config = opening_shop;
    patch_handle_t array = read_object(f_stock, storage);
    const size_t length = array ? patchlib_array_length(array) : 0;
    stocked = length >= config->shop_count;
    for (size_t i = 0; i < length; ++i) {
        patch_handle_t item = PATCH_NULL;
        patchlib_array_at(array, i, &item);
        if (!item) {
            stocked = false;
            continue;
        }
        const bool offer = i < config->shop_count;
        int id = offer ? config->shop[i].item_id : 0;
        patch_handle_t variant = PATCH_NULL;
        void *defaults_args[] = {&id, &variant};
        if (patchlib_method_invoke_args(m_defaults, item, NULL, defaults_args)) {
            /* Nullable<int> 的 HasValue 和对齐后的铜币值。 */
            struct { uint8_t present; int32_t value; } price = {
                offer, offer ? config->shop[i].copper : 0
            };
            bool is_shop_item = offer;
#if defined(__ANDROID__)
            /* 按 IL2CPP 的 Nullable<int> 布局写入价格。 */
            void *slot = patchlib_field_get_pointer(f_price, item);
            if (slot)
                memcpy(slot, &price, sizeof(price));
            else
                stocked = false;
#else
            patchlib_field_set_value(f_price, item, &price);
#endif
            patchlib_field_set_value(f_shop_item, item, &is_shop_item);
        } else {
            stocked = false;
        }
        patchlib_free(item);
    }
    patchlib_free(array);
}

static bool open_custom_shop(const town_entry_t *entry) {
    if (!entry || !entry->config.shop_count || opening_shop)
        return false;
    patch_handle_t main = read_object(f_main_instance, PATCH_NULL);
    if (!main)
        return false;
    patch_handle_t shops = PATCH_NULL;
#if defined(__ANDROID__)
    patchlib_method_invoke_args(m_shops, main, &shops, NULL);
#else
    shops = read_object(f_shops, main);
#endif
    patch_handle_t storage = array_object_at(shops, TOWN_SHOP_SLOT);
    patchlib_free(shops);
    if (!storage) {
        patchlib_free(main);
        TEKLOG_ERROR("城镇 NPC 专用商店槽 %d 不可用", TOWN_SHOP_SLOT);
        return false;
    }
    patchlib_free(storage);

    int index = TOWN_SHOP_SLOT;
    void *args[] = {&index};
    const terraria_npc_town_config_t config = entry->config;
    opening_shop = &config;
    stocked = false;
    const bool invoked = patchlib_method_invoke_args(m_open_shop, main, NULL, args);
    opening_shop = NULL;
    patchlib_free(main);
    if (!invoked || !stocked) {
        int closed = 0;
        void *close_args[] = {&closed};
        patchlib_method_invoke_args(m_set_shop, PATCH_NULL, NULL, close_args);
        TEKLOG_ERROR("城镇 NPC 商店库存初始化失败");
        return false;
    }
    return true;
}

/* 邻居表：原版 ProcessMood 用 bool[NPCID.Count] 收集附近居民，
 * 自定义居民（type >= NPCID.Count）在里面必然越界 → 任何原版居民附近
 * 有自定义居民时，SetTalkNPC 的 GetShoppingSettings 抛异常、对话打不开。
 * 双端都在 GetNearbyResidentNPCs 返回后移除超出类型域的条目。 */
static void nearby_mood_postfix(patch_handle_t helper, void **args, void *result,
                                const patch_method_signature_t *sig) {
    (void)helper;
    (void)sig;
    if (!result || !tefstd_vector_size(&towns))
        return;
    patch_handle_t list = *(patch_handle_t *)result;
    if (!list)
        return;
    patch_handle_t array = patchlib_list_get_array(list);
    patch_handle_t count_field = patchlib_type_get_field(il2cpp_object_get_class(list), "_size");
    if (!array || !count_field)
        return;
    int length = read_int(count_field, list);
    const int vanilla_count = terraria_npc_id_get_count();
    int *within_house = args && args[1] ? *(int **)args[1] : NULL;
    for (int i = length; i-- > 0;) {
        patch_handle_t npc = array_object_at(array, i);
        if (npc && npc_type(npc) >= vanilla_count && patchlib_list_remove_at(list, (size_t)i) &&
            within_house && *within_house > 0)
            --*within_house;
    }
}

#if defined(__ANDROID__)
static void shop_button_postfix(patch_handle_t dialogue, void **args, void *result,
                                const patch_method_signature_t *sig) {
    (void)result;
    (void)sig;
    if (!shop_ready || !args || !args[0] || !args[1])
        return;
    /* ffi 的参数槽保存 ref 指针，实际输出在调用方栈上。 */
    patch_handle_t *text_out = *(patch_handle_t **)args[0];
    patch_handle_t *texture_out = *(patch_handle_t **)args[1];
    if (!text_out || !texture_out)
        return;
    const town_entry_t *entry = talking_town();
    if (!entry || !entry->config.shop_count)
        return;

    patch_handle_t layout = read_object(f_layout, PATCH_NULL);
    patch_handle_t icons = layout ? read_object(f_icons, layout) : PATCH_NULL;
    patch_handle_t icon = icons ? read_object(f_shop_icon, icons) : PATCH_NULL;
    patch_handle_t texture = PATCH_NULL;
    if (!icon || !patchlib_method_invoke_args(m_icon_texture, icon, &texture, NULL) || !texture)
        return;
    patch_handle_t key = patchlib_string_create("LegacyInterface.28");
    patch_handle_t text = PATCH_NULL;
    void *label_args[] = {&key};
    if (key)
        patchlib_method_invoke_args(m_label, PATCH_NULL, &text, label_args);
    if (!text)
        text = patchlib_string_create("Shop");
    if (text) {
        *text_out = text;
        *texture_out = texture;
        if (dialogue && read_int(f_option_count, dialogue) == 0) {
            int count = 1;
            patchlib_field_set_value(f_option_count, dialogue, &count);
        }
    }
}

static bool shop_click_prefix(patch_handle_t dialogue, void **args,
                              const patch_method_signature_t *sig, void *result) {
    (void)dialogue;
    (void)args;
    (void)sig;
    (void)result;
    if (!shop_ready)
        return false;
    const town_entry_t *entry = talking_town();
    if (!entry || !entry->config.shop_count)
        return false;
    patch_handle_t gui = read_object(f_gui, PATCH_NULL);
    patch_handle_t pages = gui ? read_object(f_pages, gui) : PATCH_NULL;
    if (pages && open_custom_shop(entry)) {
        /* 页面选择由移动端 GUI 管理，控制器和触控走同一入口。 */
        int inventory = 2, shop = 4; /* GUIPageIcons.Category */
        uint64_t selected = 0;
        void *selected_args[] = {&shop};
        if (!patchlib_method_invoke_args(m_page_selected, pages, &selected, selected_args) ||
            !selected) {
            void *open_args[] = {&inventory, &shop};
            if (!patchlib_method_invoke_args(m_open_pages, pages, NULL, open_args))
                TEKLOG_ERROR("城镇 NPC 商店页面打开失败");
        }
    }
    return true;
}

static void target_postfix(patch_handle_t self, void **args, void *result,
                           const patch_method_signature_t *sig) {
    (void)self;
    (void)sig;
    if (!result || *(patch_handle_t *)result || !tefstd_vector_size(&towns))
        return;

    typedef struct { float x, y; } position_t;
    position_t aim = {0}, player_pos = {0};
    uint64_t inventory = 0;
    patch_handle_t player = PATCH_NULL;
    if (!patchlib_method_invoke_args(m_inventory_open, PATCH_NULL, &inventory, NULL) ||
        inventory || !patchlib_method_invoke_args(m_mouse_world, PATCH_NULL, &aim, NULL) ||
        !patchlib_method_invoke_args(m_local_player, PATCH_NULL, &player, NULL) || !player)
        return;
    patchlib_field_get_value(f_position, player, &player_pos);
    if (fabsf(aim.x - player_pos.x) > 96 || fabsf(aim.y - player_pos.y) > 80)
        return;
    patch_handle_t array = read_object(f_npcs, PATCH_NULL);
    const size_t size = array ? patchlib_array_length(array) : 0;
    for (size_t i = 0; i < size; ++i) {
        patch_handle_t npc = array_object_at(array, (int)i);
        if (!npc || !read_bool(f_active, npc) || !town_by_instance(npc))
            continue;
        position_t pos = {0};
        patchlib_field_get_value(f_position, npc, &pos);
        if (aim.x >= pos.x && aim.x < pos.x + read_int(f_width, npc) &&
            aim.y >= pos.y && aim.y < pos.y + read_int(f_height, npc)) {
            *(patch_handle_t *)result = npc;
            if (args && args[0] && *(bool **)args[0])
                **(bool **)args[0] = false;
            return;
        }
    }
}
#else
static bool shop_condition_prefix(patch_handle_t action, void **args,
                                   const patch_method_signature_t *sig, void *result) {
    (void)args;
    (void)sig;
    if (!shop_ready || !result || read_int(f_action_index, action) != TOWN_SHOP_SLOT)
        return false;
    const town_entry_t *entry = talking_town();
    *(bool *)result = entry && entry->config.shop_count;
    return true;
}

static bool shop_interact_prefix(patch_handle_t action, void **args,
                                  const patch_method_signature_t *sig, void *result) {
    (void)args;
    (void)sig;
    (void)result;
    if (read_int(f_action_index, action) != TOWN_SHOP_SLOT)
        return false;
    open_custom_shop(talking_town());
    return true;
}

static patch_handle_t m_register_shop;
static bool desktop_shop_registered;

static void register_desktop_shop(patch_handle_t self, void **args, void *result,
                                  const patch_method_signature_t *sig) {
    (void)self;
    (void)args;
    (void)result;
    (void)sig;
    if (!shop_ready || desktop_shop_registered)
        return;
    int unused_npc = -1, index = TOWN_SHOP_SLOT;
    patch_handle_t custom_key = PATCH_NULL;
    void *parameters[] = {&unused_npc, &index, &custom_key};
    desktop_shop_registered = patchlib_method_invoke_args(
        m_register_shop, PATCH_NULL, NULL, parameters);
}
#endif

/* ScoreRoom 的兼容性查询依赖原版样本；普通自定义居民使用类别 0。 */
static bool room_compatibility_prefix(patch_handle_t manager, void **args,
                                      const patch_method_signature_t *sig, void *result) {
    (void)manager;
    (void)sig;
    if (!args || !args[0] || !args[1] || !result ||
        !find_town(terraria_npc_manager_get_npc(*(int *)args[0])))
        return false;
    patch_handle_t resident = *(patch_handle_t *)args[1];
    if (!resident)
        return false;
    *(bool *)result = read_int(f_category, resident) != 0;
    return true;
}

/* 只在原版计时器完成一轮重算后补录候选，与 tModLoader 的注入点一致。 */
static bool candidate_update_prefix(patch_handle_t main, void **args,
                                    const patch_method_signature_t *sig, void *result) {
    (void)main;
    (void)args;
    (void)sig;
    (void)result;
    spawn_timer_before = read_int(f_spawn_timer, PATCH_NULL);
    return false;
}

static void candidate_update_postfix(patch_handle_t main, void **args, void *result,
                                     const patch_method_signature_t *sig) {
    (void)main;
    (void)args;
    (void)result;
    (void)sig;
    if (!candidate_limit || spawn_timer_before <= 0 ||
        read_int(f_spawn_timer, PATCH_NULL) != 0 || read_int(f_net_mode, PATCH_NULL) != 0)
        return;

    if (!terraria_npc_manager_ensure_town_rooms(candidate_limit))
        return;

    patch_handle_t candidates = read_object(f_candidates, PATCH_NULL);
    if (!candidates)
        return;
    const size_t length = patchlib_array_length(candidates);
    /* 城镇 NPC 候选表是 bool[]，每项按一字节读写。 */
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        town_entry_t *entry = tefstd_vector_at(&towns, i);
        int id = entry->npc->runtime_id;
        if (id < terraria_npc_id_get_count() || id >= candidate_limit || (size_t)id >= length)
            continue;

        bool allowed = false;
        if (entry->config.can_move_in) {
            uint64_t exists = 1;
            void *any_args[] = {&id};
            allowed = patchlib_method_invoke_args(m_any_npcs, PATCH_NULL, &exists, any_args) &&
                      !exists && entry->config.can_move_in(entry->npc);
        }
        if (!patchlib_array_set(candidates, (size_t)id, &allowed)) {
            if (allowed)
                TEKLOG_WARN("城镇 NPC：无法写入候选 %d", id);
            continue;
        }
        if (!allowed) {
            entry->reported_priority = -1;
            continue;
        }
        if (read_int(f_prioritized, PATCH_NULL) == 0)
            patchlib_field_set_value(f_prioritized, PATCH_NULL, &id);
        const int priority = read_int(f_prioritized, PATCH_NULL);
        if (priority != entry->reported_priority) {
            TEKLOG_INFO("城镇 NPC：候选 %d 已登记，原版当前优先候选 %d", id, priority);
            entry->reported_priority = priority;
        }
    }
    patchlib_free(candidates);
}

/* 周期验房找到空房后，用原版允许新居民的入口重试。
 * 优先值可能已被原版的无家居民扫描改写，或因上一次迁入清成 0。 */
static void candidate_room_scan_postfix(patch_handle_t world, void **args, void *result,
                                        const patch_method_signature_t *sig) {
    (void)world;
    (void)sig;
    if (!candidate_limit || !result || *(int *)result != TOWN_HOUSE_NO_SPAWN ||
        !args || !args[0] || !args[1] || !args[2] || *(bool *)args[2] ||
        read_int(f_net_mode, PATCH_NULL) != 0 ||
        !read_bool(f_day_time, PATCH_NULL) || read_bool(f_eclipse, PATCH_NULL) ||
        read_int(f_invasion_type, PATCH_NULL) > 0)
        return;

    const int priority = read_int(f_prioritized, PATCH_NULL);
    patch_handle_t candidates = read_object(f_candidates, PATCH_NULL);
    if (!candidates)
        return;

    const size_t length = patchlib_array_length(candidates);
    town_entry_t *selected = NULL;
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        town_entry_t *entry = tefstd_vector_at(&towns, i);
        const int id = entry->npc->runtime_id;
        if (!entry->config.can_move_in || id < terraria_npc_id_get_count() ||
            id >= candidate_limit || (size_t)id >= length ||
            (selected && id != priority))
            continue;
        bool allowed = false;
        if (patchlib_array_at(candidates, (size_t)id, &allowed) && allowed) {
            selected = entry;
            if (id == priority)
                break;
        }
    }
    patchlib_free(candidates);
    if (!selected)
        return;

    int id = selected->npc->runtime_id;
    if (id != priority) {
        /* 先检查原版能否给这间房选出候选，保留可入住的原版居民优先级。 */
        int x = read_int(f_best_x, PATCH_NULL);
        int y = read_int(f_best_y, PATCH_NULL);
        void *select_args[] = {&x, &y};
        uint64_t native_id = 0;
        if (!patchlib_method_invoke_args(m_select_town, PATCH_NULL, &native_id, select_args) ||
            ((int)native_id > 0 && (int)native_id < terraria_npc_id_get_count()))
            return;

        patchlib_field_set_value(f_prioritized, PATCH_NULL, &id);
    }

    bool can_spawn = true;
    void *spawn_args[] = {args[0], args[1], &can_spawn};
    uint64_t outcome = TOWN_HOUSE_NO_SPAWN;
    const bool invoked = patchlib_method_invoke_args(m_spawn_town, PATCH_NULL, &outcome, spawn_args);
    if ((!invoked || ((int)outcome != TOWN_SPAWN_SUCCESS &&
                     (int)outcome != TOWN_RELOCATED_HOMELESS)) && id != priority &&
        read_int(f_prioritized, PATCH_NULL) == id) {
        int saved_priority = priority;
        patchlib_field_set_value(f_prioritized, PATCH_NULL, &saved_priority);
    }
    if (invoked) {
        *(int *)result = (int)outcome;
        if (selected->reported_room_result != (int)outcome || (int)outcome == TOWN_SPAWN_SUCCESS) {
            TEKLOG_INFO("城镇 NPC：候选 %d 的原版验房重试结果 %d（原优先候选 %d）",
                        id, (int)outcome, priority);
            selected->reported_room_result = (int)outcome;
        }
    }
}

static bool array_covers(patch_handle_t field, patch_handle_t instance, int total) {
    patch_handle_t array = read_object(field, instance);
    const bool covers = array && patchlib_array_length(array) >= (size_t)total;
    patchlib_free(array);
    return covers;
}

void npc_town_resize_candidates(int vanilla_count, int total) {
    if (!arrival_ready || total <= vanilla_count)
        return;
    bool has_arrivals = false;
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        const town_entry_t *entry = tefstd_vector_at(&towns, i);
        if (entry->config.can_move_in) {
            has_arrivals = true;
            break;
        }
    }
    if (!has_arrivals)
        return;
    patch_handle_t manager = read_object(f_room_manager, PATCH_NULL);
    const bool tables_ready = manager && array_covers(f_has_room, manager, total) &&
        array_covers(f_candidates, PATCH_NULL, total) && array_covers(f_is_town_pet, PATCH_NULL, total);
    patchlib_free(manager);
    if (!tables_ready) {
        TEKLOG_WARN("城镇 NPC：原版候选或房屋表尚未扩到 %d", total);
        candidate_limit = 0;
        return;
    }

#if defined(__ANDROID__)
    if (!terraria_town_pe_patch_candidates(vanilla_count, total)) {
        candidate_limit = 0;
        return;
    }
#else
    short count = 0;
    patchlib_field_get_value(f_npc_count, PATCH_NULL, &count);
    if (count != total) {
        TEKLOG_WARN("城镇 NPC：原版候选上限为 %d，预期 %d", count, total);
        candidate_limit = 0;
        return;
    }
#endif
    candidate_limit = total;
}

/* 原版攻击入口（AI_007）按 NPCID.Sets 四张表决定城镇 NPC 是否主动
 * 攻击：AttackType==3（近战）、AttackAverageChance>0（触发密度）、
 * AttackTime（挥击时长）、AttackFrameCount（攻击帧数）。自定义 type
 * 的槽位默认空值（不攻击），配置了 town.attack 的居民在扩容后写入。 */

bool npc_town_attack_stats(terraria_npc_handle_t *npc,
                            terraria_npc_town_attack_t *out) {
    if (!npc || !out)
        return false;
    town_entry_t *entry = find_town(npc);
    if (!entry || !entry->config.has_attack || entry->config.attack.damage <= 0)
        return false;
    *out = entry->config.attack;
    return true;
}

static patch_handle_t keep(patch_handle_t handle) {
    if (!handle || tefstd_vector_push_back(&handles, &handle))
        return handle;
    patchlib_free(handle);
    return PATCH_NULL;
}

static patch_handle_t field(patch_handle_t cls, const char *name) {
    return cls ? keep(patchlib_type_get_field(cls, name)) : PATCH_NULL;
}

static patch_handle_t method(patch_handle_t cls, const char *name, int count) {
    return cls ? keep(patchlib_type_get_method_by_param_count(cls, name, count)) : PATCH_NULL;
}

static bool hook(patch_handle_t target, prefix_callback_t pre, postfix_callback_t post) {
    if (!target)
        return false;
    patch_hook_id_t id = patchlib_install_prepost_hook(target, pre, post);
    if (id == PATCH_HOOK_INVALID_ID)
        return false;
    if (tefstd_vector_push_back(&hooks, &id))
        return true;
    patchlib_uninstall_hook(id);
    return false;
}

void npc_town_sync_attack_sets(int total) {
    static patch_handle_t f_attack_type = PATCH_NULL;
    static patch_handle_t f_attack_chance = PATCH_NULL;
    static patch_handle_t f_attack_time = PATCH_NULL;
    static patch_handle_t f_attack_frames = PATCH_NULL;
    static bool resolved = false;

    bool has_attack = false;
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        const town_entry_t *entry = tefstd_vector_at(&towns, i);
        if (entry->config.has_attack) {
            has_attack = true;
            break;
        }
    }
    if (!has_attack)
        return;

    if (!resolved) {
        resolved = true;
        patch_handle_t ids = patchlib_type_get_type("Terraria.ID", "NPCID");
        if (patchlib_is_valid(ids)) {
            patch_handle_t sets = patchlib_type_get_inner_type(ids, "Sets");
            if (patchlib_is_valid(sets)) {
                f_attack_type = keep(patchlib_type_get_field(sets, "AttackType"));
                f_attack_chance = keep(patchlib_type_get_field(sets, "AttackAverageChance"));
                f_attack_time = keep(patchlib_type_get_field(sets, "AttackTime"));
                f_attack_frames = keep(patchlib_type_get_field(sets, "AttackFrameCount"));
            }
            patchlib_free(ids);
        }
    }
    if (!patchlib_is_valid(f_attack_type) || !patchlib_is_valid(f_attack_chance) ||
        !patchlib_is_valid(f_attack_time) || !patchlib_is_valid(f_attack_frames))
        return;

    int written = 0;
    patch_handle_t arr_type = read_object(f_attack_type, PATCH_NULL);
    patch_handle_t arr_chance = read_object(f_attack_chance, PATCH_NULL);
    patch_handle_t arr_time = read_object(f_attack_time, PATCH_NULL);
    patch_handle_t arr_frames = read_object(f_attack_frames, PATCH_NULL);
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        town_entry_t *entry = tefstd_vector_at(&towns, i);
        if (!entry->config.has_attack)
            continue;
        const terraria_npc_town_attack_t *atk = &entry->config.attack;
        const int id = entry->npc->runtime_id;
        if (id < 0 || id >= total || atk->damage <= 0 || atk->average_chance <= 0 ||
            atk->attack_time <= 0 || atk->frame_count < 0) {
            TEKLOG_WARN("城镇 NPC %d 攻击配置非法（damage=%d chance=%d "
                        "time=%d frames=%d total=%d），跳过", id,
                        atk->damage, atk->average_chance, atk->attack_time,
                        atk->frame_count, total);
            continue;
        }
        int attack_type = 3;   /* 近战挥击 */
        int chance = atk->average_chance;
        int time = atk->attack_time;
        int frames = atk->frame_count;
        if (patchlib_is_valid(arr_type))
            patchlib_array_set(arr_type, (size_t) id, &attack_type);
        if (patchlib_is_valid(arr_chance))
            patchlib_array_set(arr_chance, (size_t) id, &chance);
        if (patchlib_is_valid(arr_time))
            patchlib_array_set(arr_time, (size_t) id, &time);
        if (patchlib_is_valid(arr_frames))
            patchlib_array_set(arr_frames, (size_t) id, &frames);
        written++;
    }
    if (patchlib_is_valid(arr_type)) patchlib_free(arr_type);
    if (patchlib_is_valid(arr_chance)) patchlib_free(arr_chance);
    if (patchlib_is_valid(arr_time)) patchlib_free(arr_time);
    if (patchlib_is_valid(arr_frames)) patchlib_free(arr_frames);
    if (written)
        TEKLOG_INFO("城镇 NPC：已写入 %d 条攻击 Sets（total=%d）", written, total);
}


static void install_town_hooks(void) {
    patch_handle_t npc = keep(patchlib_type_get_type("Terraria", "NPC"));
    patch_handle_t main = keep(patchlib_type_get_type("Terraria", "Main"));
    patch_handle_t player = keep(patchlib_type_get_type("Terraria", "Player"));
    patch_handle_t world = keep(patchlib_type_get_type("Terraria", "WorldGen"));
    patch_handle_t rooms = keep(patchlib_type_get_type("Terraria.GameContent", "TownRoomManager"));
    patch_handle_t item = keep(patchlib_type_get_type("Terraria", "Item"));
    patch_handle_t ids = keep(patchlib_type_get_type("Terraria.ID", "ItemID"));
    patch_handle_t count = field(ids, "Count");
    if (count)
        patchlib_field_get_value(count, PATCH_NULL, &vanilla_items);

    f_type = field(npc, "type");
    f_active = field(npc, "active");
    f_town = field(npc, "townNPC");
    f_friendly = field(npc, "friendly");
    f_homeless = field(npc, "homeless");
    if (!f_type || !f_active || !f_town || !f_friendly || !f_homeless)
        return;
    patch_handle_t textures = keep(patchlib_type_get_type("Terraria.GameContent", "TextureAssets"));
    f_town_heads = field(textures, "NpcHead");
#if !defined(__ANDROID__)
    patch_handle_t renderer = keep(patchlib_type_get_type("Terraria.Graphics.Renderers", "OutlinedTextureRenderer"));
    f_head_renderer = field(main, "TownNPCHeadRenderer");
    f_outline_textures = field(renderer, "_matchingArray");
    f_outline_cache = field(renderer, "_contents");
    /* PC 房屋查询 UI 的头像相关表（见 extend_housing_head_sets） */
    patch_handle_t head_ids = keep(patchlib_type_get_type("Terraria.ID", "NPCHeadID"));
    f_head_id_count = field(head_ids, "Count");
    patch_handle_t head_sets = head_ids
            ? keep(patchlib_type_get_inner_type(head_ids, "Sets")) : PATCH_NULL;
    f_cannot_draw_housing = field(head_sets, "CannotBeDrawnInHousingUI");
    f_housing_head_order = field(head_sets, "HeadListOrder");
    f_holds_head_index = field(main, "_npcIndexWhoHoldsHeadIndex");
#endif
    patch_handle_t mood = keep(patchlib_type_get_type("Terraria.GameContent", "ShopHelper"));
    f_price_adjustment = field(mood, "_currentPriceAdjustment");
    f_happiness = field(mood, "_currentHappiness");
    /* 邻居表过滤（见 nearby_mood_postfix）：不过滤会让 ProcessMood 越界，
     * 自定义居民住在附近时，任何原版居民的对话/商店直接打不开。双端必装。 */
    const bool nearby_ok =
            hook(method(mood, "GetNearbyResidentNPCs", 3), NULL, nearby_mood_postfix);
    chat_ready = f_town_heads && f_price_adjustment && f_happiness && nearby_ok &&
        hook(method(npc, "TypeToDefaultHeadIndex", 1), town_head_prefix, NULL) &&
        hook(method(npc, "GetChat", 0), chat_prefix, NULL) &&
        hook(method(npc, "GetBestiaryCreditId", 0), town_bestiary_credit_prefix, NULL) &&
        hook(method(mood, "ProcessMood", 2), custom_mood_prefix, NULL);
    f_npcs = field(main, "npc");
    f_net_mode = field(main, "netMode");
    f_category = field(npc, "housingCategory");
    f_spawn_timer = field(main, "checkForSpawns");
    f_day_time = field(main, "dayTime");
    f_eclipse = field(main, "eclipse");
    f_invasion_type = field(main, "invasionType");
    f_candidates = field(main, "townNPCCanSpawn");
    f_prioritized = field(world, "prioritizedTownNPCType");
    f_room_manager = field(world, "TownManager");
    f_has_room = field(rooms, "_hasRoom");
    patch_handle_t npc_ids = keep(patchlib_type_get_type("Terraria.ID", "NPCID"));
    patch_handle_t sets = npc_ids ? keep(patchlib_type_get_inner_type(npc_ids, "Sets")) : PATCH_NULL;
    f_is_town_pet = field(sets, "IsTownPet");
    m_any_npcs = method(npc, "AnyNPCs", 1);
    m_spawn_town = method(world, "SpawnTownNPC", 3);
    m_select_town = method(world, "IsThereASpawnablePrioritizedTownNPC", 2);
    f_best_x = field(world, "bestX");
    f_best_y = field(world, "bestY");
    const char *room_args[] = {"npc1ByType", "npc2"};
    patch_handle_t room_rule = rooms ? keep(patchlib_type_get_method_by_param_names(
        rooms, "CanNPCsLiveWithEachOther", 2, room_args)) : PATCH_NULL;
#if !defined(__ANDROID__)
    f_npc_count = field(npc_ids, "Count");
    if (!f_npc_count)
        room_rule = PATCH_NULL;
#endif
    arrival_ready = nearby_ok && f_net_mode && f_category && f_spawn_timer && f_candidates && f_prioritized &&
        f_room_manager && f_has_room && f_is_town_pet && m_any_npcs &&
        f_day_time && f_eclipse && f_invasion_type && f_best_x && f_best_y && m_select_town &&
        hook(room_rule, room_compatibility_prefix, NULL) &&
        hook(m_spawn_town, NULL, candidate_room_scan_postfix) &&
        hook(method(main, "UpdateTime_SpawnTownNPCs", 0), candidate_update_prefix, candidate_update_postfix);

    m_local_player = method(main, "get_LocalPlayer", 0);
    f_main_instance = field(main, "instance");
    m_open_shop = method(main, "OpenShop", 1);
    m_set_shop = method(main, "SetNPCShopIndex", 1);
#if defined(__ANDROID__)
    m_shops = method(main, "get_shop", 0);
    const bool shops_ready = m_shops != PATCH_NULL;
#else
    f_shops = field(main, "shop");
    const bool shops_ready = f_shops != PATCH_NULL;
#endif
    f_price = field(item, "shopCustomPrice");
    f_shop_item = field(item, "isAShopItem");
    m_defaults = method(item, "SetDefaults", 2);
#if defined(__ANDROID__)
    patch_handle_t storage = keep(patchlib_type_get_type("Terraria", "InventoryStorage"));
#else
    patch_handle_t storage = keep(patchlib_type_get_type("Terraria", "Chest"));
#endif
    f_stock = field(storage, "item");
    bool stock_ready = shops_ready && f_npcs && m_local_player && f_main_instance && m_open_shop && m_set_shop &&
        f_price && f_shop_item && m_defaults && f_stock &&
        hook(method(storage, "SetupShop", 1), NULL, stock_postfix);
#if defined(__ANDROID__)
    patch_handle_t head_ids = keep(patchlib_type_get_type("Terraria.ID", "NPCHeadID"));
    patch_handle_t head_sets = head_ids ? keep(patchlib_type_get_inner_type(head_ids, "Sets")) : PATCH_NULL;
    f_head_order = field(head_sets, "HeadListOrder");
    f_talk = field(player, "talkNPC");
    patch_handle_t dialogue = keep(patchlib_type_get_type("", "GUINPCDialogue"));
    f_option_count = field(dialogue, "NumberOfOptions");
    patch_handle_t layout = keep(patchlib_type_get_type("", "NPCDialogue_Layout"));
    patch_handle_t icons = layout ? keep(patchlib_type_get_inner_type(layout, "Icons_Layout")) : PATCH_NULL;
    patch_handle_t texture = keep(patchlib_type_get_type("", "Texture_Layout"));
    patch_handle_t language = keep(patchlib_type_get_type("Terraria.Localization", "Language"));
    f_layout = field(layout, "Instance");
    f_icons = field(layout, "Icons");
    f_shop_icon = field(icons, "ShopIcon");
    m_icon_texture = method(texture, "get_Texture", 0);
    m_label = method(language, "GetTextValue", 1);
    patch_handle_t gui = keep(patchlib_type_get_type("", "GUIInstance"));
    patch_handle_t pages = keep(patchlib_type_get_type("", "GUIPageIcons"));
    f_gui = field(gui, "Active");
    f_pages = field(gui, "GUIPageIcons");
    m_page_selected = method(pages, "IsPageSelected", 1);
    m_open_pages = method(pages, "OpenUI", 2);
    shop_ready = stock_ready && nearby_ok && f_talk && f_option_count && f_layout && f_icons && f_shop_icon &&
        f_gui && f_pages && m_page_selected && m_open_pages &&
        m_icon_texture && m_label &&
        hook(method(dialogue, "SetupButtonText", 6), NULL, shop_button_postfix) &&
        hook(method(dialogue, "Option1Clicked", 1), shop_click_prefix, NULL);

    patch_handle_t entity = keep(patchlib_type_get_type("Terraria", "Entity"));
    patch_handle_t quick = keep(patchlib_type_get_type("", "GUIQuickActionButton"));
    m_mouse_world = method(main, "get_MouseWorld", 0);
    m_inventory_open = method(main, "get_playerInventory", 0);
    f_position = field(entity, "position");
    f_width = field(entity, "width");
    f_height = field(entity, "height");
    chat_ready = chat_ready && f_head_order && f_npcs && m_local_player && m_mouse_world &&
        m_inventory_open && f_position && f_width && f_height &&
        hook(method(quick, "GetMouseNPC", 1), NULL, target_postfix);
#else
    m_talk = method(player, "get_talkNPC", 0);
    patch_handle_t interactions = keep(patchlib_type_get_type("Terraria.GameContent", "NPCInteractions"));
    patch_handle_t actions = interactions ? keep(patchlib_type_get_inner_type(interactions, "Actions")) : PATCH_NULL;
    patch_handle_t action = actions ? keep(patchlib_type_get_inner_type(actions, "OpenShop")) : PATCH_NULL;
    f_action_index = field(action, "_shopIndex");
    m_register_shop = method(interactions, "Shop", 3);
    shop_ready = stock_ready && nearby_ok && m_talk && f_action_index && m_register_shop &&
        hook(method(action, "Condition", 0), shop_condition_prefix, NULL) &&
        hook(method(action, "Interact", 0), shop_interact_prefix, NULL) &&
        hook(method(interactions, "Initialize", 0), NULL, register_desktop_shop);
#endif
}

void npc_town_init(void) {
    tefstd_vector_init(&towns, sizeof(town_entry_t));
    tefstd_vector_init(&handles, sizeof(patch_handle_t));
    tefstd_vector_init(&hooks, sizeof(patch_hook_id_t));
}

void npc_town_destroy(void) {
    for (size_t i = tefstd_vector_size(&hooks); i-- > 0;)
        patchlib_uninstall_hook(*(patch_hook_id_t *)tefstd_vector_at(&hooks, i));
    for (size_t i = tefstd_vector_size(&handles); i-- > 0;)
        patchlib_free(*(patch_handle_t *)tefstd_vector_at(&handles, i));
    tefstd_vector_destroy(&hooks);
    tefstd_vector_destroy(&handles);
    tefstd_vector_destroy(&towns);
    ready = chat_ready = shop_ready = arrival_ready = false;
    candidate_limit = 0;
#if !defined(__ANDROID__)
    desktop_shop_registered = false;
#endif
}

void npc_town_forget(terraria_npc_handle_t *npc) {
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        town_entry_t *entry = tefstd_vector_at(&towns, i);
        if (entry->npc == npc) {
            const int id = npc->runtime_id;
            if (entry->config.can_move_in && id >= terraria_npc_id_get_count() && id < candidate_limit) {
                patch_handle_t candidates = read_object(f_candidates, PATCH_NULL);
                bool no_candidate = false;
                if (candidates && (size_t)id < patchlib_array_length(candidates))
                    patchlib_array_set(candidates, (size_t)id, &no_candidate);
                patchlib_free(candidates);
                if (read_int(f_prioritized, PATCH_NULL) == id) {
                    int no_priority = 0;
                    patchlib_field_set_value(f_prioritized, PATCH_NULL, &no_priority);
                }
            }
            tefstd_vector_erase(&towns, i, NULL);
            return;
        }
    }
}

bool terraria_npc_manager_configure_town(terraria_npc_handle_t *npc,
                                         const terraria_npc_town_config_t *config) {
    if (!npc || !config || !npc->parent_modloader_id || !npc->parent_id ||
        !npc->internal_name || find_town(npc) ||
        terraria_npc_manager_find_npc(npc->parent_modloader_id, npc->parent_id, npc->internal_name) != npc ||
        config->shop_count > MAX_TOWN_OFFERS ||
        (config->shop_count && !config->shop) || (config->dialogue_count && !config->dialogue))
        return false;
    if (!ready) {
        install_town_hooks();
        ready = true;
    }
    if (!chat_ready || (config->shop_count && !shop_ready) ||
        (config->can_move_in && !arrival_ready)) {
        TEKLOG_ERROR("城镇 NPC 原版入口不可用：对话=%d 商店=%d 入住=%d",
                     chat_ready, shop_ready, arrival_ready);
        return false;
    }
    for (size_t i = 0; i < config->dialogue_count; ++i)
        if (!config->dialogue[i] || !config->dialogue[i][0])
            return false;
    for (size_t i = 0; i < config->shop_count; ++i) {
        const terraria_npc_shop_offer_t *offer = &config->shop[i];
        if (offer->item_id <= 0 || offer->item_id >= vanilla_items ||
            offer->copper <= 0 || offer->copper > 100000000)
            return false;
    }
    const town_entry_t entry = {.npc = npc, .config = *config, .head_index = -1,
                                .reported_priority = -1, .reported_room_result = -1};
    if (!tefstd_vector_push_back(&towns, &entry))
        return false;
    npc->spawn_weight = 0;
    return true;
}


bool terraria_npc_manager_configure_town_head(
        terraria_npc_handle_t *npc, patch_handle_t (*get_head)(terraria_npc_handle_t *npc)) {
    town_entry_t *entry = find_town(npc);
    if (!entry || !get_head || entry->head_index >= 0)
        return false;
    entry->get_head = get_head;
    return true;
}
