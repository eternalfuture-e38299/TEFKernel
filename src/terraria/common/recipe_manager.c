/*******************************************************************************
 * tefkernel - recipe_manager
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
 * Created: 2026/9/15
 *******************************************************************************/

#include "internal/terraria/recipe_manager.h"
#include "internal/log.h"

#include "patchlib/field.h"
#include "patchlib/il2cpp_api.h"
#include "patchlib/method.h"
#include "patchlib/property.h"
#include "patchlib/struct/array.h"
#include "patchlib/struct/list.h"
#include "terraria/content/item_manager.h"

static tefstd_vector_t g_recipe_callback;

static patch_handle_t set_ingredients =
        PATCH_NULL; // void SetIngredients(params int[] ingredients)

static patch_handle_t set_crafting_station =
        PATCH_NULL; // void SetCraftingStation(int tileType)

static patch_handle_t add_recipe = PATCH_NULL; // static void AddRecipe()

static patch_handle_t max_recipes_f = PATCH_NULL;
static patch_handle_t num_recipes_f = PATCH_NULL;

static patch_handle_t current_recipe_f = PATCH_NULL;
static patch_handle_t create_item_f = PATCH_NULL;

static patch_handle_t stack_f = PATCH_NULL;
static patch_handle_t set_defaults = PATCH_NULL;

static patch_handle_t is_a_material_f = PATCH_NULL;

static patch_handle_t recipe_f = PATCH_NULL;
static patch_handle_t available_recipe_f = PATCH_NULL;

static patch_handle_t recipe_cls = PATCH_NULL;
static patch_handle_t m_recipe_ctor = PATCH_NULL;

#if defined(__ANDROID__)
/* 手机端 Recipe.maxRecipes 是 const 3700，无法像桌面端那样抬高；FindRecipes
 * 的循环上限被编译成立即数，超过 3700 的配方原版永远扫不到。这里在原版扫描
 * 结束后补扫 [3700, numRecipes)，把满足条件的配方追加进 availableRecipe。 */
static patch_handle_t available_recipe_y_f = PATCH_NULL;
static patch_handle_t m_get_available_recipe = PATCH_NULL;
static patch_handle_t m_set_available_recipe = PATCH_NULL;
static patch_handle_t m_get_focus_recipe = PATCH_NULL;
static patch_handle_t m_get_local_player = PATCH_NULL;
static patch_handle_t m_get_in_guide_menu = PATCH_NULL;
static patch_handle_t m_collect_items = PATCH_NULL;
static patch_handle_t m_meets_tile = PATCH_NULL;
static patch_handle_t m_meets_env = PATCH_NULL;
static patch_handle_t m_enough_items = PATCH_NULL;
static patch_handle_t m_add_available = PATCH_NULL;
static patch_handle_t m_refocus = PATCH_NULL;

/* 向导「材料→可合成」模式：CollectGuideRecipes 的循环上限同样被编译成
 * const 3700，末尾的 Mod 配方（现在统一追加在原版配方之后）原版扫不到。
 * 在原版扫描结束后补扫 [3700, numRecipes) 并追加进 availableRecipe。 */
static patch_handle_t m_collect_guide = PATCH_NULL;
static patch_handle_t guide_item_f = PATCH_NULL;    /* Main.guideItem */
static patch_handle_t m_get_guide_item = PATCH_NULL;/* Main.guideItem（属性兜底） */
static patch_handle_t item_type_f = PATCH_NULL;     /* Item.type */
static patch_handle_t required_item_f = PATCH_NULL; /* Recipe.requiredItem */
static patch_handle_t num_available_f = PATCH_NULL; /* Main.numAvailableRecipes */
/* 手机端 Main.numAvailableRecipes 是静态属性（get/set 转发到
 * LocalUserGameState），没有同名字段；这里同时保留字段与属性两条路径。 */
static patch_handle_t m_get_num_available = PATCH_NULL;
static patch_handle_t m_set_num_available = PATCH_NULL;

/* 合成过滤器（点击工作台后的按台筛选，PE 独有）与变体刷新补扫。 */
static patch_handle_t required_tile_f = PATCH_NULL;    /* Recipe.requiredTile (int) */
static patch_handle_t need_water_f = PATCH_NULL;       /* Recipe.needWater (bool) */
static patch_handle_t need_honey_f = PATCH_NULL;       /* Recipe.needHoney (bool) */
static patch_handle_t need_lava_f = PATCH_NULL;        /* Recipe.needLava (bool) */
static patch_handle_t m_get_allowed_tiles = PATCH_NULL;/* Recipe.AllowedRequiredTileIdsForFilter */
static patch_handle_t m_refresh = PATCH_NULL;          /* Item.Refresh() */

static int g_vanilla_max_recipes = 3700;
static int g_old_focus_recipe = 0;
static int g_last_added_beyond = -1;
static bool g_scan_beyond_max = false;
static bool g_guide_scan_beyond_max = false;

static bool find_recipes_prefix(patch_handle_t this, void **args,
                                const patch_method_signature_t *sig_info,
                                void *result);
static void find_recipes_postfix(patch_handle_t this, void **args, void *result,
                                 const patch_method_signature_t *sig_info);

static bool collect_guide_prefix(patch_handle_t this, void **args,
                                 const patch_method_signature_t *sig_info,
                                 void *result);
static void collect_guide_postfix(patch_handle_t this, void **args,
                                  void *result,
                                  const patch_method_signature_t *sig_info);
#endif

static void ensure_recipe_capacity(void);

#if !defined(__ANDROID__)
static void resize_crafting_ui_recipe_y(int new_size);
static void resize_new_crafting_ui_lookup(int new_size);
#endif

static bool recipe_add_prefix(patch_handle_t this, void **args,
                              const patch_method_signature_t *sig_info,
                              void *result);

static bool g_recipe_callbacks_added = false;
static bool g_finalize_hook_active = false;

static bool add_mod_recipes_prefix(patch_handle_t this, void **args,
                                   const patch_method_signature_t *sig_info,
                                   void *result);

/* SetupRecipes 每次重建配方表时允许回调再写入一次（否则会重复追加）；
 * 同时避免 Mod 自己调用 CreateRequiredItemQuickLookups 时误触发回调。
 * 若收尾方法挂不上（g_finalize_hook_active=false），则退回旧行为在这里写入。 */
