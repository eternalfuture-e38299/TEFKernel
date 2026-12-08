/*******************************************************************************
 * tefkernel - array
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
 * Created: 2026/1/10
 *******************************************************************************/

#include "patchlib/struct/array.h"

#include <stdint.h>
#include <stdlib.h>

#include "internal/log.h"
#include <string.h>
#include "../../il2cpp_api.h"

size_t patchlib_array_element_size(patch_handle_t array) {
    if (!patchlib_is_valid(array))
        return 0;
    /* 桌面端：数组对象的类就是其元素类型对应的数组类 */
    const int size = il2cpp_array_element_size(il2cpp_object_get_class(array));
    return size > 0 ? (size_t) size : 0;
}

bool patchlib_array_at(patch_handle_t array, const size_t index, void *out_value) {
    TEKLOG_DEBUG("patchlib_array_at called: array=%p, index=%zu, out_value=%p",
                 array, index, out_value);

    if (!patchlib_is_valid(array)) {
        TEKLOG_ERROR("Invalid array handle");
        return false;
    }

    const bool result = il2cpp_array_at(array, index, out_value);
    if (!result) {
        // 非 blittable 元素（Nullable<T> / 含引用字段的结构体）无法按值封送，
        // 这是预期跳过，不是错误，避免每个元素刷一条 ERROR。
        TEKLOG_DEBUG("Skipped array element at index %zu (unsupported element type)", index);
    }
    return result;
}

bool patchlib_array_set(patch_handle_t array, const size_t index, void *new_value) {
    TEKLOG_DEBUG("patchlib_array_set called: array=%p, index=%zu, new_value=%p",
                 array, index, new_value);

    if (!patchlib_is_valid(array)) {
        TEKLOG_ERROR("Invalid array handle");
        return false;
    }

    return il2cpp_array_set(array, index, new_value);
}

bool patchlib_array_fill(patch_handle_t array, void *value) {
    TEKLOG_DEBUG("patchlib_array_fill called: array=%p, value=%p",
                 array, value);

    if (!patchlib_is_valid(array)) {
        TEKLOG_ERROR("Invalid array handle");
        return false;
    }

    il2cpp_array_fill(array, value);

    TEKLOG_DEBUG("Array filled successfully");
    return true;
}

bool patchlib_array_copy_from_c(patch_handle_t dest, const void *src, const size_t count) {
    TEKLOG_DEBUG("patchlib_array_copy_from_c called: dest=%p, src=%p, count=%zu", dest, src, count);

    if (!patchlib_is_valid(dest)) {
        TEKLOG_ERROR("Invalid destination array handle");
        return false;
    }

    if (!src) {
        TEKLOG_ERROR("Source C array is NULL");
        return false;
    }

    il2cpp_array_copy_from_c(dest, src, count);

    return true;
}

bool patchlib_array_copy_to_c(void *dest, patch_handle_t src, const size_t count) {
    TEKLOG_DEBUG("patchlib_array_copy_to_c called: dest=%p, src=%p, count=%zu", dest, src, count);

    if (!dest) {
        TEKLOG_ERROR("Destination C array is NULL");
        return false;
    }

    if (!patchlib_is_valid(src)) {
        TEKLOG_ERROR("Invalid source array handle");
        return false;
    }

    il2cpp_array_copy_to_c(dest, src, count);

    return true;
}

bool patchlib_array_copy(patch_handle_t dest, patch_handle_t src, const size_t count) {
    TEKLOG_DEBUG("patchlib_array_copy called: dest=%p, src=%p, count=%zu", dest, src, count);

    if (!patchlib_is_valid(dest)) {
        TEKLOG_ERROR("Invalid destination array handle");
        return false;
    }

    if (!patchlib_is_valid(src)) {
        TEKLOG_ERROR("Invalid source array handle");
        return false;
    }

    // 直接调用 il2cpp_array_copy，由 C# 端处理所有逻辑
    // 包括类型检查、自动适应、引用类型处理等
    return il2cpp_array_copy(dest, src, count);
}

patch_handle_t patchlib_array_resize(patch_handle_t src, const size_t nsize, void* dvalue) {
    return il2cpp_array_resize(src, (int)nsize, dvalue);
}

patch_handle_t patchlib_array_resize_dimension(patch_handle_t src,
                                                const size_t dimension,
                                                const size_t nsize,
                                                void* dvalue) {
    /* 三维及以上数组目前没有专门的测试覆盖。 */
    if (!il2cpp_array_resize_dimension)
        return NULL;
    return il2cpp_array_resize_dimension(src, (int)dimension, (int)nsize, dvalue);
}
