/*******************************************************************************
 * File: buff_manager
 * Project: tefkernel
 * Created: 2026/10/29
 * Author: eternalfuture-e38299
 * Github: https://github.com/eternalfuture-e38299
 *
 * MIT License
 *
 * Copyright (c) 2026 eternalfuture-e38299
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *******************************************************************************/

/*******************************************************************************
 * tefkernel - buff_manager
 *
 * 自定义 Buff：注册 / ID 分配 / 贴图 / 名称与说明 / 每帧回调。
 * 结构与 item_manager、projectile_manager 同构，便于维护。
 *
 * 设计要点：
 *   · ID：base = BuffID.Count（原版数量），runtime_id = base + 注册表下标；
 *     注册表按 (loader, mod, name) 排序后分配，保证客户端/服务端一致。
 *   · 原生接管：自定义 ID 会写进 Player.buffType / buffTime，由原版
 *     AddBuff/UpdateBuffs 和原生 Buff 栏负责计时、绘制、悬停与联机。
 *     启动时内核会扩容 BuffID.Count（PC）/ BuffID.Sets.* / TextureAssets.Buff /
 *     Lang 缓存 / Main.* / Player.buffImmune 等按 buff id 索引的表。
 *   · 显示：PE 的 GUIBuffs.Draw 把 >= BuffID.Count 的 buffType 过滤/清零，
 *     这段常量用 buff_pe_patch 内存补丁扩到自定义总数；内核不再手绘。
 *   · 回调：apply 在挂上时调用；update 每帧调用，第三个参数是
 *     player.buffType[] 的槽位下标。
 *   · 存档：Main.buffNoSave[runtime_id] 设为 true，原版不按 runtime_id 存；
 *     内核的 plr.tef 伴生存档仍按 (loader/mod/name) 存读，卸载 Mod 不残留。
 *******************************************************************************/
#ifndef TEFFKERNEL_TERRARIA_BUFF_MANAGER_H
#define TEFFKERNEL_TERRARIA_BUFF_MANAGER_H

#include "../../tef_api.h"
#include "../../patchlib/type.h"
#include "../../tefstd/vector.h"
#include "../entity.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct terraria_buff_handle_t terraria_buff_handle_t;

typedef struct terraria_buff_ops_t {
    /**
     * @brief 最早初始化（注册回调等前置操作），仅执行一次
     */
    void (*early_init)(terraria_buff_handle_t *current);

    /**
     * @brief 静态初始化（ID 分配完成后调用）
     */
    void (*init_static)(terraria_buff_handle_t *current);

    /**
     * @brief Buff 被成功挂到玩家身上时调用（Aura/一次性生效用）
     * @param source 施加者（Player 句柄）；环境、存档恢复和网络应用为 PATCH_NULL
     * @warning player / source / 句柄由内核管理，不要持有
     */
    void (*apply)(terraria_buff_handle_t *current, patch_handle_t player, int time,
                  patch_handle_t source);

    /**
     * @brief 每帧回调：玩家身上该 Buff 仍激活时调用。
     *
     * 原版 Buff 的效果是写死在 Player.UpdateBuffs 里的，自定义 Buff 想要
     * 实际效果（加属性、扣血、召唤弹幕等）必须在这里实现。
     *
     * @param current     当前buff句柄
     * @param player      玩家实例
     * @param buff_index  player.buffType[] 的槽位下标
     * @warning instance 由 hook 管理器释放，不要持有
     */
    void (*update)(terraria_buff_handle_t *current, patch_handle_t player, int buff_index);

    /**
     * @brief 获取图标纹理实例（Asset<Texture2D>），为 NULL 时用占位图
     */
    patch_handle_t (*get_texture)(terraria_buff_handle_t *current);
} terraria_buff_ops_t;

typedef struct terraria_buff_handle_t {
    union {
        terraria_entity_handle_t base;
        // 代码兼容
        struct {
            const char *parent_modloader_id;
            const char *parent_id;
            const char *internal_name;
            int runtime_id;
        };
    };

    /* 显示/行为标志（对应 Main 上的同名静态表） */
    bool debuff;                       //<< 减益：图标红框、优先被顶掉
    bool no_time_display;              //<< 不显示剩余时间
    bool pvp;                          //<< PvP 专属：非 PvP 目标不生效
    bool light_pet;                    //<< 光源宠物（同类互斥）
    bool vanity_pet;                   //<< 观赏宠物（同类互斥）

    patch_handle_t texture;            //<< 图标 Texture2D（内核持有，不写进 TextureAssets.Buff）
    void *texture_pin;                 //<< Android: il2cpp GCHandle，防止图标被 GC 回收

    terraria_buff_ops_t buff_ops;

    bool has_desc; //<< 是否存在介绍

    /* 以下字段为新增能力，追加在末尾以保持既有字段偏移不变 */
    bool persist_on_death;             //<< 死亡保留（对应 Main.persistentBuff）
    int priority;                      //<< 同类顶替优先级，大者留下，默认 0
    const char *group;                 //<< 同类分组；NULL/空 = 不参与互斥
} terraria_buff_handle_t;