static bool setup_recipes_prefix(patch_handle_t this, void **args,
                                 const patch_method_signature_t *sig_info,
                                 void *result) {
    g_recipe_callbacks_added = false;
    if (!g_finalize_hook_active)
        return add_mod_recipes_prefix(this, args, sig_info, result);
    (void) this;
    (void) args;
    (void) sig_info;
    (void) result;
    return false;
}

/* 所有 Mod 配方都追加在**原版配方之后**再写入：
 *   SetupRecipes 末尾会先跑 CreateReverseWallRecipes / CreateReversePlatformRecipes，
 *   再进入 CreateRequiredItemQuickLookups / UpdateWhichItemsAreMaterials 等收尾。
 *   把回调挂到 CreateRequiredItemQuickLookups 上，等价于 tModLoader 的
 *   RecipeLoader.AddRecipes() 插入点：
 *     - 原版配方索引保持 0..N-1 不变，不会把原版尾部挤到 maxRecipes 之外；
 *     - 随后的 quickLookup / 材料标记 / 变体刷新会自动覆盖新配方。
 * 之前挂在 SetupRecipes 的 prefix 上，Mod 配方占据索引 0..C-1，把原版最后
 * 几条（如虚空保险库、部分肉后饰品）推到 3700 之后，手机端向导直接看不见。 */
static bool
add_mod_recipes_prefix(patch_handle_t this, void **args,
                       const patch_method_signature_t *sig_info,
                       void *result) {
    (void) this;
    (void) args;
    (void) sig_info;
    (void) result;
    if (g_recipe_callbacks_added)
        return false;
    g_recipe_callbacks_added = true;
    const int callback_count = (int) tefstd_vector_size(&g_recipe_callback);
    for (int i = 0; i < callback_count; ++i) {
        const terraria_recipe_manager_addrecipes_t callback =
                *(terraria_recipe_manager_addrecipes_t *) tefstd_vector_at(
                    &g_recipe_callback, i);
        if (callback)
            callback();
    }

    if (callback_count > 0)
        TEKLOG_INFO("recipe: %d Mod callback(s) applied after vanilla recipes",
                    callback_count);

    return false;
}

#if defined(__ANDROID__)
static bool invoke_bool_static(patch_handle_t method, void **args) {
    if (!patchlib_is_valid(method)) return false;
    bool out = false;
    patchlib_method_invoke_args(method, PATCH_NULL, &out, args);
    return out;
}

static patch_handle_t invoke_object_static(patch_handle_t method) {
    if (!patchlib_is_valid(method)) return PATCH_NULL;
    patch_handle_t out = PATCH_NULL;
    patchlib_method_invoke_args(method, PATCH_NULL, &out, NULL);
    return out;
}

/* Main.numAvailableRecipes：桌面端是静态字段，手机端是静态属性
 * （getter/setter 转发到 LocalUserGameState 实例）。两种都支持。 */
static int read_num_available_recipes(void) {
    int value = 0;
    if (patchlib_is_valid(num_available_f))
        patchlib_field_get_value(num_available_f, PATCH_NULL, &value);
    else if (patchlib_is_valid(m_get_num_available))
        patchlib_method_invoke_args(m_get_num_available, PATCH_NULL, &value,
                                    NULL);
    return value;
}

static bool num_available_recipes_available(void) {
    return patchlib_is_valid(num_available_f) ||
           (patchlib_is_valid(m_get_num_available) &&
            patchlib_is_valid(m_set_num_available));
}

static void write_num_available_recipes(int value) {
    if (patchlib_is_valid(num_available_f)) {
        patchlib_field_set_value(num_available_f, PATCH_NULL, &value);
        return;
    }
    if (patchlib_is_valid(m_set_num_available)) {
        int v = value;
        void *set_args[1] = {&v};
        patchlib_method_invoke_args(m_set_num_available, PATCH_NULL, NULL,
                                    set_args);
    }
}

/* 手机版点击工作台会设置 Recipe.AllowedRequiredTileIdsForFilter，之后合成
 * 列表只显示「以该工作台为合成台」的配方。原版 FindRecipes 在编译期循环里
 * 套了这道过滤，补扫必须照做，否则选台后 Mod 配方会无视筛选全部涌入。
 * 语义对齐 PC 版 NewCraftingUI.CraftStationRecipeFilter.Accepts：
 *   完全不需要台/液体 → 放行；requiredTile >= 0 → 必须在允许清单内；
 *   只需液体（无台） → 拒绝。允许清单为 null/空 = 未启用筛选，全放行。 */
static bool crafting_filter_allows(patch_handle_t recipe) {
    if (!patchlib_is_valid(m_get_allowed_tiles) ||
        !patchlib_is_valid(required_tile_f) || !patchlib_is_valid(recipe))
        return true;    /* 无法判定时不过滤，保持旧行为 */

    patch_handle_t list = invoke_object_static(m_get_allowed_tiles);
    if (!patchlib_is_valid(list))
        return true;

    bool allowed = true;
    patch_handle_t items = patchlib_list_get_array(list);
    patch_handle_t size_field = patchlib_type_get_field(
            il2cpp_object_get_class(list), "_size");
    int size = 0;
    if (patchlib_is_valid(size_field)) {
        patchlib_field_get_value(size_field, list, &size);
        patchlib_free(size_field);
    }
    if (!patchlib_is_valid(items) || size <= 0) {
        /* 清单为空：未启用筛选。 */
        if (patchlib_is_valid(items)) patchlib_free(items);
        patchlib_free(list);
        return true;
    }

    int tile = -1;
    patchlib_field_get_value(required_tile_f, recipe, &tile);
    if (tile < 0) {
        bool water = false, honey = false, lava = false;
        if (patchlib_is_valid(need_water_f))
            patchlib_field_get_value(need_water_f, recipe, &water);
        if (patchlib_is_valid(need_honey_f))
            patchlib_field_get_value(need_honey_f, recipe, &honey);
        if (patchlib_is_valid(need_lava_f))
            patchlib_field_get_value(need_lava_f, recipe, &lava);
        allowed = !water && !honey && !lava;
    } else {
        allowed = false;
        for (int i = 0; i < size; ++i) {
            int allowed_tile = 0;
            if (patchlib_array_at(items, (size_t) i, &allowed_tile) &&
                allowed_tile == tile) {
                allowed = true;
                break;
            }
        }
    }
    if (patchlib_is_valid(items)) patchlib_free(items);
    patchlib_free(list);
    return allowed;
}

