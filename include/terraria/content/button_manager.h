/*******************************************************************************
 * File: button_manager
 * Project: tefkernel
 * Created: 2026/11/03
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

#ifndef TEFKERNEL_BUTTON_MANAGER_H
#define TEFKERNEL_BUTTON_MANAGER_H

#include <stdbool.h>
#include <stddef.h>

#include "../../tef_api.h"

#if defined(__ANDROID__)
#ifdef __cplusplus
extern "C" {
#endif

/* Identity strings are copied. All calls must run on the game thread.
 * Each identity component follows the button id grammar (1..64 characters).
 * Existing consumers must rebuild against this descriptor and scoped API. */
typedef struct terraria_button_scope_t {
    const char *modloader_id;
    const char *mod_id;
} terraria_button_scope_t;

/* Decoded, tightly packed RGBA8, top row first, straight alpha.
 * Pixels are copied during registration; the caller retains its buffer. */
typedef struct terraria_button_image_t {
    const unsigned char *rgba;
    size_t size;
    int width;
    int height;
} terraria_button_image_t;
typedef struct terraria_button_desc_t {
    terraria_button_scope_t scope;
    const char *id;
    const char *name;
    const terraria_button_image_t *icon;
    bool show_label;
} terraria_button_desc_t;

DEFINE_FUNCTION(bool, terraria_button_manager_available, void)
DEFINE_FUNCTION(const char *, terraria_button_manager_error, void)
/* 已废弃：绑定存档位置由内核统一管理（工作目录），传入的目录会被忽略。
 * 保留该入口只为让既有加载器的接口探测不失败。 */
DEFINE_FUNCTION(void, terraria_button_manager_configure_storage,
                const char *directory)
DEFINE_FUNCTION(void, terraria_button_manager_install, void)
DEFINE_FUNCTION(void, terraria_button_manager_shutdown, void)
DEFINE_FUNCTION(bool, terraria_button_manager_register,
                const terraria_button_desc_t *desc)
DEFINE_FUNCTION(bool, terraria_button_manager_unregister, const terraria_button_scope_t *scope,
                const char *id)
DEFINE_FUNCTION(void, terraria_button_manager_unregister_owner,
                const terraria_button_scope_t *scope)
DEFINE_FUNCTION(bool, terraria_button_manager_down, const terraria_button_scope_t *scope,
                const char *id)
DEFINE_FUNCTION(bool, terraria_button_manager_pressed, const terraria_button_scope_t *scope,
                const char *id)
DEFINE_FUNCTION(bool, terraria_button_manager_released, const terraria_button_scope_t *scope,
                const char *id)
DEFINE_FUNCTION(bool, terraria_button_manager_set_enabled, const terraria_button_scope_t *scope,
                const char *id, bool value)
DEFINE_FUNCTION(bool, terraria_button_manager_set_visible, const terraria_button_scope_t *scope,
                const char *id, bool value)

#ifdef __cplusplus
}
#endif
#endif

#endif
