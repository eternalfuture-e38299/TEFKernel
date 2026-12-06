/* 城镇 NPC 的对话、原生商店和入住扩展。 */
#include "internal/terraria/content/npc_town.h"
#include "internal/log.h"
#include "patchlib/field.h"
#include "patchlib/method.h"
#include "patchlib/struct/array.h"
#include "patchlib/struct/string.h"
#if defined(__ANDROID__)
#include "patchlib/il2cpp_api.h"
#include "patchlib/struct/list.h"
#endif

#include <math.h>
#include <stdint.h>
#include <string.h>

enum {
    TOWN_SHOP_SLOT = 99, /* 1.4.6 原版商店使用 1–25，表容量为 100。 */
    MAX_TOWN_OFFERS = 40,
    TOWN_SPAWN_SUCCESS = 1,
    TOWN_HOUSE_NO_SPAWN = 5,
};

typedef struct {
    terraria_npc_handle_t *npc;
    terraria_npc_town_config_t config;
    size_t next_line;
} town_entry_t;

static tefstd_vector_t towns, handles, hooks;
static bool ready, chat_ready, shop_ready, arrival_ready;
static short vanilla_items;
static patch_handle_t f_type, f_active, f_town, f_friendly, f_homeless;
static patch_handle_t f_home_x, f_home_y, f_homeless_despawn, f_net_update;
static patch_handle_t f_npcs, f_net_mode, f_day, f_eclipse, m_game_menu;
static patch_handle_t f_room_score, f_best_x, f_best_y, f_category;
static patch_handle_t m_score_room, m_occupied, m_any_npcs;
static patch_handle_t f_stock, f_price, f_shop_item, m_defaults;
static patch_handle_t m_local_player, f_main_instance, m_open_shop, m_set_shop;
#if defined(__ANDROID__)
static patch_handle_t f_talk, f_layout, f_icons, f_shop_icon, m_icon_texture, m_label, m_shops;
static patch_handle_t f_gui, f_pages, m_page_selected, m_open_pages, f_option_count;
static patch_handle_t f_price_adjustment, f_happiness;
static patch_handle_t m_mouse_world, m_inventory_open, f_position, f_width, f_height;
#else
static patch_handle_t m_talk, f_action_index, f_game_menu, f_shops;
#endif
static _Thread_local const terraria_npc_town_config_t *opening_shop;
static _Thread_local bool stocked;
static _Thread_local unsigned nearby_scan_depth;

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

/* PE 会内联 IsNotReallyTownNPC；在心情计算入口给自定义商人中性价格。 */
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
    return true;
}

/* 邻居表在 PE 按原版 NPCID.Count 分配，先移除超出类型域的条目。 */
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

static bool move_into_room(int id) {
    int ignored = -1;
    patch_handle_t feedback = PATCH_NULL;
    void *score_args[] = {&ignored, &id, &feedback};
    if (!patchlib_method_invoke_args(m_score_room, PATCH_NULL, NULL, score_args) ||
        read_int(f_room_score, PATCH_NULL) <= 0)
        return false;
    int x = read_int(f_best_x, PATCH_NULL), y = read_int(f_best_y, PATCH_NULL);
    uint64_t occupied = 1;
    void *occupied_args[] = {&x, &y, &id};
    if (x <= 0 || y <= 0 ||
        !patchlib_method_invoke_args(m_occupied, PATCH_NULL, &occupied, occupied_args) || occupied)
        return false;

    const int index = terraria_npc_manager_spawn(id, x * 16.0f + 8, y * 16.0f - 24);
    patch_handle_t array = read_object(f_npcs, PATCH_NULL);
    patch_handle_t npc = array_object_at(array, index);
    bool arrived = npc && npc_type(npc) == id && read_bool(f_active, npc);
    if (arrived) {
        bool no = false, yes = true;
        patchlib_field_set_value(f_home_x, npc, &x);
        patchlib_field_set_value(f_home_y, npc, &y);
        patchlib_field_set_value(f_homeless, npc, &no);
        patchlib_field_set_value(f_homeless_despawn, npc, &no);
        patchlib_field_set_value(f_net_update, npc, &yes);
        TEKLOG_INFO("城镇 NPC %d 入住 (%d, %d)", id, x, y);
    }
    patchlib_free(npc);
    patchlib_free(array);
    return arrived;
}

static bool nearby_scan_prefix(patch_handle_t world, void **args,
                                const patch_method_signature_t *sig, void *result) {
    (void)world;
    (void)args;
    (void)sig;
    (void)result;
    ++nearby_scan_depth;
    return false;
}

static void nearby_scan_postfix(patch_handle_t world, void **args, void *result,
                                const patch_method_signature_t *sig) {
    (void)world;
    (void)args;
    (void)result;
    (void)sig;
    if (nearby_scan_depth)
        --nearby_scan_depth;
}