/* 手机端 availableRecipe / availableRecipeY 长度都是 maxRecipes(3700)，
 * 超过 3700 个可选配方时要在原版扫描前先撑大，否则 AddToAvailableRecipes
 * 和后面的 UI 重排会越界。 */
static void grow_available_recipe_arrays(const int total) {
    patch_handle_t available = invoke_object_static(m_get_available_recipe);
    if (patchlib_is_valid(available) &&
        patchlib_array_length(available) < (size_t) total) {
        int zero = 0;
        patch_handle_t bigger =
                patchlib_array_resize(available, (size_t) total, &zero);
        if (patchlib_is_valid(bigger) &&
            patchlib_is_valid(m_set_available_recipe)) {
            void *set_args[1] = {&bigger};
            patchlib_method_invoke_args(m_set_available_recipe, PATCH_NULL,
                                        NULL, set_args);
        }
        if (patchlib_is_valid(available)) patchlib_free(available);
        available = bigger;
    }
    if (patchlib_is_valid(available)) patchlib_free(available);

    if (!patchlib_is_valid(available_recipe_y_f)) return;
    patch_handle_t y = PATCH_NULL;
    patchlib_field_get_value(available_recipe_y_f, PATCH_NULL, &y);
    if (patchlib_is_valid(y) && patchlib_array_length(y) < (size_t) total) {
        float zero = 0.0f;
        patch_handle_t bigger =
                patchlib_array_resize(y, (size_t) total, &zero);
        if (patchlib_is_valid(bigger))
            patchlib_field_set_value(available_recipe_y_f, PATCH_NULL, &bigger);
    }
    if (patchlib_is_valid(y)) patchlib_free(y);
}

static bool find_recipes_prefix(patch_handle_t this, void **args,
                                const patch_method_signature_t *sig_info,
                                void *result) {
    (void) this;
    (void) sig_info;
    (void) result;
    g_scan_beyond_max = false;

    const bool can_delay = (args && args[0]) ? *(bool *) args[0] : true;
    if (can_delay) return false;   /* 原版只是标记延迟，等它真正扫描时再补 */

    /* 向导「材料→可合成」模式走的是 CollectGuideRecipes，原版只扫前 3700 条；
     * 这里不能再把普通可合成配方追加进去，否则向导列表会混入无关配方。 */
    if (patchlib_is_valid(m_get_in_guide_menu)) {
        bool in_guide = false;
        patchlib_method_invoke_args(m_get_in_guide_menu, PATCH_NULL, &in_guide, NULL);
        if (in_guide) return false;
    }

    int total = 0;
    if (patchlib_is_valid(num_recipes_f))
        patchlib_field_get_value(num_recipes_f, PATCH_NULL, &total);
    if (total <= g_vanilla_max_recipes) {
        g_last_added_beyond = -1;
        return false;
    }

    grow_available_recipe_arrays(total);

    int focus = 0;
    if (patchlib_is_valid(m_get_focus_recipe))
        patchlib_method_invoke_args(m_get_focus_recipe, PATCH_NULL, &focus, NULL);

    int old_recipe = 0;
    patch_handle_t available = invoke_object_static(m_get_available_recipe);
    if (patchlib_is_valid(available)) {
        const size_t len = patchlib_array_length(available);
        if (len > 0) {
            size_t index = focus > 0 ? (size_t) focus : 0;
            if (index >= len) index = len - 1;
            patchlib_array_at(available, index, &old_recipe);
        }
        patchlib_free(available);
    }
    g_old_focus_recipe = old_recipe;
    g_scan_beyond_max = true;
    return false;
}

static void find_recipes_postfix(patch_handle_t this, void **args, void *result,
                                 const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    if (!g_scan_beyond_max) return;
    g_scan_beyond_max = false;

    int total = 0;
    if (patchlib_is_valid(num_recipes_f))
        patchlib_field_get_value(num_recipes_f, PATCH_NULL, &total);
    if (total <= g_vanilla_max_recipes) return;

    patch_handle_t player = invoke_object_static(m_get_local_player);
    if (!patchlib_is_valid(player)) return;

    void *player_args[1] = {&player};
    patchlib_method_invoke_args(m_collect_items, PATCH_NULL, NULL, player_args);

    patch_handle_t recipes = PATCH_NULL;
    patchlib_field_get_value(recipe_f, PATCH_NULL, &recipes);
    int added = 0;
    if (patchlib_is_valid(recipes)) {
        for (int i = g_vanilla_max_recipes; i < total; ++i) {
            patch_handle_t recipe = PATCH_NULL;
            if (!patchlib_array_at(recipes, (size_t) i, &recipe) ||
                !patchlib_is_valid(recipe))
                break;

            void *recipe_args[2] = {&player, &recipe};
            bool ok = crafting_filter_allows(recipe) &&
                      invoke_bool_static(m_meets_tile, recipe_args) &&
                      invoke_bool_static(m_meets_env, recipe_args);
            if (ok) {
                void *recipe_only[1] = {&recipe};
                ok = invoke_bool_static(m_enough_items, recipe_only);
            }
            if (ok) {
                int index = i;
                void *index_args[1] = {&index};
                patchlib_method_invoke_args(m_add_available, PATCH_NULL, NULL,
                                            index_args);
                added++;
            }
            patchlib_free(recipe);
        }
        patchlib_free(recipes);
    }

    if (added != g_last_added_beyond) {
        TEKLOG_INFO("recipe: >maxRecipes scan %d/%d available (max=%d, total=%d)",
                    added, total - g_vanilla_max_recipes, g_vanilla_max_recipes,
                    total);
        g_last_added_beyond = added;
    }

    int old_recipe = g_old_focus_recipe;
    void *refocus_args[1] = {&old_recipe};
    patchlib_method_invoke_args(m_refocus, PATCH_NULL, NULL, refocus_args);

    patchlib_free(player);
}

/* 手机版 UpdateItemVariants 的循环上限编译成 const maxRecipes(3700)，超出
 * 部分的 createItem / requiredItem 不会 Refresh，物品变体名不刷新。
 * 在原版遍历后补做 [maxRecipes, numRecipes)。 */
