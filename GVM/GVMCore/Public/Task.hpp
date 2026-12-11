#pragma once

#include <EASTL/shared_ptr.h>
#include <EASTL/functional.h>
#include <EASTL/any.h>
#include <EASTL/type_traits.h>
#include <cstdint>

namespace GVM::Core
{
    template <class T> class Task;

    namespace Private
    {
        class TaskGraphDefinition;
        struct TaskGraphOutput;

        template <class U>
        struct IsTask : eastl::false_type
        {
        };
        template <class U>
        struct IsTask<Task<U>> : eastl::true_type
        {
        };

        /// Internal producer binding carried inside Task<T>; opaque definition prevents external construction.
        template <class T>
        struct TaskBinding final
        {
            eastl::shared_ptr<TaskGraphDefinition> definition;
            uint32_t index = 0;
            eastl::function<T(const eastl::any &)> resolve = [](const eastl::any &value) -> T
            {
                if constexpr (!eastl::is_void_v<T>)
                {
                    return eastl::any_cast<const T &>(value);
                }
            };
        };

        /// Packages a Task<Value> handle into an execution-ready TaskGraphOutput descriptor.
        template <class Value>
        TaskGraphOutput makeTaskGraphOutput(Task<Value> &&output);

        /// Lowers a compiler-checked field projection without allocating a task or waiting for its producer.
        template <class Record, class Projection>
        auto projectTask(const Task<Record> &source, Projection projection);
    }

    /// Names a deferred value and owns its graph definition; it never waits or exposes result storage.
    template <class T>
    class Task final
    {
    public:
        using Value = T;
        /// Creates an unbound output slot; using it as an input or execution output is an error.
        Task() = default;
        /// Binds a typed output to its producer using an internal Private::TaskBinding.
        explicit Task(Private::TaskBinding<T> binding) noexcept
            : mBinding(eastl::move(binding))
        {
        }

        /// Returns the internal producer binding for TaskGraph and TaskRuntime lowering.
        [[nodiscard]] const Private::TaskBinding<T> &binding() const noexcept
        {
            return mBinding;
        }
        /// Moves the internal producer binding out during terminal TaskGraph output packaging.
        [[nodiscard]] Private::TaskBinding<T> takeBinding() && noexcept
        {
            return eastl::move(mBinding);
        }

    private:
        Private::TaskBinding<T> mBinding;
    };

    namespace Private
    {
        /// Composes a typed field accessor with its producer's immutable result resolver.
        template <class Record, class Projection>
        auto projectTask(const Task<Record> &source, Projection projection)
        {
            using Field = eastl::decay_t<eastl::invoke_result_t<Projection, const Record &>>;
            const auto &src = source.binding();
            TaskBinding<Field> projected;
            projected.definition = src.definition;
            projected.index = src.index;
            projected.resolve = [resolve = src.resolve, projection = eastl::move(projection)](const eastl::any &value)
            {
                return projection(resolve(value));
            };
            return Task<Field>(eastl::move(projected));
        }
    }
}
