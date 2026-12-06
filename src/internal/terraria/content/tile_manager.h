/*******************************************************************************
 * tefkernel - tile_manager (internal)
 ******************************************************************************/
#ifndef TEFKERNEL_INTERNAL_TILE_MANAGER_H
#define TEFKERNEL_INTERNAL_TILE_MANAGER_H

#include "tefstd/vector.h"
#include "terraria/content/tile_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

extern tefstd_vector_t g_terraria_tile_registry;

void terraria_tile_manager_init(void);
void terraria_tile_manager_destroy(void);
void terraria_tile_manager_assign_ids(void);
void terraria_tile_manager_resize(void);
void terraria_tile_manager_init_textures(void);
void terraria_tile_manager_init_static(void);
void terraria_tile_manager_post_setup_content(void);

/**
 * @brief 原版图格数 + 已注册自定义图格数（当前运行时的上限）
 */
int terraria_tile_id_get_total_count(void);

/**
 * @brief 当前所有按图格 ID 定长的表已经扩到的长度
 *
 * 正常等于 terraria_tile_id_get_total_count()；读档时可以按世界文件里
 * 记录的图格数量临时扩大（Mod 缺失时避免 LoadWorldTiles 越界）。
 */
int terraria_tile_id_get_capacity(void);

/**
 * @brief 把图格相关表扩容到至少 capacity（只增不减，读档前调用）
 */
void terraria_tile_manager_resize_to(int capacity);

/**
 * @brief 读取世界坐标处单个图格（跨 PC/PE）。
 * @param out_type      图格类型（0 = 空气）
 * @param out_active    是否激活
 * @param out_frame_x   帧 X（可为 NULL）
 * @param out_frame_y   帧 Y（可为 NULL）
 * @return 坐标有效时返回 true
 */
bool terraria_tile_manager_read_cell_state(int x, int y, unsigned short *out_type,
                                           bool *out_active, short *out_frame_x,
                                           short *out_frame_y, unsigned short *out_header);
bool terraria_tile_manager_restore_cell(int x, int y, unsigned short type,
                                        short frame_x, short frame_y, unsigned short header);
bool terraria_tile_manager_read_cell(int x, int y, unsigned short *out_type,
                                     bool *out_active, short *out_frame_x,
                                     short *out_frame_y);

/**
 * @brief 改写世界坐标处单个图格（跨 PC/PE）。type=0 会清成空气。
 *
 * 读档占位用：缺失 Mod 的容器图格需要就地换成原版箱子。
 */
bool terraria_tile_manager_write_cell(int x, int y, unsigned short type,
                                      short frame_x, short frame_y);

/**
 * @brief 取图格定义尺寸（多格结构宽高，含 object_style 预设）。
 */
void terraria_tile_manager_get_size(const terraria_tile_handle_t *tile,
                                    int *out_width, int *out_height);

#ifdef __cplusplus
}
#endif

#endif
