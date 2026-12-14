// /*******************************************************************************
//  * tefloader - Array.cs
//  * Copyright (C) 2026 eternalfuture-e38299
//  *
//  * This program is free software: you can redistribute it and/or modify
//  * it under the terms of the GNU Affero General Public License as published by
//  * the Free Software Foundation, either version 3 of the License, or
//  * (at your option) any later version.
//  *
//  * This program is distributed in the hope that it will be useful,
//  * but WITHOUT ANY WARRANTY; without even the implied warranty of
//  * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
//  * GNU Affero General Public License for more details.
//  *
//  * You should have received a copy of the GNU Affero General Public License
//  * along with this program. If not, see <https://www.gnu.org/licenses/>.
//  *
//  * Author: eternalfuture-e38299
//  * GitHub: https://github.com/eternalfuture-e38299
//  * Created: $[InvalidReference]
//  *******************************************************************************/

using System.Reflection;
using System.Runtime.InteropServices;

namespace tefloader.Il2CppApi;

public static class Array
{
    // 判断值类型是否能直接按内存布局封送。
    // Nullable<T>、含引用字段的结构体、开放泛型都无法 Marshal.SizeOf/StructureToPtr。
    // IL2CPP 的 bool 数组元素是 1 字节，但 Marshal 默认按 4 字节 Win32 BOOL
    // 读写：写 false 时会把后面的栈垃圾一起读成 true，读元素时又会写穿
    // 调用方 1 字节的 C bool。这里统一按 1 字节处理。
    private static bool IsNativeBool(Type type) => type == typeof(bool);

    private static int NativeElementSize(Type type) =>
        IsNativeBool(type) ? 1 : Marshal.SizeOf(type);

    private static unsafe object ReadNativeValue(IntPtr ptr, Type type)
    {
        if (IsNativeBool(type))
            return *(byte*)ptr != 0;
        return Marshal.PtrToStructure(ptr, type);
    }

    private static unsafe void WriteNativeValue(object? value, IntPtr ptr, Type type)
    {
        if (IsNativeBool(type))
        {
            *(byte*)ptr = value is true ? (byte)1 : (byte)0;
            return;
        }
        Marshal.StructureToPtr(value!, ptr, false);
    }

    private static bool IsBlittable(Type type)
    {
        if (!type.IsValueType || type.IsGenericType || type.ContainsGenericParameters)
            return false;

        if (type.IsPrimitive || type.IsEnum || type.IsPointer ||
            type == typeof(IntPtr) || type == typeof(UIntPtr))
            return true;

        // 结构体内只要包含引用字段（如 BannerEffect 里的 LinearCurve），
        // Marshal.StructureToPtr 就会抛 E_INVALIDARG，必须逐字段判断。
        foreach (var field in type.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic))
        {
            if (!IsBlittable(field.FieldType))
                return false;
        }

