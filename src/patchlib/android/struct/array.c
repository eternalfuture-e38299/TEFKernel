/*******************************************************************************
 * tefkernel - array
 * Copyright (C) 2025 eternalfuture-e38299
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
 * Created: 2025/12/27
 * Modified: 2026/08/04 - Removed element size limit to support structs
 *******************************************************************************/
#include "patchlib/struct/array.h"

#include <stdint.h>
#include <string.h>
#include "internal/log.h"
#include "../../il2cpp_api.h"

// 移除最大元素大小限制，支持任意大小的结构体
// #define MAX_ELEMENT_SIZE sizeof(void*)  // 已移除

// ReSharper disable once CppUseInternalLinkage
typedef struct il2cpp_array_t {
    // ReSharper disable once CppDeclaratorNeverUsed
    void *m_class;
    // ReSharper disable once CppDeclaratorNeverUsed
    void *m_monitor;
    // ReSharper disable once CppDeclaratorNeverUsed
    void *m_bounds;
    // ReSharper disable once CppDeclaratorNeverUsed
    uint32_t m_length;
    // T *m_values;
} il2cpp_array_t;

typedef struct il2cpp_array_bound_t {
    uint32_t length;
    int32_t lower_bound;
} il2cpp_array_bound_t;


// 获取数组数据起始位置
#define ARRAY_DATA_START(array) ((char*)(array) + sizeof(il2cpp_array_t))

// 获取数组元素大小（通过字节长度和长度计算）
static size_t get_array_element_size(patch_handle_t array) {
    const uint32_t byte_length = il2cpp_array_get_byte_length(array);
    const uint32_t length = il2cpp_array_length(array);

    if (length == 0) {
        return 0;
    }

    const size_t element_size = byte_length / length;

    // 调试日志：输出元素大小
    TEKLOG_DEBUG("Array element size: %zu bytes (length=%u, byte_length=%u)",
                 element_size, length, byte_length);

    return element_size;
}

// 检查元素大小是否合法（移除最大限制）
static bool is_element_size_valid(size_t element_size) {
    if (element_size == 0) {
        TEKLOG_ERROR("Invalid element size: 0");
        return false;
    }
    // 只检查是否过大（防止溢出）
    if (element_size > 1024 * 1024) { // 1MB 上限保护
        TEKLOG_ERROR("Element size too large: %zu bytes (max: 1MB)", element_size);
        return false;
    }
    return true;
}

size_t patchlib_array_element_size(patch_handle_t array) {
    if (!patchlib_is_valid(array))
        return 0;
    return get_array_element_size(array);
}

bool patchlib_array_at(patch_handle_t array, const size_t index, void* out_value) {
    if (!patchlib_is_valid(array)) {
        TEKLOG_ERROR("Invalid array handle");
        return false;
    }

    if (out_value == NULL) {
        TEKLOG_ERROR("Output value pointer is NULL");
        return false;
    }

    const uint32_t length = il2cpp_array_length(array);
    if (index >= length) {
        TEKLOG_ERROR("Index %zu out of bounds (length=%u)", index, length);
        return false;
    }

    const size_t element_size = get_array_element_size(array);
    if (!is_element_size_valid(element_size)) {
        return false;
    }

    const char* data_start = ARRAY_DATA_START(array);
    const char* element_ptr = data_start + (index * element_size);

    memcpy(out_value, element_ptr, element_size);
    return true;
}

bool patchlib_array_set(patch_handle_t array, const size_t index, void* new_value) {
    if (!patchlib_is_valid(array)) {
        TEKLOG_ERROR("Invalid array handle");
        return false;
    }

    if (!new_value) {
        TEKLOG_ERROR("New value pointer is NULL");
        return false;
    }

    const uint32_t length = il2cpp_array_length(array);
    if (index >= length) {
        TEKLOG_ERROR("Index %zu out of bounds (length=%u)", index, length);
        return false;
    }

    const size_t element_size = get_array_element_size(array);
    if (!is_element_size_valid(element_size)) {
        return false;
    }

    char* data_start = ARRAY_DATA_START(array);
    char* element_ptr = data_start + (index * element_size);

    memcpy(element_ptr, new_value, element_size);

    TEKLOG_DEBUG("Set array[%zu]: element_size=%zu", index, element_size);

    return true;
}