static void update_item_variants_postfix(patch_handle_t this, void **args,
                                         void *result,
                                         const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    if (!patchlib_is_valid(m_refresh) || !patchlib_is_valid(create_item_f) ||
        !patchlib_is_valid(required_item_f) || !patchlib_is_valid(recipe_f))
        return;
    int total = 0;
    if (patchlib_is_valid(num_recipes_f))
        patchlib_field_get_value(num_recipes_f, PATCH_NULL, &total);
    if (total <= g_vanilla_max_recipes)
        return;

    patch_handle_t recipes = PATCH_NULL;
    patchlib_field_get_value(recipe_f, PATCH_NULL, &recipes);
    if (!patchlib_is_valid(recipes))
        return;
    const size_t count = patchlib_array_length(recipes);
    for (size_t i = (size_t) g_vanilla_max_recipes;
         i < (size_t) total && i < count; ++i) {
        patch_handle_t recipe = PATCH_NULL;
        if (!patchlib_array_at(recipes, i, &recipe) ||
            !patchlib_is_valid(recipe))
            continue;
        patch_handle_t create_item = PATCH_NULL;
        patchlib_field_get_value(create_item_f, recipe, &create_item);
        if (patchlib_is_valid(create_item)) {
            patchlib_method_invoke_args(m_refresh, create_item, NULL, NULL);
            patchlib_free(create_item);
        }
        patch_handle_t required = PATCH_NULL;
        patchlib_field_get_value(required_item_f, recipe, &required);
        if (patchlib_is_valid(required)) {
            const size_t n = patchlib_array_length(required);
            for (size_t j = 0; j < n; ++j) {
                patch_handle_t item = PATCH_NULL;
                if (patchlib_array_at(required, j, &item) &&
                    patchlib_is_valid(item)) {
                    patchlib_method_invoke_args(m_refresh, item, NULL, NULL);
                    patchlib_free(item);
                }
            }
            patchlib_free(required);
        }
        patchlib_free(recipe);
    }
    patchlib_free(recipes);
}

/* 手机版 ClearAvailableRecipes 只清 [0, maxRecipes)。内核把 availableRecipe
 * 撑到 numRecipes 后尾部残留旧配方下标，聚焦/重排会读到脏数据；
 * 原版清空后把尾部一并清零。 */
static void clear_available_recipes_postfix(patch_handle_t this, void **args,
                                            void *result,
                                            const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    if (!patchlib_is_valid(m_get_available_recipe))
        return;
    patch_handle_t available = invoke_object_static(m_get_available_recipe);
    if (!patchlib_is_valid(available))
        return;
    const size_t len = patchlib_array_length(available);
    int zero = 0;
    for (size_t i = (size_t) g_vanilla_max_recipes; i < len; ++i)
        patchlib_array_set(available, i, &zero);
    patchlib_free(available);
}

/* CollectGuideRecipes 前置：把 availableRecipe / availableRecipeY 按总配方数
 * 撑大，避免补扫追加时越界。原版主体的 0..3699 扫描保持不动。 */
static bool collect_guide_prefix(patch_handle_t this, void **args,
                                 const patch_method_signature_t *sig_info,
                                 void *result) {
    (void) this;
    (void) args;
    (void) sig_info;
    (void) result;
    g_guide_scan_beyond_max = false;

    int total = 0;
    if (patchlib_is_valid(num_recipes_f))
        patchlib_field_get_value(num_recipes_f, PATCH_NULL, &total);
    if (total <= g_vanilla_max_recipes)
        return false;

    grow_available_recipe_arrays(total);
    g_guide_scan_beyond_max = true;
    return false;
}

/* CollectGuideRecipes 后置：补扫 [3700, numRecipes)，把「以向导物品为材料」
 * 的 Mod 配方追加到 availableRecipe。Mod 配方来自 Lua，只用具体物品 id，
 * 不会出现 RecipeGroup，因此直接比较 requiredItem[].type 即可。 */
static void collect_guide_postfix(patch_handle_t this, void **args,
                                  void *result,
                                  const patch_method_signature_t *sig_info) {
    (void) this;
    (void) args;
    (void) result;
    (void) sig_info;
    if (!g_guide_scan_beyond_max) return;
    g_guide_scan_beyond_max = false;

    if (!patchlib_is_valid(num_recipes_f) ||
        !patchlib_is_valid(item_type_f) ||
        !patchlib_is_valid(required_item_f))
        return;

    patch_handle_t guide_item = PATCH_NULL;
    if (patchlib_is_valid(guide_item_f))
        patchlib_field_get_value(guide_item_f, PATCH_NULL, &guide_item);
    else
        guide_item = invoke_object_static(m_get_guide_item);
    if (!patchlib_is_valid(guide_item)) return;
    int guide_type = 0;
    patchlib_field_get_value(item_type_f, guide_item, &guide_type);
    patchlib_free(guide_item);
    if (guide_type <= 0) return;

    int total = 0;
    patchlib_field_get_value(num_recipes_f, PATCH_NULL, &total);
    if (total <= g_vanilla_max_recipes) return;

    patch_handle_t available = invoke_object_static(m_get_available_recipe);
    if (!patchlib_is_valid(available)) return;
    const size_t available_len = patchlib_array_length(available);

    int num_available = read_num_available_recipes();

    patch_handle_t recipes = PATCH_NULL;
    patchlib_field_get_value(recipe_f, PATCH_NULL, &recipes);
    int added = 0;
    if (patchlib_is_valid(recipes)) {
        for (int i = g_vanilla_max_recipes; i < total; ++i) {
            patch_handle_t recipe = PATCH_NULL;
            if (!patchlib_array_at(recipes, (size_t) i, &recipe) ||
                !patchlib_is_valid(recipe))
                break;

            patch_handle_t required = PATCH_NULL;
            patchlib_field_get_value(required_item_f, recipe, &required);
            bool matched = false;
            if (patchlib_is_valid(required)) {
                const size_t req_len = patchlib_array_length(required);
                for (size_t j = 0; j < req_len; ++j) {
                    patch_handle_t mat = PATCH_NULL;
                    if (!patchlib_array_at(required, j, &mat) ||
                        !patchlib_is_valid(mat))
                        break;
                    int mat_type = 0;
                    patchlib_field_get_value(item_type_f, mat, &mat_type);
                    patchlib_free(mat);
                    if (mat_type == 0) break;
                    if (mat_type == guide_type) {
                        matched = true;
                        break;
                    }
                }
                patchlib_free(required);
            }
            patchlib_free(recipe);

            if (!matched) continue;
            if ((size_t) num_available >= available_len) break;
            int index = i;
            if (patchlib_array_set(available, (size_t) num_available, &index)) {
                ++num_available;
                ++added;
            }
        }
        patchlib_free(recipes);
    }

    if (added > 0)
        write_num_available_recipes(num_available);
    if (added > 0)
        TEKLOG_INFO("recipe: guide >maxRecipes appended %d (total=%d)",
                    added, total);
    patchlib_free(available);
}
#endif