/**
 * @brief 注册 Buff
 * @warning 需在 Main.Initialize 之前调用（否则分配不到有效 runtime_id）
 */
DEFINE_FUNCTION(bool, terraria_buff_manager_register_buff,
                terraria_buff_handle_t* buff_handle)

/**
 * @brief 通过运行时 ID 注销
 */
DEFINE_FUNCTION(bool, terraria_buff_manager_unregister_buff_by_id, int runtime_id)

/**
 * @brief 通过句柄指针注销（支持尚未分配 runtime_id 的 Buff）
 */
DEFINE_FUNCTION(bool, terraria_buff_manager_unregister_buff, terraria_buff_handle_t* buff_handle)

/**
 * @brief 取自定义 Buff 句柄（越界/未注册返回 NULL）
 */
DEFINE_FUNCTION(terraria_buff_handle_t*, terraria_buff_manager_get_buff, int runtime_id)

/**
 * @brief 取全部自定义 Buff（tefstd_vector_t<terraria_buff_handle_t*>）
 */
DEFINE_FUNCTION(tefstd_vector_t*, terraria_buff_manager_get_buffs)

/**
 * @brief 按 loader/mod/name 查找
 */
DEFINE_FUNCTION(terraria_buff_handle_t*, terraria_buff_manager_find_buff,
                const char* loader, const char* mod, const char* name)

/**
 * @brief 原版 BuffID.Count（自定义 runtime_id 从这里开始）
 */
DEFINE_FUNCTION(int, terraria_buff_id_get_count)

/**
 * @brief 清除某玩家身上的全部自定义减益（护士治疗等场景）
 */
/**
 * @brief 语言切换后刷新自定义 Buff 的显示名 / 说明
 * @param buff_handle 自定义 Buff（为 NULL 时刷新全部已注册 Buff）
 * @note 加载器在语言回调里调用；早期内核没有这个符号，模块拿到 NULL 指针会直接跳 0 崩溃。
 */
DEFINE_FUNCTION(void, terraria_buff_manager_refresh_display_text, terraria_buff_handle_t* buff_handle)

DEFINE_FUNCTION(void, terraria_buff_manager_clear_debuffs, patch_handle_t player)


typedef void (*terraria_buff_active_visitor_t)(void *user, terraria_buff_handle_t *buff,
                                               int time);

/**
 * @brief 遍历某玩家身上激活的自定义 Buff（用于伴生存档）
 * @param player  玩家实例
 * @param visitor 回调：user / buff 句柄 / 剩余帧数
 */
DEFINE_FUNCTION(void, terraria_buff_manager_visit_active, patch_handle_t player,
                terraria_buff_active_visitor_t visitor, void *user)

/**
 * @brief 给玩家挂上自定义 Buff（写入 buffType / buffTime，由原版计时）
 * @param time 帧数（60 = 1 秒）；已存在时取较长者
 * @return 剩余帧数，失败返回 -1
 * @note 等价于 add_ex(..., source = PATCH_NULL)
 */
DEFINE_FUNCTION(int, terraria_buff_manager_add, terraria_buff_handle_t* buff_handle,
                patch_handle_t player, int time)

/**
 * @brief 给玩家挂上自定义 Buff，并记录施加者
 * @param buff_handle 自定义 Buff
 * @param player      目标玩家
 * @param time        帧数（60 = 1 秒）；已存在时取较长者
 * @param source      施加者 Player 句柄；环境/系统传 PATCH_NULL
 * @return 剩余帧数；失败（免疫、同类优先级不足、列表满、非 PvP 远端目标）返回 -1
 *
 * 行为对齐原版 Player.AddBuff：
 *   · 目标 buffImmune[id] 为 true 时不生效；
 *   · 客机对远端玩家：pvp = true 的 Buff 走消息 55 转发，其余拒绝本地写入；
 *   · 服务端写入后广播消息 50；
 *   · group 相同（非空）的自定义 Buff 按 priority 互斥，高优先级留下；
 *   · light_pet / vanity_pet 与原版一样同类互斥。
 */
DEFINE_FUNCTION(int, terraria_buff_manager_add_ex, terraria_buff_handle_t* buff_handle,
                patch_handle_t player, int time, patch_handle_t source)

/**
 * @brief 玩家身上该 Buff 的剩余帧数（未挂上返回 0）
 */
DEFINE_FUNCTION(int, terraria_buff_manager_time, terraria_buff_handle_t* buff_handle,
                patch_handle_t player)

/**
 * @brief 立刻移除
 */
DEFINE_FUNCTION(void, terraria_buff_manager_remove, terraria_buff_handle_t* buff_handle,
                patch_handle_t player)

#ifdef __cplusplus
}
#endif

#endif /* TEFFKERNEL_TERRARIA_BUFF_MANAGER_H */
