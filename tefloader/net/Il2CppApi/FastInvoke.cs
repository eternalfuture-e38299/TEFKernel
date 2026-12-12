// /*******************************************************************************
//  * tefloader - FastInvoke.cs
//  *
//  * 桌面端的 patchlib 调用最终都会落到 MethodInfo.Invoke（纯反射 + 每次重新
//  * 取 ParameterInfo、装箱参数）。GUI 一帧要发几百次绘制调用，反射开销直接
//  * 表现为掉帧。这里给每个方法编译一个表达式树委托，首次调用后走快速路径。
//  * 构造器、静态方法、普通实例方法都支持；ref/out、泛型定义、值类型实例
//  * 方法仍回退到反射（语义一致，避免装箱副本与写回问题）。
//  *******************************************************************************/

using System.Linq.Expressions;
using System.Reflection;
using System.Runtime.CompilerServices;

namespace tefloader.Il2CppApi;

internal static class FastInvoke
{
    public delegate object? Invoker(object? target, object?[] args);

    internal sealed class Entry
    {
        public ParameterInfo[] Parameters = new ParameterInfo[0];
        public Invoker? Invoke;
    }

    private static readonly ConditionalWeakTable<MethodBase, Entry> s_cache = new();

    public static Entry Prepare(MethodBase method)
    {
        return s_cache.GetValue(method, m =>
        {
            var entry = new Entry { Parameters = m.GetParameters() };
            try
            {
                entry.Invoke = Build(m, entry.Parameters);
            }
            catch
            {
                entry.Invoke = null;
            }

            return entry;
        });
    }

    private static Invoker? Build(MethodBase method, ParameterInfo[] parameters)
    {
        // 值类型实例方法：反射 Invoke 会直接改装箱对象，表达式树会改副本，语义不同。
        if (!method.IsStatic && method.DeclaringType != null && method.DeclaringType.IsValueType)
            return null;

        var target = Expression.Parameter(typeof(object), "target");
        var args = Expression.Parameter(typeof(object[]), "args");

        var callArgs = new Expression[parameters.Length];
        for (var i = 0; i < parameters.Length; i++)
        {
            var type = parameters[i].ParameterType;
            if (type.IsByRef)
                return null;
            callArgs[i] = Expression.Convert(
                Expression.ArrayIndex(args, Expression.Constant(i)), type);
        }

        Expression? instance = null;
        if (!method.IsStatic)
        {
            if (method.DeclaringType == null)
                return null;
            instance = Expression.Convert(target, method.DeclaringType);
        }

        Expression call;
        if (method is ConstructorInfo ctor)
        {
            call = Expression.New(ctor, callArgs);
        }
        else
        {
            var info = (MethodInfo)method;
            if (info.IsGenericMethodDefinition)
                return null;
            call = Expression.Call(instance, info, callArgs);
        }

        var body = call.Type == typeof(void)
            ? (Expression)Expression.Block(call, Expression.Constant(null, typeof(object)))
            : Expression.Convert(call, typeof(object));

        return Expression.Lambda<Invoker>(body, target, args).Compile();
    }
}