void terraria_recipe_manager_init() {
    tefstd_vector_init(&g_recipe_callback,
                       sizeof(terraria_recipe_manager_addrecipes_t));

    recipe_cls = patchlib_type_get_type("Terraria", "Recipe");
    m_recipe_ctor =
            patchlib_type_get_method_by_param_count(recipe_cls, ".ctor", 0);
    patch_handle_t finalize_recipes =
            patchlib_type_get_method_by_param_count(
                    recipe_cls, "CreateRequiredItemQuickLookups", 0);

    set_ingredients =
            patchlib_type_get_method_by_param_count(recipe_cls, "SetIngredients", 1);
    set_crafting_station = patchlib_type_get_method_by_param_count(
        recipe_cls, "SetCraftingStation", 1);

    add_recipe =
            patchlib_type_get_method_by_param_count(recipe_cls, "AddRecipe", 0);
    if (patchlib_is_valid(add_recipe)) {
        patchlib_install_prepost_hook(add_recipe, recipe_add_prefix, NULL);
        TEKLOG_INFO("recipe: hooked Recipe.AddRecipe");
    }

    current_recipe_f = patchlib_type_get_field(recipe_cls, "currentRecipe");
    create_item_f = patchlib_type_get_field(recipe_cls, "createItem");

    max_recipes_f = patchlib_type_get_field(recipe_cls, "maxRecipes");
    num_recipes_f = patchlib_type_get_field(recipe_cls, "numRecipes");

    patch_handle_t item_class = patchlib_type_get_type("Terraria", "Item");
    patch_handle_t item_id_cls = patchlib_type_get_type("Terraria.ID", "ItemID");
    patch_handle_t item_id_sets_cls = patchlib_type_get_inner_type(item_id_cls, "Sets");
    is_a_material_f = patchlib_type_get_field(item_id_sets_cls, "IsAMaterial");

    stack_f = patchlib_type_get_field(item_class, "stack");
    set_defaults =
            patchlib_type_get_method_by_param_count(item_class, "SetDefaults", 2);

    if (patchlib_is_valid(finalize_recipes)) {
        patchlib_install_prepost_hook(finalize_recipes,
                                      add_mod_recipes_prefix, NULL);
        g_finalize_hook_active = true;
        TEKLOG_INFO("recipe: hooked Recipe.CreateRequiredItemQuickLookups");
    } else {
        /* 兜底：找不到收尾方法时退回旧行为（会挤占原版索引，但至少能写入） */
        TEKLOG_WARN("recipe: CreateRequiredItemQuickLookups not found, "
                    "fallback to SetupRecipes prefix");
    }

    patch_handle_t setup_recipes = patchlib_type_get_method_by_param_count(
            recipe_cls, "SetupRecipes", 0);
    if (patchlib_is_valid(setup_recipes))
        patchlib_install_prepost_hook(setup_recipes, setup_recipes_prefix,
                                      NULL);

    patch_handle_t main_cls = patchlib_type_get_type("Terraria", "Main");
    recipe_f = patchlib_type_get_field(main_cls, "recipe");
#if __ANDROID__
    available_recipe_f = patchlib_type_get_property(main_cls, "availableRecipe");
#else
    available_recipe_f = patchlib_type_get_field(main_cls, "availableRecipe");
#endif

#if defined(__ANDROID__)
    available_recipe_y_f = patchlib_type_get_field(main_cls, "availableRecipeY");
    if (patchlib_is_valid(available_recipe_f)) {
        m_get_available_recipe =
                patchlib_property_get_get_method(available_recipe_f);
        m_set_available_recipe =
                patchlib_property_get_set_method(available_recipe_f);
    }
    patch_handle_t focus_prop =
            patchlib_type_get_property(main_cls, "focusRecipe");
    if (patchlib_is_valid(focus_prop)) {
        m_get_focus_recipe = patchlib_property_get_get_method(focus_prop);
        patchlib_free(focus_prop);
    }
    patch_handle_t local_player_prop =
            patchlib_type_get_property(main_cls, "LocalPlayer");
    if (patchlib_is_valid(local_player_prop)) {
        m_get_local_player =
                patchlib_property_get_get_method(local_player_prop);
        patchlib_free(local_player_prop);
    }
    patch_handle_t guide_prop =
            patchlib_type_get_property(main_cls, "InGuideCraftMenu");
    if (patchlib_is_valid(guide_prop)) {
        m_get_in_guide_menu = patchlib_property_get_get_method(guide_prop);
        patchlib_free(guide_prop);
    }

    m_collect_items = patchlib_type_get_method(recipe_cls,
                                               "CollectItemsToCraftWithFrom");
    m_meets_tile = patchlib_type_get_method(recipe_cls,
                                            "PlayerMeetsTileRequirements");
    m_meets_env = patchlib_type_get_method(recipe_cls,
                                           "PlayerMeetsEnvironmentConditions");
    {
        const char *names[1] = {"recipe"};
        m_enough_items = patchlib_type_get_method_by_param_names(
                recipe_cls, "CollectedEnoughItemsToCraft", 1, names);
    }
    if (!patchlib_is_valid(m_enough_items))
        m_enough_items = patchlib_type_get_method_by_param_count(
                recipe_cls, "CollectedEnoughItemsToCraft", 1);
    m_add_available = patchlib_type_get_method(recipe_cls,
                                               "AddToAvailableRecipes");
    m_refocus = patchlib_type_get_method(recipe_cls, "TryRefocusingRecipe");

    int vanilla_max = 0;
    patch_handle_t max_field = patchlib_type_get_field(recipe_cls, "maxRecipes");
    if (patchlib_is_valid(max_field)) {
        patchlib_field_get_value(max_field, PATCH_NULL, &vanilla_max);
        patchlib_free(max_field);
    }
    g_vanilla_max_recipes = vanilla_max > 0 ? vanilla_max : 3700;

    patch_handle_t find_recipes = patchlib_type_get_method_by_param_count(
            recipe_cls, "FindRecipes", 1);
    if (patchlib_is_valid(find_recipes) && patchlib_is_valid(m_get_available_recipe) &&
        patchlib_is_valid(m_get_local_player) && patchlib_is_valid(m_collect_items) &&
        patchlib_is_valid(m_meets_tile) && patchlib_is_valid(m_meets_env) &&
        patchlib_is_valid(m_enough_items) && patchlib_is_valid(m_add_available) &&
        patchlib_is_valid(m_refocus)) {
        patchlib_install_prepost_hook(find_recipes, find_recipes_prefix,
                                      find_recipes_postfix);
        TEKLOG_INFO("recipe: hooked Recipe.FindRecipes (mobile maxRecipes=%d)",
                    g_vanilla_max_recipes);
    } else {
        TEKLOG_WARN("recipe: mobile >maxRecipes fix unavailable (max=%d)",
                    g_vanilla_max_recipes);
    }

    /* 向导补扫：字段与方法解析失败时只跳过补扫，不影响原版行为。 */
    guide_item_f = patchlib_type_get_field(main_cls, "guideItem");
    if (!patchlib_is_valid(guide_item_f)) {
        patch_handle_t guide_item_prop =
                patchlib_type_get_property(main_cls, "guideItem");
        if (patchlib_is_valid(guide_item_prop)) {
            m_get_guide_item =
                    patchlib_property_get_get_method(guide_item_prop);
            patchlib_free(guide_item_prop);
        }
    }
    num_available_f = patchlib_type_get_field(main_cls, "numAvailableRecipes");
    if (!patchlib_is_valid(num_available_f)) {
        patch_handle_t num_available_prop =
                patchlib_type_get_property(main_cls, "numAvailableRecipes");
        if (patchlib_is_valid(num_available_prop)) {
            m_get_num_available =
                    patchlib_property_get_get_method(num_available_prop);
            m_set_num_available =
                    patchlib_property_get_set_method(num_available_prop);
            patchlib_free(num_available_prop);
        }
    }
    item_type_f = patchlib_type_get_field(item_class, "type");
    required_item_f = patchlib_type_get_field(recipe_cls, "requiredItem");
    m_collect_guide = patchlib_type_get_method_by_param_count(
            recipe_cls, "CollectGuideRecipes", 0);
    if (patchlib_is_valid(m_collect_guide) &&
        patchlib_is_valid(m_get_available_recipe) &&
        (patchlib_is_valid(guide_item_f) || patchlib_is_valid(m_get_guide_item)) &&
        patchlib_is_valid(item_type_f) &&
        patchlib_is_valid(required_item_f) &&
        num_available_recipes_available()) {
        patchlib_install_prepost_hook(m_collect_guide, collect_guide_prefix,
                                      collect_guide_postfix);
        TEKLOG_INFO("recipe: hooked Recipe.CollectGuideRecipes");
    } else {
        TEKLOG_WARN("recipe: mobile guide >maxRecipes scan unavailable");
    }

    /* 合成过滤器与变体刷新补扫（解析失败只跳过对应功能，不影响原版）。 */
    required_tile_f = patchlib_type_get_field(recipe_cls, "requiredTile");
    need_water_f = patchlib_type_get_field(recipe_cls, "needWater");
    need_honey_f = patchlib_type_get_field(recipe_cls, "needHoney");
    need_lava_f = patchlib_type_get_field(recipe_cls, "needLava");
    {
        patch_handle_t allowed_prop = patchlib_type_get_property(
                recipe_cls, "AllowedRequiredTileIdsForFilter");
        if (patchlib_is_valid(allowed_prop)) {
            m_get_allowed_tiles =
                    patchlib_property_get_get_method(allowed_prop);
            patchlib_free(allowed_prop);
        }
    }
    m_refresh = patchlib_type_get_method_by_param_count(item_class, "Refresh", 0);
    {
        patch_handle_t update_variants = patchlib_type_get_method_by_param_count(
                recipe_cls, "UpdateItemVariants", 0);
        if (patchlib_is_valid(update_variants) &&
            patchlib_is_valid(m_refresh) &&
            patchlib_is_valid(create_item_f) &&
            patchlib_is_valid(required_item_f) &&
            patchlib_is_valid(recipe_f)) {
            patchlib_install_prepost_hook(update_variants, NULL,
                                          update_item_variants_postfix);
            TEKLOG_INFO("recipe: hooked Recipe.UpdateItemVariants");
        } else {
            TEKLOG_WARN("recipe: mobile UpdateItemVariants 补扫不可用");
        }
    }
    {
        patch_handle_t clear_avail = patchlib_type_get_method_by_param_count(
                recipe_cls, "ClearAvailableRecipes", 0);
        if (patchlib_is_valid(clear_avail) &&
            patchlib_is_valid(m_get_available_recipe)) {
            patchlib_install_prepost_hook(clear_avail, NULL,
                                          clear_available_recipes_postfix);
            TEKLOG_INFO("recipe: hooked Recipe.ClearAvailableRecipes");
        }
    }
#endif

    patchlib_free(main_cls);
    patchlib_free(item_class);
    patchlib_free(item_id_cls);
    patchlib_free(item_id_sets_cls);
}