bool patchlib_array_fill(patch_handle_t array, void* value) {
    if (!patchlib_is_valid(array)) {
        TEKLOG_ERROR("Invalid array handle");
        return false;
    }

    if (!value) {
        TEKLOG_ERROR("Value pointer is NULL");
        return false;
    }

    const uint32_t length = il2cpp_array_length(array);
    const size_t element_size = get_array_element_size(array);

    if (!is_element_size_valid(element_size)) {
        return false;
    }

    char* data_start = ARRAY_DATA_START(array);

    // 优化：根据元素大小选择最优的填充方式
    if (element_size == sizeof(uint8_t)) {
        const uint8_t byte_value = *(uint8_t*)value;
        memset(data_start, byte_value, length);
    } else if (element_size == sizeof(uint64_t) && *(uint64_t*)value == 0 || element_size == sizeof(uint32_t) && *(uint32_t*)value == 0) {
        memset(data_start, 0, length * element_size);
    } else {
        for (size_t i = 0; i < length; ++i) {
            char* element_ptr = data_start + i * element_size;
            memcpy(element_ptr, value, element_size);
        }
    }

    return true;
}

bool patchlib_array_copy_from_c(patch_handle_t dest, const void* src, const size_t count) {
    if (!patchlib_is_valid(dest)) {
        TEKLOG_ERROR("Invalid destination array handle");
        return false;
    }

    if (!src) {
        TEKLOG_ERROR("Source C array is NULL");
        return false;
    }

    const uint32_t dest_len = il2cpp_array_length(dest);
    if (count > dest_len) {
        TEKLOG_ERROR("Count %zu exceeds destination length %u", count, dest_len);
        return false;
    }

    const size_t element_size = get_array_element_size(dest);
    if (!is_element_size_valid(element_size)) {
        return false;
    }

    char* dest_data = ARRAY_DATA_START(dest);
    memcpy(dest_data, src, count * element_size);

    TEKLOG_DEBUG("Copied %zu elements (size=%zu) to array", count, element_size);

    return true;
}

bool patchlib_array_copy_to_c(void* dest, patch_handle_t src, const size_t count) {
    if (!dest) {
        TEKLOG_ERROR("Destination C array is NULL");
        return false;
    }

    if (!patchlib_is_valid(src)) {
        TEKLOG_ERROR("Invalid source array handle");
        return false;
    }

    const uint32_t src_len = il2cpp_array_length(src);
    if (count > src_len) {
        TEKLOG_ERROR("Count %zu exceeds source length %u", count, src_len);
        return false;
    }

    const size_t element_size = get_array_element_size(src);
    if (!is_element_size_valid(element_size)) {
        return false;
    }

    const char* src_data = ARRAY_DATA_START(src);
    memcpy(dest, src_data, count * element_size);

    TEKLOG_DEBUG("Copied %zu elements (size=%zu) from array", count, element_size);

    return true;
}

bool patchlib_array_copy(patch_handle_t dest, patch_handle_t src, const size_t count) {
    // 参数验证
    if (!patchlib_is_valid(dest)) {
        TEKLOG_ERROR("Invalid destination array handle");
        return false;
    }

    if (!patchlib_is_valid(src)) {
        TEKLOG_ERROR("Invalid source array handle");
        return false;
    }

    if (count == 0) {
        TEKLOG_DEBUG("Copy count is 0, skipping");
        return true;  // 空操作
    }

    // 获取数组长度
    const uint32_t dest_len = il2cpp_array_length(dest);
    const uint32_t src_len = il2cpp_array_length(src);

    // 边界检查
    if (count > dest_len) {
        TEKLOG_ERROR("Count %zu exceeds destination array length %u", count, dest_len);
        return false;
    }

    if (count > src_len) {
        TEKLOG_ERROR("Count %zu exceeds source array length %u", count, src_len);
        return false;
    }

    // 获取元素大小
    const size_t dest_element_size = get_array_element_size(dest);
    const size_t src_element_size = get_array_element_size(src);

    if (!is_element_size_valid(dest_element_size) || !is_element_size_valid(src_element_size)) {
        return false;
    }

    // 检查元素大小是否一致
    if (dest_element_size != src_element_size) {
        TEKLOG_ERROR("Element size mismatch: dest=%zu, src=%zu",
                     dest_element_size, src_element_size);
        return false;
    }

    // 计算数据指针
    char* dest_data = ARRAY_DATA_START(dest);
    const char* src_data = ARRAY_DATA_START(src);

    // 复制数据
    const size_t total_bytes = count * dest_element_size;
    memcpy(dest_data, src_data, total_bytes);

    TEKLOG_DEBUG("Copied %zu elements (size=%zu, total=%zu bytes) from src to dest",
                 count, dest_element_size, total_bytes);

    return true;
}

