#pragma once

#include <GVMRHI/GVMRHI.hpp>

#include <EASTL/unordered_map.h>
#include <EASTL/vector.h>

#include <mutex>

namespace GVM::RHI::Private
{
    /**
     * Canonical byte encoding of a descriptor (label excluded) plus strong references to the child
     * objects it names by identity. Keys compare equal exactly when two descriptors name the same
     * field values and the same canonical child objects.
     */
    struct DeviceObjectKey
    {
        eastl::vector<uint8_t> bytes;
        eastl::vector<eastl::intrusive_ptr<RefCountedObject>> children;
        uint64_t hash = 0;
    };

    /**
     * Deduplicates immutable device objects by descriptor content so equivalent create calls share one
     * backend object; thread-safe. Backends call getOrCreate so each descriptor is encoded and hashed once,
     * while creation runs outside the cache mutex and concurrent inserters resolve deterministically.
     */
    class GVM_RHI_TEST_API DeviceObjectCache final
    {
    public:
        /** Returns the cached shader module equivalent to descriptor, creating and inserting it once on miss. */
        template <typename CreateFn>
        ShaderModule getOrCreate(const ShaderModuleDescriptor &descriptor, CreateFn &&createFn)
        {
            return getOrCreateInTable(mShaderModules, makeKey(descriptor), eastl::forward<CreateFn>(createFn));
        }
        /** Returns the cached bind group layout equivalent to descriptor, creating and inserting it once on miss. */
        template <typename CreateFn>
        BindGroupLayout getOrCreate(const BindGroupLayoutDescriptor &descriptor, CreateFn &&createFn)
        {
            return getOrCreateInTable(mBindGroupLayouts, makeKey(descriptor), eastl::forward<CreateFn>(createFn));
        }
        /** Returns the cached pipeline layout equivalent to descriptor, creating and inserting it once on miss. */
        template <typename CreateFn>
        PipelineLayout getOrCreate(const PipelineLayoutDescriptor &descriptor, CreateFn &&createFn)
        {
            return getOrCreateInTable(mPipelineLayouts, makeKey(descriptor), eastl::forward<CreateFn>(createFn));
        }
        /** Returns the cached compute pipeline equivalent to descriptor, creating and inserting it once on miss. */
        template <typename CreateFn>
        ComputePipeline getOrCreate(const ComputePipelineDescriptor &descriptor, CreateFn &&createFn)
        {
            return getOrCreateInTable(mComputePipelines, makeKey(descriptor), eastl::forward<CreateFn>(createFn));
        }
        /** Returns the cached render pipeline equivalent to descriptor, creating and inserting it once on miss. */
        template <typename CreateFn>
        RenderPipeline getOrCreate(const RenderPipelineDescriptor &descriptor, CreateFn &&createFn)
        {
            return getOrCreateInTable(mRenderPipelines, makeKey(descriptor), eastl::forward<CreateFn>(createFn));
        }

        /** Returns the total number of distinct backend object creations inserted into this cache. */
        [[nodiscard]] uint64_t getCreationCount() const noexcept;

        /**
         * Drops entries whose object is referenced only by this cache; parents are checked before
         * children. When the reference count is 1 only the cache holds the object, and only the cache
         * (under its mutex) hands out new references, so the check cannot race a hand-out. Backend
         * destructors run after the mutex is released. Children that were still referenced by a freed
         * parent during this call keep a nonzero external count here and are released by a later call.
         */
        void releaseUnreferenced();
        /** Drops every entry; call before the native device is torn down. Backend destructors run after the mutex is released. */
        void clear();

    private:
        /** One cached object keyed by the canonical encoding of the descriptor that created it. */
        template <typename Handle>
        struct Entry
        {
            DeviceObjectKey key;
            Handle handle;
        };

        /** Bucket table mapping a 64-bit key hash to its colliding entries. */
        template <typename Handle>
        using Table = eastl::unordered_multimap<uint64_t, Entry<Handle>>;

        static DeviceObjectKey makeKey(const ShaderModuleDescriptor &descriptor);
        static DeviceObjectKey makeKey(const BindGroupLayoutDescriptor &descriptor);
        static DeviceObjectKey makeKey(const PipelineLayoutDescriptor &descriptor);
        static DeviceObjectKey makeKey(const ComputePipelineDescriptor &descriptor);
        static DeviceObjectKey makeKey(const RenderPipelineDescriptor &descriptor);

        /** Looks up key under mMutex, runs createFn outside mMutex on miss, and inserts deterministically. */
        template <typename Handle, typename CreateFn>
        Handle getOrCreateInTable(Table<Handle> &table, DeviceObjectKey &&key, CreateFn &&createFn)
        {
            {
                std::lock_guard<std::mutex> lock(mMutex);
                if (Handle cached = findInTable(table, key))
                {
                    return cached;
                }
            }
            Handle created = createFn();
            GVM_REQUIRE(created != nullptr, "DeviceObjectCache::getOrCreate received a null backend object.");
            std::lock_guard<std::mutex> lock(mMutex);
            return insertIntoTable(table, eastl::move(key), created, mCreationCount);
        }

        /** Returns the handle of the bucket entry whose stored key bytes equal key, or nullptr. Call only under mMutex. */
        template <typename Handle>
        static Handle findInTable(const Table<Handle> &table, const DeviceObjectKey &key)
        {
            const auto [bucketBegin, bucketEnd] = table.equal_range(key.hash);
            for (auto entryIt = bucketBegin; entryIt != bucketEnd; ++entryIt)
            {
                if (entryIt->second.key.bytes == key.bytes)
                {
                    return entryIt->second.handle;
                }
            }
            return {};
        }

        /** Returns the equivalent cached handle, or stores created under key and returns it. Call only under mMutex. */
        template <typename Handle>
        static Handle insertIntoTable(Table<Handle> &table, DeviceObjectKey &&key, const Handle &created, uint64_t &creationCount)
        {
            if (Handle cached = findInTable(table, key))
            {
                return cached;
            }
            const uint64_t hash = key.hash;
            table.emplace(hash, Entry<Handle>{eastl::move(key), created});
            ++creationCount;
            return created;
        }

        /** Moves entries whose handle is referenced only by this cache into released so handles and key children destroy outside mMutex. Call only under mMutex. */
        template <typename Handle>
        static void collectUnreferenced(Table<Handle> &table, eastl::vector<Entry<Handle>> &released)
        {
            for (auto entryIt = table.begin(); entryIt != table.end();)
            {
                if (entryIt->second.handle->getReferenceCount() == 1)
                {
                    released.push_back(eastl::move(entryIt->second));
                    entryIt = table.erase(entryIt);
                    continue;
                }
                ++entryIt;
            }
        }

        Table<ShaderModule> mShaderModules;
        Table<BindGroupLayout> mBindGroupLayouts;
        Table<PipelineLayout> mPipelineLayouts;
        Table<ComputePipeline> mComputePipelines;
        Table<RenderPipeline> mRenderPipelines;
        uint64_t mCreationCount = 0u;
        mutable std::mutex mMutex;
    };
} // namespace GVM::RHI::Private