        return true;
    }

    // ==================== 基础 API ====================

    // 模拟 il2cpp_array_new - 创建新数组（保持不变）
    public static IntPtr il2cpp_array_new(IntPtr elementTypeInfo, int length)
    {
        if (elementTypeInfo == IntPtr.Zero || length <= 0)
            return IntPtr.Zero;

        try
        {
            var typeHandle = GCHandle.FromIntPtr(elementTypeInfo);
            var elementType = (Type)typeHandle.Target;

            // 创建托管数组
            var managedArray = System.Array.CreateInstance(elementType, length);

            var arrayHandle = GCHandle.Alloc(managedArray);
            return GCHandle.ToIntPtr(arrayHandle);
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to create array: {ex.Message}");
            return IntPtr.Zero;
        }
    }

    // 模拟 il2cpp_array_element_size - 获取元素大小
    // 桌面端调用方可能传入数组对象句柄，也可能按 il2cpp 原生语义传入数组类句柄，
    // 两种都要支持。
    public static int il2cpp_array_element_size(IntPtr arrayPtr)
    {
        if (arrayPtr == IntPtr.Zero)
            return 0;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(arrayPtr);
            var target = arrayHandle.Target;

            Type? elementType = target switch
            {
                System.Array array => array.GetType().GetElementType(),
                Type type when type.IsArray => type.GetElementType(),
                Type type => type,
                _ => null
            };

            if (elementType == null)
                return 0;

            // 引用类型数组在 C 侧按 GCHandle 指针存储
            if (!elementType.IsValueType)
                return IntPtr.Size;

            // Nullable<T> 等无法直接封送的值类型返回 0，调用方会跳过元素复制
            return IsBlittable(elementType) ? NativeElementSize(elementType) : 0;
        }
        catch
        {
            return 0;
        }
    }

    // 模拟 il2cpp_array_length - 获取数组总长度（保持不变）
    public static int il2cpp_array_length(IntPtr arrayPtr)
    {
        if (arrayPtr == IntPtr.Zero)
            return 0;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(arrayPtr);
            var array = (System.Array)arrayHandle.Target;

            return array.Length;
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to get array length: {ex.Message}");
            return 0;
        }
    }

    // il2cpp_array_resize - 扩容数组：创建新数组并复制旧数据，返回新数组句柄（失败返回 IntPtr.Zero）
    public static IntPtr il2cpp_array_resize(IntPtr arrayPtr, int newSize, IntPtr dvalue)
    {
        if (arrayPtr == IntPtr.Zero || newSize <= 0)
            return IntPtr.Zero;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(arrayPtr);
            var array = (System.Array)arrayHandle.Target;

            if (array == null)
                return IntPtr.Zero;

            // 如果新大小小于等于旧大小，直接返回原数组
            if (newSize <= array.Length)
                return arrayPtr;

            var elementType = array.GetType().GetElementType();
            if (elementType == null)
                return IntPtr.Zero;

            // 保持原有维度（多维数组）
            System.Array newArray;
            if (array.Rank > 1)
            {
                var lengths = new int[array.Rank];
                var totalLength = 1;
                for (var i = 0; i < array.Rank; i++)
                {
                    lengths[i] = array.GetLength(i);
                    totalLength *= lengths[i];
                }

                if (totalLength < newSize)
                {
                    lengths[array.Rank - 1] += newSize - totalLength;
                    newArray = System.Array.CreateInstance(elementType, lengths);
                }
                else
                {
                    newArray = System.Array.CreateInstance(elementType, lengths);
                }
            }
            else
            {
                // 一维数组
                newArray = System.Array.CreateInstance(elementType, newSize);
            }

            // 复制旧数据（只复制现有元素）
            var copyCount = Math.Min(array.Length, newArray.Length);
            System.Array.Copy(array, 0, newArray, 0, copyCount);

            // ⭐ 如果提供了默认值，初始化新增的元素
            if (dvalue != IntPtr.Zero)
            {
                var isValueType = elementType.IsValueType;

                if (isValueType)
                {
                    var defaultValue = ReadNativeValue(dvalue, elementType);
                    for (var i = copyCount; i < newArray.Length; i++)
                        if (newArray.Rank > 1)
                        {
                            var indices = GetMultiDimensionalIndices(newArray, i);
                            newArray.SetValue(defaultValue, indices);
                        }
                        else
                        {
                            newArray.SetValue(defaultValue, i);
                        }

                    Logger.Debug(
                        $"il2cpp_array_resize: Initialized {newArray.Length - copyCount} new elements with default value");
                }
                else
                {
                    object? defaultValue = null;
                    if (dvalue != IntPtr.Zero)
                        try
                        {
                            var handle = GCHandle.FromIntPtr(dvalue);
                            defaultValue = handle.Target;
                        }
                        catch
                        {
                            defaultValue = Utils.PtrToObject(dvalue);
                        }

                    for (var i = copyCount; i < newArray.Length; i++)
                        if (newArray.Rank > 1)
                        {
                            var indices = GetMultiDimensionalIndices(newArray, i);
                            newArray.SetValue(defaultValue, indices);
                        }
                        else
                        {
                            newArray.SetValue(defaultValue, i);
                        }

                    Logger.Debug(
                        $"il2cpp_array_resize: Initialized {newArray.Length - copyCount} new elements with reference default");
                }
            }
            // ⭐ 如果 dvalue == IntPtr.Zero，新增元素已经是默认值（由 CreateInstance 初始化）
            // 不需要额外操作

            // 分配新数组的 GCHandle
            var newHandle = GCHandle.Alloc(newArray);
            return GCHandle.ToIntPtr(newHandle);
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to resize array: {ex.Message}");
            return IntPtr.Zero;
        }
    }

    // 按指定维度扩容多维数组，保持其它维度不变。
    public static IntPtr il2cpp_array_resize_dimension(
        IntPtr arrayPtr, int dimension, int newSize, IntPtr dvalue)
    {
        if (arrayPtr == IntPtr.Zero || dimension < 0 || newSize <= 0)
            return IntPtr.Zero;
        try
        {
            var handle = GCHandle.FromIntPtr(arrayPtr);
            var array = (System.Array)handle.Target;
            if (array == null || dimension >= array.Rank)
                return IntPtr.Zero;
            var lengths = new int[array.Rank];
            for (var i = 0; i < array.Rank; i++)
                lengths[i] = array.GetLength(i);
            if (newSize <= lengths[dimension])
                return arrayPtr;

            var elementType = array.GetType().GetElementType();
            if (elementType == null)
                return IntPtr.Zero;
            var newArray = System.Array.CreateInstance(elementType, lengths);
            lengths[dimension] = newSize;
            newArray = System.Array.CreateInstance(elementType, lengths);

            CopyOverlap(array, newArray);
            if (dvalue != IntPtr.Zero)
            {
                object? value;
                if (elementType.IsValueType)
                    value = ReadNativeValue(dvalue, elementType);
                else
                {
                    try { value = GCHandle.FromIntPtr(dvalue).Target; }
                    catch { value = Utils.PtrToObject(dvalue); }
                }
                FillNewDimension(array, newArray, dimension, value);
            }
            return GCHandle.ToIntPtr(GCHandle.Alloc(newArray));
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to resize array dimension: {ex.Message}");
            return IntPtr.Zero;
        }
    }

    private static void CopyOverlap(System.Array source, System.Array target)
    {
        var indices = new int[source.Rank];
        CopyOverlapRecursive(source, target, indices, 0);
    }

    private static void CopyOverlapRecursive(System.Array source, System.Array target,
        int[] indices, int dimension)
    {
        if (dimension == source.Rank)
        {
            target.SetValue(source.GetValue(indices), indices);
            return;
        }
        var count = Math.Min(source.GetLength(dimension), target.GetLength(dimension));
        for (var i = 0; i < count; i++)
        {
            indices[dimension] = i;
            CopyOverlapRecursive(source, target, indices, dimension + 1);
        }
    }

    private static void FillNewDimension(System.Array source, System.Array target,
        int dimension, object? value)
    {
        var indices = new int[target.Rank];
        FillNewRecursive(source, target, dimension, value, indices, 0);
    }

    private static void FillNewRecursive(System.Array source, System.Array target,
        int expandedDimension, object? value, int[] indices, int current)
    {
        if (current == target.Rank)
        {
            if (indices[expandedDimension] >= source.GetLength(expandedDimension))
                target.SetValue(value, indices);
            return;
        }
        for (var i = 0; i < target.GetLength(current); i++)
        {
            indices[current] = i;
            FillNewRecursive(source, target, expandedDimension, value, indices, current + 1);
        }
    }

    // ==================== 辅助方法：多维索引转换 ====================

    // 将一维索引转换为多维索引（行主序，C语言风格）
    private static int[] GetMultiDimensionalIndices(System.Array array, int flatIndex)
    {
        if (array.Rank == 1)
            return [flatIndex];

        var indices = new int[array.Rank];
        var remaining = flatIndex;

        // 从最后一维开始计算（行主序）
        for (var i = array.Rank - 1; i >= 0; i--)
        {
            var dimSize = array.GetLength(i);
            indices[i] = remaining % dimSize;
            remaining /= dimSize;
        }

        return indices;
    }

    // ==================== 元素操作 ====================

    // 额外功能：il2cpp_array_at - 获取数组元素（支持多维数组的一维索引访问）
    public static unsafe bool il2cpp_array_at(IntPtr arrayPtr, int index, IntPtr outValue)
    {
        if (arrayPtr == IntPtr.Zero || outValue == IntPtr.Zero || index < 0)
            return false;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(arrayPtr);
            var array = (System.Array)arrayHandle.Target;

            if (index >= array.Length)
                return false;

            // 如果是多维数组，将一维索引转换为多维索引
            object value;
            if (array.Rank > 1)
            {
                var indices = GetMultiDimensionalIndices(array, index);
                value = array.GetValue(indices);
            }
            else
            {
                value = array.GetValue(index);
            }

            if (value == null)
                return false;

            var elementType = array.GetType().GetElementType();

            if (elementType!.IsValueType)
            {
                // Nullable<T> / 含引用字段的结构体无法直接按内存封送
                if (!IsBlittable(elementType))
                    return false;

                WriteNativeValue(value, outValue, elementType);
            }
            else
            {
                // 引用类型，分配 GCHandle
                var handle = GCHandle.Alloc(value);
                *(IntPtr*)outValue = GCHandle.ToIntPtr(handle);
            }

            return true;
        }
        catch (Exception ex)
        {
            string arrayType = "?";
            try
            {
                arrayType = (GCHandle.FromIntPtr(arrayPtr).Target as System.Array)?.GetType().FullName ?? "?";
            }
            catch
            {
                // ignore
            }
            Logger.Error($"Failed to get array element (index={index}, array={arrayType}): {ex.Message}");
            return false;
        }
    }

    // 额外功能：il2cpp_array_set - 设置数组元素（支持多维数组的一维索引访问）
    public static unsafe bool il2cpp_array_set(IntPtr arrayPtr, int index, IntPtr value)
    {
        if (arrayPtr == IntPtr.Zero || value == IntPtr.Zero || index < 0)
            return false;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(arrayPtr);
            var array = (System.Array)arrayHandle.Target;

            if (index >= array.Length)
                return false;

            var elementType = array.GetType().GetElementType();
            object? newValue;

            if (elementType!.IsValueType)
            {
                // Nullable<T> / 含引用字段的结构体无法直接按内存封送
                if (!IsBlittable(elementType))
                    return false;

                // 值类型从指针读取
                newValue = ReadNativeValue(value, elementType);
            }
            else
            {
                // 引用类型从 GCHandle 获取
                var objPtr = *(IntPtr*)value;
                if (objPtr == IntPtr.Zero)
                    newValue = null;
                else
                    newValue = Utils.PtrToObject(objPtr);
            }

            // 如果是多维数组，将一维索引转换为多维索引
            if (array.Rank > 1)
            {
                var indices = GetMultiDimensionalIndices(array, index);
                array.SetValue(newValue, indices);
            }
            else
            {
                array.SetValue(newValue, index);
            }

            return true;
        }
        catch (Exception ex)
        {
            string arrayType = "?";
            try
            {
                arrayType = (GCHandle.FromIntPtr(arrayPtr).Target as System.Array)?.GetType().FullName ?? "?";
            }
            catch
            {
                // ignore
            }
            Logger.Error($"Failed to set array element (index={index}, array={arrayType}): {ex.Message}");
            return false;
        }
    }

    // 额外功能：il2cpp_array_fill - 填充数组（支持多维数组）
    public static unsafe bool il2cpp_array_fill(IntPtr arrayPtr, IntPtr value)
    {
        if (arrayPtr == IntPtr.Zero || value == IntPtr.Zero)
            return false;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(arrayPtr);
            var array = (System.Array)arrayHandle.Target;

            var elementType = array.GetType().GetElementType();

            if (elementType!.IsValueType)
            {
                // 值类型：读取一次值，然后填充所有元素
                var fillValue = ReadNativeValue(value, elementType);
                for (var i = 0; i < array.Length; i++)
                    if (array.Rank > 1)
                    {
                        var indices = GetMultiDimensionalIndices(array, i);
                        array.SetValue(fillValue, indices);
                    }
                    else
                    {
                        array.SetValue(fillValue, i);
                    }
            }
            else
            {
                // 引用类型：从 GCHandle 获取对象
                var objPtr = *(IntPtr*)value;
                var fillValue = objPtr == IntPtr.Zero ? null : Utils.PtrToObject(objPtr);
                for (var i = 0; i < array.Length; i++)
                    if (array.Rank > 1)
                    {
                        var indices = GetMultiDimensionalIndices(array, i);
                        array.SetValue(fillValue, indices);
                    }
                    else
                    {
                        array.SetValue(fillValue, i);
                    }
            }

            return true;
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to fill array: {ex.Message}");
            return false;
        }
    }

    // ==================== C 数组与托管数组之间的复制 ====================

    // 额外功能：il2cpp_array_copy_from_c - 从 C 数组复制到托管数组（支持引用类型）
    public static unsafe bool il2cpp_array_copy_from_c(IntPtr destArrayPtr, IntPtr src, int count)
    {
        if (destArrayPtr == IntPtr.Zero || src == IntPtr.Zero || count <= 0)
            return false;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(destArrayPtr);
            var destArray = (System.Array)arrayHandle.Target;

            if (destArray == null)
                return false;

            if (count > destArray.Length)
                count = destArray.Length;

            var elementType = destArray.GetType().GetElementType();

            // 检查元素类型
            if (elementType == null)
                return false;

            // 获取元素大小（用于值类型）
            int elementSize;
            var isValueType = elementType.IsValueType;

            if (isValueType)
            {
                elementSize = NativeElementSize(elementType);

                // 值类型：直接从内存复制
                for (var i = 0; i < count; i++)
                {
                    var elementPtr = src + i * elementSize;
                    var value = ReadNativeValue(elementPtr, elementType);

                    if (destArray.Rank > 1)
                    {
                        var indices = GetMultiDimensionalIndices(destArray, i);
                        destArray.SetValue(value, indices);
                    }
                    else
                    {
                        destArray.SetValue(value, i);
                    }
                }
            }
            else
            {
                // 引用类型：从 GCHandle 指针数组复制
                // 注意：src 指向的是 GCHandle 指针数组，每个元素是 IntPtr
                for (var i = 0; i < count; i++)
                {
                    // 读取 GCHandle 指针
                    var handlePtr = *(IntPtr*)((byte*)src + i * IntPtr.Size);
                    object? value;

                    if (handlePtr == IntPtr.Zero)
                        value = null;
                    else
                        try
                        {
                            // 从 GCHandle 获取对象
                            var handle = GCHandle.FromIntPtr(handlePtr);
                            value = handle.Target;
                        }
                        catch
                        {
                            // 如果无法从 GCHandle 获取，尝试直接转换指针为对象
                            value = Utils.PtrToObject(handlePtr);
                        }

                    if (destArray.Rank > 1)
                    {
                        var indices = GetMultiDimensionalIndices(destArray, i);
                        destArray.SetValue(value, indices);
                    }
                    else
                    {
                        destArray.SetValue(value, i);
                    }
                }
            }

            return true;
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to copy from C array: {ex.Message}");
            return false;
        }
    }