patch_handle_t terraria_recipe_manager_get_current_recipe() {
    patch_handle_t r = PATCH_NULL;
    patchlib_field_get_value(current_recipe_f, NULL, &r);
    return r;
}

void terraria_recipe_set_result(int item_id, int stack) {
    patch_handle_t current_recipe = terraria_recipe_manager_get_current_recipe();
    patch_handle_t create_item = PATCH_NULL;
    patchlib_field_get_value(create_item_f, current_recipe, &create_item);

#if __ANDROID__
    ((void (*)(void *, int, void *)) patchlib_method_get_pointer(set_defaults))(
        create_item, item_id, NULL);
#else
    void *args[2] = {&item_id, NULL};
    patchlib_method_invoke_args(set_defaults, create_item, NULL, args);
#endif

    patchlib_field_set_value(stack_f, create_item, &stack);

    patchlib_free(current_recipe);
    patchlib_free(create_item);
}

void terraria_recipe_set_material(const int *materials, const int count) {
    patch_handle_t current_recipe = terraria_recipe_manager_get_current_recipe();
    patch_handle_t int_type = patchlib_get_basic_type(PATCH_INT32);

    const int array_size = count * 2;
    patch_handle_t ingredients =
            patchlib_array_create(array_size, int_type);

    patchlib_array_copy_from_c(ingredients, materials, array_size);

    patch_handle_t is_a_material = PATCH_NULL;
    patchlib_field_get_value(is_a_material_f, NULL, &is_a_material);


    /* 遍历材料，设置 isAMaterial 属性 */
    for (int i = 0; i < count; i++) {
        const int item_id = materials[i * 2];

        static bool material = true;
        patchlib_array_set(is_a_material, item_id, &material);
    }

#if __ANDROID__
    ((void (*)(void *, void *)) patchlib_method_get_pointer(set_ingredients))(
        current_recipe, ingredients);
#else
    void *args[1] = {&ingredients};
    patchlib_method_invoke_args(set_ingredients, current_recipe, NULL, args);
#endif

    patchlib_free(int_type);
    patchlib_free(ingredients);
    patchlib_free(current_recipe);
    patchlib_free(is_a_material);
}