patch_handle_t patchlib_array_resize(patch_handle_t src, const size_t nsize, void* dvalue) {
    if (!src) {
        TEKLOG_ERROR("Source array handle is NULL");
        return NULL;
    }

    // 获取数组长度
    uint32_t osize = 0;
    osize = il2cpp_array_length(src);

    // 获取数组类
    patch_handle_t array_class = ((il2cpp_array_t*)src)->m_class;
    if (!array_class) {
        TEKLOG_ERROR("Failed to get array class");
        return NULL;
    }

    // 获取元素大小
    int element_size = il2cpp_array_element_size(array_class);
    if (element_size <= 0 || element_size > 1024 * 1024) {
        TEKLOG_ERROR("Invalid element size: %d", element_size);
        return NULL;
    }

    // ⭐ 关键修复：对于引用类型，验证数组秩
    // 如果是二维数组，元素类型也是数组（引用类型）
    // 这应该是正常的，只需要复制引用
    // 创建新数组
    patch_handle_t narray = il2cpp_array_new_specific(array_class, nsize);
    if (!narray) {
        TEKLOG_ERROR("Failed to create new array");
        return NULL;
    }


    if (dvalue)
        patchlib_array_fill(narray, dvalue);

    // 复制数据（只复制引用，不深层复制）
    if (osize > 0) {
        size_t copy_bytes = (size_t)osize * element_size;
        char* dest_data = (char*)narray + sizeof(il2cpp_array_t);
        const char* src_data = (char*)src + sizeof(il2cpp_array_t);

        // 对于引用类型，memcpy 复制引用是正确的
        // 但需要确保不会访问无效内存
        memcpy(dest_data, src_data, copy_bytes);
    }

    TEKLOG_DEBUG("resize_array: ✅ Array resized from %u to %zu (element_size=%d)",
                osize, nsize, element_size);

    return narray;
}

/* Android IL2CPP 的数组元数据布局随 Unity 版本变化。
 * 当前实现仅适用于二维数组，三维及以上数组不适用。 */
patch_handle_t patchlib_array_resize_dimension(patch_handle_t src,
                                                const size_t dimension,
                                                const size_t nsize,
                                                void* dvalue) {
    if (!src || nsize == 0)
        return NULL;

    il2cpp_array_t *old_array = (il2cpp_array_t *)src;
    if (!old_array->m_bounds || dimension > 1)
        return NULL;

    il2cpp_array_bound_t *old_bounds =
            (il2cpp_array_bound_t *)old_array->m_bounds;
    const size_t old_rows = old_bounds[0].length;
    const size_t columns = old_bounds[1].length;
    if (dimension == 0 && nsize <= old_rows)
        return src;
    if (dimension == 1 && nsize <= columns)
        return src;

    const size_t new_rows = dimension == 0 ? nsize : old_rows;
    const size_t new_columns = dimension == 1 ? nsize : columns;
    if (new_rows > SIZE_MAX / new_columns)
        return NULL;

    patch_handle_t result = il2cpp_array_new_specific(
            old_array->m_class, new_rows * new_columns);
    if (!result)
        return NULL;

    il2cpp_array_t *new_array = (il2cpp_array_t *)result;
    if (!new_array->m_bounds) {
        TEKLOG_ERROR("resize multidimensional array: missing bounds");
        return NULL;
    }
    il2cpp_array_bound_t *new_bounds =
            (il2cpp_array_bound_t *)new_array->m_bounds;
    new_bounds[0].length = (uint32_t)new_rows;
    new_bounds[1].length = (uint32_t)new_columns;
    new_bounds[0].lower_bound = old_bounds[0].lower_bound;
    new_bounds[1].lower_bound = old_bounds[1].lower_bound;
    new_array->m_length = (uint32_t)(new_rows * new_columns);

    const size_t element_size = get_array_element_size(src);
    if (element_size == 0)
        return result;
    if (dimension == 0) {
        const size_t old_bytes = old_rows * columns * element_size;
        memcpy(ARRAY_DATA_START(result), ARRAY_DATA_START(src), old_bytes);
        if (dvalue) {
            const size_t first = old_rows * new_columns;
            const size_t count = (new_rows - old_rows) * new_columns;
            for (size_t i = 0; i < count; ++i)
                memcpy(ARRAY_DATA_START(result) +
                           (first + i) * element_size,
                       dvalue, element_size);
        }
    } else {
        for (size_t row = 0; row < old_rows; ++row) {
            memcpy(ARRAY_DATA_START(result) + row * new_columns * element_size,
                   ARRAY_DATA_START(src) + row * columns * element_size,
                   columns * element_size);
            if (dvalue) {
                for (size_t col = columns; col < new_columns; ++col)
                    memcpy(ARRAY_DATA_START(result) +
                               (row * new_columns + col) * element_size,
                           dvalue, element_size);
            }
        }
    }
    return result;
}