// 额外功能：il2cpp_array_copy_to_c - 从托管数组复制到 C 数组（支持引用类型）
    public static unsafe bool il2cpp_array_copy_to_c(IntPtr dest, IntPtr srcArrayPtr, int count)
    {
        if (dest == IntPtr.Zero || srcArrayPtr == IntPtr.Zero || count <= 0)
            return false;

        try
        {
            var arrayHandle = GCHandle.FromIntPtr(srcArrayPtr);
            var srcArray = (System.Array)arrayHandle.Target;

            if (srcArray == null)
                return false;

            if (count > srcArray.Length)
                count = srcArray.Length;

            var elementType = srcArray.GetType().GetElementType();

            if (elementType == null)
                return false;

            var isValueType = elementType.IsValueType;

            if (isValueType)
            {
                // 值类型：直接复制到内存
                var elementSize = NativeElementSize(elementType);

                for (var i = 0; i < count; i++)
                {
                    object? value;
                    if (srcArray.Rank > 1)
                    {
                        var indices = GetMultiDimensionalIndices(srcArray, i);
                        value = srcArray.GetValue(indices);
                    }
                    else
                    {
                        value = srcArray.GetValue(i);
                    }

                    var elementPtr = dest + i * elementSize;

                    if (value != null)
                        WriteNativeValue(value, elementPtr, elementType);
                    else
                        // 如果是 null，清零
                        *(long*)elementPtr = 0;
                }
            }
            else
            {
                // 引用类型：存储 GCHandle 指针到 C 数组
                for (var i = 0; i < count; i++)
                {
                    object? value;
                    if (srcArray.Rank > 1)
                    {
                        var indices = GetMultiDimensionalIndices(srcArray, i);
                        value = srcArray.GetValue(indices);
                    }
                    else
                    {
                        value = srcArray.GetValue(i);
                    }

                    var destPtr = (IntPtr*)dest + i;

                    if (value == null)
                    {
                        *destPtr = IntPtr.Zero;
                    }
                    else
                    {
                        // 分配 GCHandle 并返回指针
                        var handle = GCHandle.Alloc(value);
                        *destPtr = GCHandle.ToIntPtr(handle);
                    }
                }
            }

            return true;
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to copy to C array: {ex.Message}");
            return false;
        }
    }

    // il2cpp_array_copy - 直接从源数组复制到目标数组（高性能版本）
    public static bool il2cpp_array_copy(IntPtr destArrayPtr, IntPtr srcArrayPtr, int count)
    {
        if (destArrayPtr == IntPtr.Zero || srcArrayPtr == IntPtr.Zero)
            return false;

        try
        {
            var destHandle = GCHandle.FromIntPtr(destArrayPtr);
            var srcHandle = GCHandle.FromIntPtr(srcArrayPtr);

            var destArray = (System.Array)destHandle.Target;
            var srcArray = (System.Array)srcHandle.Target;

            if (destArray == null || srcArray == null)
                return false;

            // 自动适应
            count = count <= 0
                ? Math.Min(destArray.Length, srcArray.Length)
                : Math.Min(count, Math.Min(destArray.Length, srcArray.Length));

            if (count <= 0)
                return true;

            var destElementType = destArray.GetType().GetElementType();
            var srcElementType = srcArray.GetType().GetElementType();

            // 如果类型相同且是一维数组，使用 Array.Copy（最快）
            if (destElementType == srcElementType && destArray.Rank == 1 && srcArray.Rank == 1)
            {
                System.Array.Copy(srcArray, 0, destArray, 0, count);
                return true;
            }

            // 如果类型相同但可能是多维数组，使用 Array.Copy 也能处理
            if (destElementType == srcElementType)
            {
                // Array.Copy 支持多维数组
                System.Array.Copy(srcArray, 0, destArray, 0, count);
                return true;
            }

            // 类型不同，需要逐元素转换（保持原有逻辑）
            Logger.Warning($"Copying between different element types: {srcElementType} -> {destElementType}");

            for (var i = 0; i < count; i++)
            {
                object? value;

                // 从源数组读取
                if (srcArray.Rank > 1)
                {
                    var indices = GetMultiDimensionalIndices(srcArray, i);
                    value = srcArray.GetValue(indices);
                }
                else
                {
                    value = srcArray.GetValue(i);
                }

                // 类型转换
                if (value != null && value.GetType() != destElementType)
                    try
                    {
                        value = Convert.ChangeType(value, destElementType!);
                    }
                    catch
                    {
                        Logger.Warning($"Cannot convert {value.GetType()} to {destElementType}");
                    }

                // 写入目标数组
                if (destArray.Rank > 1)
                {
                    var indices = GetMultiDimensionalIndices(destArray, i);
                    destArray.SetValue(value, indices);
                }
                else
                {
                    destArray.SetValue(value, i);
                }
            }

            return true;
        }
        catch (Exception ex)
        {
            Logger.Error($"Failed to copy array: {ex.Message}");
            return false;
        }
    }
}