void terraria_recipe_set_station(int tile_id) {
    patch_handle_t current_recipe = terraria_recipe_manager_get_current_recipe();

#if __ANDROID__
    ((void (*)(void *, int)) patchlib_method_get_pointer(set_crafting_station))(
        current_recipe, tile_id);
#else
    void *args[1] = {&tile_id};
    patchlib_method_invoke_args(set_crafting_station, current_recipe, NULL, args);
#endif

    patchlib_free(current_recipe);
}

/* 确保 Main.recipe / Main.availableRecipe 还有空位。
 * 所有 AddRecipe 调用（原版、内核、其他扩展）都会经过这个检查。
 * 桌面端同时抬高 Recipe.maxRecipes；手机端 maxRecipes 是 const 3700，
 * 改不了，数组先撑大避免越界，超出部分由 FindRecipes 的补扫逻辑进菜单。 */
static void ensure_recipe_capacity(void) {
    int num_recipes = 0;
    patchlib_field_get_value(num_recipes_f, PATCH_NULL, &num_recipes);

    patch_handle_t recipe_array = PATCH_NULL;
    patchlib_field_get_value(recipe_f, PATCH_NULL, &recipe_array);
    if (!patchlib_is_valid(recipe_array)) return;

    const int max_recipes = (int) patchlib_array_length(recipe_array);
    if (max_recipes <= 0) return;

#if !defined(__ANDROID__)
    /* 别的扩展可能把 Main.recipe 加长了却没动 Recipe.maxRecipes；
     * 这里同步一次，避免原版/UI 仍按旧上限遍历。 */
    if (patchlib_is_valid(max_recipes_f)) {
        int configured = 0;
        patchlib_field_get_value(max_recipes_f, PATCH_NULL, &configured);
        if (configured < max_recipes) {
            int synced = max_recipes;
            patchlib_field_set_value(max_recipes_f, PATCH_NULL, &synced);
            resize_crafting_ui_recipe_y(synced);
            resize_new_crafting_ui_lookup(synced);
            TEKLOG_INFO("recipe: maxRecipes %d -> %d（同步数组长度）", configured,
                        synced);
        }
    }
#endif

    if (num_recipes < max_recipes) return;

    int resize_recipes = max_recipes + 4096;

    /* 手机端 availableRecipe / availableRecipeY 交给 FindRecipes 前缀按需扩容，
     * 这里只扩 Main.recipe；桌面端没有 FindRecipes，必须在这里一起扩。 */
    patch_handle_t available_recipe_array = PATCH_NULL;
#if !defined(__ANDROID__)
    patchlib_field_get_value(available_recipe_f, PATCH_NULL, &available_recipe_array);
#endif

    patch_handle_t new_recipe_obj = PATCH_NULL;
    if (patchlib_is_valid(m_recipe_ctor))
        patchlib_constructor_invoke(m_recipe_ctor, &new_recipe_obj, NULL);
    if (!patchlib_is_valid(new_recipe_obj))
        new_recipe_obj = patchlib_type_new_instance(recipe_cls);
    static int zero = 0;

    if (!patchlib_is_valid(new_recipe_obj)) {
        TEKLOG_ERROR("recipe: 无法创建 Recipe 模板，放弃扩容（保持 %d）",
                     max_recipes);
        if (patchlib_is_valid(available_recipe_array))
            patchlib_free(available_recipe_array);
        return;
    }

    /* ⚠️ 两个平台的 dvalue 语义不一样：
     *   Android: dvalue 指向「值内存」（引用类型就是 &handle）
     *   桌面端 : 引用类型要直接传 GCHandle 本身（&handle 会被当成对象地址，
     *            分配出野对象，随后 GC/SIGSEGV）
     * 之前桌面端传 &new_recipe_obj，所以配方一超过 3700 就崩。 */
#if defined(__ANDROID__)
    void *recipe_fill = &new_recipe_obj;
#else
    void *recipe_fill = (void *) new_recipe_obj;
#endif

    patch_handle_t new_recipe_array =
            patchlib_array_resize(recipe_array, resize_recipes, recipe_fill);
    patch_handle_t new_available_recipe_array = patchlib_is_valid(available_recipe_array)
            ? patchlib_array_resize(available_recipe_array, resize_recipes, &zero)
            : PATCH_NULL;

    patchlib_free(new_recipe_obj);

    patchlib_field_set_value(recipe_f, PATCH_NULL, &new_recipe_array);

#if defined(__ANDROID__)
    if (patchlib_is_valid(new_available_recipe_array))
        ((void (*)(void *)) patchlib_method_get_pointer(
                patchlib_property_get_set_method(available_recipe_f)))(
                new_available_recipe_array);
#else
    patchlib_field_set_value(max_recipes_f, PATCH_NULL, &resize_recipes);
    resize_crafting_ui_recipe_y(resize_recipes);
    resize_new_crafting_ui_lookup(resize_recipes);
    if (patchlib_is_valid(new_available_recipe_array))
        patchlib_field_set_value(available_recipe_f, PATCH_NULL,
                                 &new_available_recipe_array);

    if (patchlib_is_valid(available_recipe_array))
        patchlib_free(available_recipe_array);
    if (patchlib_is_valid(new_recipe_array))
        patchlib_free(new_recipe_array);
    if (patchlib_is_valid(new_available_recipe_array))
        patchlib_free(new_available_recipe_array);
#endif

    TEKLOG_INFO("recipe: 扩容到 %d（原 %d，已有 %d）", resize_recipes,
                max_recipes, num_recipes);
}