static void arrival_postfix(patch_handle_t world, void **args, void *result,
                             const patch_method_signature_t *sig) {
    (void)world;
    (void)sig;
    /* 定期验房允许扩展居民独立入住；其他入口沿用原版的生成许可。 */
    if (!nearby_scan_depth && (!args || !args[2] || !*(bool *)args[2]))
        return;
    if (!arrival_ready || !result || *(int *)result != TOWN_HOUSE_NO_SPAWN ||
        !tefstd_vector_size(&towns) || read_int(f_net_mode, PATCH_NULL) != 0 ||
        !read_bool(f_day, PATCH_NULL) || read_bool(f_eclipse, PATCH_NULL))
        return;
    uint64_t in_menu = 0;
#if !defined(__ANDROID__)
    if (f_game_menu) {
        in_menu = read_bool(f_game_menu, PATCH_NULL);
    } else
#endif
    if (!patchlib_method_invoke_args(m_game_menu, PATCH_NULL, &in_menu, NULL)) {
        return;
    }
    if (in_menu)
        return;

    int score = read_int(f_room_score, PATCH_NULL);
    int x = read_int(f_best_x, PATCH_NULL), y = read_int(f_best_y, PATCH_NULL);
    tefstd_vector_t *npcs = terraria_npc_manager_get_npcs();
    for (size_t i = 0; i < tefstd_vector_size(npcs); ++i) {
        terraria_npc_handle_t *npc = *(terraria_npc_handle_t **)tefstd_vector_at(npcs, i);
        town_entry_t *entry = find_town(npc);
        if (!entry || !entry->config.can_move_in || npc->runtime_id < 0)
            continue;
        int id = npc->runtime_id;
        uint64_t exists = 1;
        void *any_args[] = {&id};
        if (!patchlib_method_invoke_args(m_any_npcs, PATCH_NULL, &exists, any_args) ||
            exists || !entry->config.can_move_in(npc))
            continue;
        if (move_into_room(id)) {
            *(int *)result = TOWN_SPAWN_SUCCESS;
            break;
        }
        patchlib_field_set_value(f_room_score, PATCH_NULL, &score);
        patchlib_field_set_value(f_best_x, PATCH_NULL, &x);
        patchlib_field_set_value(f_best_y, PATCH_NULL, &y);
    }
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
    chat_ready = hook(method(npc, "GetChat", 0), chat_prefix, NULL);
    f_npcs = field(main, "npc");
    f_home_x = field(npc, "homeTileX");
    f_home_y = field(npc, "homeTileY");
    f_homeless_despawn = field(npc, "homelessDespawn");
    f_net_update = field(npc, "netUpdate");
    f_net_mode = field(main, "netMode");
    f_day = field(main, "dayTime");
    f_eclipse = field(main, "eclipse");
    m_game_menu = method(main, "get_gameMenu", 0);
#if !defined(__ANDROID__)
    if (!m_game_menu)
        f_game_menu = field(main, "gameMenu");
#endif
    f_category = field(npc, "housingCategory");
    f_room_score = field(world, "hiScore");
    f_best_x = field(world, "bestX");
    f_best_y = field(world, "bestY");
    m_score_room = method(world, "ScoreRoom", 3);
    m_occupied = method(world, "IsRoomConsideredAlreadyOccupied", 3);
    m_any_npcs = method(npc, "AnyNPCs", 1);
    const char *room_args[] = {"npc1ByType", "npc2"};
    patch_handle_t room_rule = rooms ? keep(patchlib_type_get_method_by_param_names(
        rooms, "CanNPCsLiveWithEachOther", 2, room_args)) : PATCH_NULL;
#if defined(__ANDROID__)
    const bool menu_ready = m_game_menu != PATCH_NULL;
#else
    const bool menu_ready = m_game_menu || f_game_menu;
#endif
    arrival_ready = menu_ready && f_npcs && f_home_x && f_home_y && f_homeless_despawn && f_net_update &&
        f_net_mode && f_day && f_eclipse && f_category && f_room_score && f_best_x && f_best_y &&
        m_score_room && m_occupied && m_any_npcs &&
        hook(room_rule, room_compatibility_prefix, NULL) &&
        hook(method(world, "CheckForHousesNearAPlayer", 0), nearby_scan_prefix, nearby_scan_postfix) &&
        hook(method(world, "SpawnTownNPC", 3), NULL, arrival_postfix);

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
    shop_ready = stock_ready && f_talk && f_option_count && f_layout && f_icons && f_shop_icon &&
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
    chat_ready = chat_ready && f_npcs && m_local_player && m_mouse_world &&
        m_inventory_open && f_position && f_width && f_height &&
        hook(method(quick, "GetMouseNPC", 1), NULL, target_postfix);

    patch_handle_t mood = keep(patchlib_type_get_type("Terraria.GameContent", "ShopHelper"));
    f_price_adjustment = field(mood, "_currentPriceAdjustment");
    f_happiness = field(mood, "_currentHappiness");
    if (!f_price_adjustment || !f_happiness ||
        !hook(method(mood, "ProcessMood", 2), custom_mood_prefix, NULL) ||
        !hook(method(mood, "GetNearbyResidentNPCs", 3), NULL, nearby_mood_postfix)) {
        shop_ready = false;
        arrival_ready = false;
        chat_ready = false;
    }
#else
    m_talk = method(player, "get_talkNPC", 0);
    patch_handle_t interactions = keep(patchlib_type_get_type("Terraria.GameContent", "NPCInteractions"));
    patch_handle_t actions = interactions ? keep(patchlib_type_get_inner_type(interactions, "Actions")) : PATCH_NULL;
    patch_handle_t action = actions ? keep(patchlib_type_get_inner_type(actions, "OpenShop")) : PATCH_NULL;
    f_action_index = field(action, "_shopIndex");
    m_register_shop = method(interactions, "Shop", 3);
    shop_ready = stock_ready && m_talk && f_action_index && m_register_shop &&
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
#if !defined(__ANDROID__)
    desktop_shop_registered = false;
#endif
}

void npc_town_forget(terraria_npc_handle_t *npc) {
    for (size_t i = 0; i < tefstd_vector_size(&towns); ++i) {
        town_entry_t *entry = tefstd_vector_at(&towns, i);
        if (entry->npc == npc) {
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
    const town_entry_t entry = {.npc = npc, .config = *config};
    if (!tefstd_vector_push_back(&towns, &entry))
        return false;
    npc->spawn_weight = 0;
    return true;
}
