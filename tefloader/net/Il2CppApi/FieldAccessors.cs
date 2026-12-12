// /*******************************************************************************
//  * tefloader - FieldAccessors.cs
//  *
//  * 桌面端 il2cpp_field_get_value 现在走 FieldInfo.GetValue：反射 + 装箱，
//  * 单次几百纳秒。光照扫描每帧要对屏幕上的每个活跃图格读一次 Tile.type，
//  * 几万个格子就是十几毫秒。这里用 IL 生成「对象字段 → 原生缓冲区」的
//  * 直读委托，值类型字段（ushort/int/float/struct）不再经过反射与装箱。
//  *
//  * 引用类型字段仍然走原来的 GCHandle 路径（句柄语义不同，不能直接 memcpy）。
//  *******************************************************************************/

using System.Reflection;
using System.Reflection.Emit;
using System.Runtime.CompilerServices;

namespace tefloader.Il2CppApi;

internal static class FieldAccessors
{
    public delegate void Getter(object? target, IntPtr dest);

    private sealed class Entry
    {
        public Getter? Get;
    }

    private static readonly ConditionalWeakTable<FieldInfo, Entry> s_cache = new();

    public static Getter? Get(FieldInfo field)
    {
        return s_cache.GetValue(field, f =>
        {
            var entry = new Entry();
            try
            {
                entry.Get = Build(f);
            }
            catch
            {
                entry.Get = null;
            }

            return entry;
        }).Get;
    }

    private static Getter? Build(FieldInfo field)
    {
        // 引用类型字段：native 侧要的是 GCHandle，交给原来的路径。
        if (!field.FieldType.IsValueType)
            return null;

        // 装箱结构体上的实例字段：反射 Invoke 会改装箱对象本身，IL 需要 unbox 语义，
        // 直接回退，避免语义差异。
        if (!field.IsStatic && (field.DeclaringType == null || field.DeclaringType.IsValueType))
            return null;

        var dm = new DynamicMethod(
            "tef_field_get_" + field.Name,
            typeof(void),
            new[] { typeof(object), typeof(IntPtr) },
            typeof(FieldAccessors).Module,
            true);

        var il = dm.GetILGenerator();
        il.Emit(OpCodes.Ldarg_1); // dest
        if (field.IsStatic)
        {
            il.Emit(OpCodes.Ldsfld, field);
        }
        else
        {
            il.Emit(OpCodes.Ldarg_0);
            il.Emit(OpCodes.Castclass, field.DeclaringType!);
            il.Emit(OpCodes.Ldfld, field);
        }

        il.Emit(OpCodes.Stobj, field.FieldType);
        il.Emit(OpCodes.Ret);

        return (Getter)dm.CreateDelegate(typeof(Getter));
    }
}