#if !defined(__ANDROID__)
/* 桌面端 CraftingUI.availableRecipeY 是 new float[Recipe.maxRecipes]。
 * maxRecipes 抬高后必须同步扩容，否则 DrawRecipesList 循环到新上限时
 * 在 i=3700 越界；DrawInventory 每帧抛异常，被 Main.ignoreErrors 吞掉，
 * 表现为背包 / 箱子 / 合成界面全部不显示。 */
static void resize_crafting_ui_recipe_y(const int new_size) {
    static patch_handle_t field = PATCH_NULL;
    if (field == PATCH_NULL) {
        patch_handle_t cls = patchlib_type_get_type("Terraria.UI", "CraftingUI");
        if (patchlib_is_valid(cls)) {
            field = patchlib_type_get_field(cls, "availableRecipeY");
            patchlib_free(cls);
        }
    }
    if (!patchlib_is_valid(field)) return;

    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(field, PATCH_NULL, &arr);
    if (!patchlib_is_valid(arr)) return;

    const size_t len = patchlib_array_length(arr);
    if (len < (size_t) new_size) {
        patch_handle_t bigger =
                patchlib_array_resize(arr, (size_t) new_size, NULL);
        if (patchlib_is_valid(bigger)) {
            for (size_t i = len; i < (size_t) new_size; ++i) {
                float y = 65.0f * (float) i;
                patchlib_array_set(bigger, i, &y);
            }
            patchlib_field_set_value(field, PATCH_NULL, &bigger);
            TEKLOG_INFO("recipe: CraftingUI.availableRecipeY %zu -> %d", len,
                        new_size);
            patchlib_free(bigger);
        } else {
            TEKLOG_ERROR("recipe: CraftingUI.availableRecipeY resize failed");
        }
    }
    patchlib_free(arr);
}

/* 桌面端「高级合成网格」NewCraftingUI 里还有一份按配方下标索引的表：
 *     private RecipeEntry[] _recipeListLookup;   // Array.Resize(.., Recipe.maxRecipes)
 * 它只在 ResetRecipes()（打开面板 / 切过滤器 / RefreshGrid）时按当时的
 * maxRecipes 重建，而 UpdateContents() 每帧用
 *     int num = Main.availableRecipe[i];  ...  _recipeListLookup[num]
 * 去索引（num 是配方下标，不是可选项下标）。运行期新增配方把上限抬高后，
 * 若网格已经打开过，这张表还停在旧长度，索引 [旧上限, numRecipes) 会
 * IndexOutOfRange，异常被 Main.ignoreErrors 吞掉，表现为合成网格空白/缺项。
 * 新槽保持 null，与 ResetRecipes() 里的 Array.Clear 等价。 */
static void resize_new_crafting_ui_lookup(const int new_size) {
    static patch_handle_t instance_f = PATCH_NULL;
    static patch_handle_t lookup_f = PATCH_NULL;
    static bool resolved = false;

    if (!resolved) {
        resolved = true;
        patch_handle_t cls =
                patchlib_type_get_type("Terraria.GameContent.UI", "NewCraftingUI");
        if (patchlib_is_valid(cls)) {
            instance_f = patchlib_type_get_field(cls, "_instance");
            lookup_f = patchlib_type_get_field(cls, "_recipeListLookup");
            patchlib_free(cls);
        }
    }
    if (!patchlib_is_valid(instance_f) || !patchlib_is_valid(lookup_f)) return;

    /* 面板从未打开过时 _instance 还是 null；等它第一次 Open 时
     * ResetRecipes() 会按新的 maxRecipes 建表，这里不用管。 */
    patch_handle_t instance = PATCH_NULL;
    patchlib_field_get_value(instance_f, PATCH_NULL, &instance);
    if (!patchlib_is_valid(instance)) return;

    patch_handle_t arr = PATCH_NULL;
    patchlib_field_get_value(lookup_f, instance, &arr);
    if (patchlib_is_valid(arr)) {
        const size_t len = patchlib_array_length(arr);
        if (len < (size_t) new_size) {
            patch_handle_t bigger =
                    patchlib_array_resize(arr, (size_t) new_size, NULL);
            if (patchlib_is_valid(bigger)) {
                patchlib_field_set_value(lookup_f, instance, &bigger);
                TEKLOG_DEBUG("recipe: NewCraftingUI._recipeListLookup %zu -> %d",
                             len, new_size);
                patchlib_free(bigger);
            } else {
                TEKLOG_ERROR(
                    "recipe: NewCraftingUI._recipeListLookup resize failed");
            }
        }
        patchlib_free(arr);
    }
    patchlib_free(instance);
}
#endif

/* Recipe.AddRecipe() 前置：原版追加时同样保证容量 */
static bool recipe_add_prefix(patch_handle_t this, void **args,
                              const patch_method_signature_t *sig_info,
                              void *result) {
    (void) this;
    (void) args;
    (void) sig_info;
    (void) result;
    ensure_recipe_capacity();
    return false;
}

void terraria_recipe_add() {
    /* 兜底：直接走 invoke 时也保证容量（如果 hook 没被触发） */
    ensure_recipe_capacity();
#if __ANDROID__
    ((void (*)()) patchlib_method_get_pointer(add_recipe))();
#else
    patchlib_method_invoke_args(add_recipe, NULL, NULL, NULL);
#endif
}

void terraria_recipe_manager_register_callback(
    const terraria_recipe_manager_addrecipes_t callback) {
    tefstd_vector_push_back(&g_recipe_callback, &callback);
}

bool terraria_recipe_manager_unregister_callback(
    const terraria_recipe_manager_addrecipes_t callback) {
    if (!callback)
        return false;
    const size_t n = tefstd_vector_size(&g_recipe_callback);
    for (size_t i = 0; i < n; ++i) {
        terraria_recipe_manager_addrecipes_t *p =
            tefstd_vector_at(&g_recipe_callback, i);
        if (p && *p == callback)
            return tefstd_vector_erase(&g_recipe_callback, i, NULL);
    }
    return false;
}
