/*******************************************************************************
 * tefkernel - tef_world_save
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
 * Created: 2026/10/28
 *******************************************************************************/

#ifndef TEFKERNEL_TEF_WORLD_SAVE_H
#define TEFKERNEL_TEF_WORLD_SAVE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 安装 SaveChests / LoadChests 钩子（幂等） */
void tef_world_save_init(void);

/**
 * 当前世界存档基路径（形如 ".../World.wld"，不含 .tef 后缀）。
 *
 * 调用方负责 free()；未加载世界或取不到路径时返回 NULL。
 */
char *tef_world_save_base_path(void);
bool tef_world_save_current_revision(uint32_t *revision);

#ifdef __cplusplus
}
#endif


#endif //TEFKERNEL_TEF_WORLD_SAVE_H
