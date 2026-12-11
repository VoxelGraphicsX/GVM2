#pragma once

#include "VKCommon.hpp"

#include <EASTL/shared_ptr.h>
#include <EASTL/unordered_map.h>
#include <EASTL/utility.h>
#include <EASTL/vector.h>

namespace GVM::RHI::Vulkan
{
    namespace CacheDetail
    {
        /** Hash-indexed multimap cache with predicate lookup and conditional eviction. */
        template <typename Entry>
        class VKHashBucketCache final
        {
        public:
            using Storage = eastl::unordered_multimap<uint64_t, Entry>;
            using iterator = typename Storage::iterator;
            using const_iterator = typename Storage::const_iterator;

            template <typename MatchFn>
            Entry *findMatching(uint64_t hash, MatchFn &&match)
            {
                const auto [beginIt, endIt] = mEntries.equal_range(hash);
                for (auto it = beginIt; it != endIt; ++it)
                {
                    if (match(it->second))
                    {
                        return &it->second;
                    }
                }
                return nullptr;
            }
            Entry &insert(uint64_t hash, Entry entry) { return mEntries.emplace(hash, eastl::move(entry))->second; }
            template <typename Predicate>
            size_t eraseIf(Predicate &&predicate)
            {
                size_t removed = 0u;
                for (auto it = mEntries.begin(); it != mEntries.end();)
                {
                    if (predicate(it->second))
                    {
                        it = mEntries.erase(it);
                        ++removed;
                        continue;
                    }
                    ++it;
                }
                return removed;
            }
            void erase(iterator it) { mEntries.erase(it); }
            void clear() { mEntries.clear(); }
            [[nodiscard]] bool empty() const { return mEntries.empty(); }
            [[nodiscard]] size_t size() const { return mEntries.size(); }
            [[nodiscard]] iterator begin() { return mEntries.begin(); }
            [[nodiscard]] const_iterator begin() const { return mEntries.begin(); }
            [[nodiscard]] iterator end() { return mEntries.end(); }
            [[nodiscard]] const_iterator end() const { return mEntries.end(); }

        private:
            Storage mEntries;
        };

        /** Attachment format/load/store/pixelLocal signature shared by color and depth-stencil attachments. */
        struct RenderPassAttachmentSignature
        {
            TextureFormat format = TextureFormat::Undefined;
            LoadOp loadOp = LoadOp::Undefined;
            StoreOp storeOp = StoreOp::Undefined;
            Bool pixelLocal = false;
            bool operator==(const RenderPassAttachmentSignature &) const = default;
        };

        using RenderPassColorAttachmentSignature = RenderPassAttachmentSignature;
        using RenderPassDepthStencilAttachmentSignature = RenderPassAttachmentSignature;

        struct PipelineCompatibleRenderPassSignature
        {
            eastl::vector<RenderPassAttachmentSignature> colorAttachments;
            RenderPassAttachmentSignature depthStencilAttachment;
            Bool pixelLocalEnabled = false;
            PixelLocalPassAttachmentAccess pixelLocalAttachmentAccess = {};
            bool operator==(const PipelineCompatibleRenderPassSignature &) const = default;
        };

        uint64_t hashRenderPassSignature(
            const eastl::vector<RenderPassAttachmentSignature> &colorAttachments,
            const RenderPassAttachmentSignature &depthStencilAttachment,
            uint32_t pixelLocalPassCount,
            const eastl::vector<PixelLocalPassAttachmentAccess> &pixelLocalAttachmentAccesses);
        uint64_t hashPipelineRenderPassSignature(const PipelineCompatibleRenderPassSignature &signature);
        uint64_t hashFramebufferSignature(
            vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers);

        GVM_RHI_TEST_API eastl::vector<PixelLocalPassAttachmentAccess> normalizeVulkanPixelLocalAttachmentAccesses(
            const eastl::vector<RenderPassAttachmentSignature> &colorAttachments,
            const RenderPassAttachmentSignature &depthStencilAttachment,
            bool pixelLocalEnabled, uint32_t renderPassCount,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses);
        GVM_RHI_TEST_API eastl::vector<vk::SubpassDependency> buildPixelLocalSubpassDependencies(
            const eastl::vector<RenderPassAttachmentSignature> &colorAttachments,
            const RenderPassAttachmentSignature &depthStencilAttachment,
            const eastl::vector<PixelLocalPassAttachmentAccess> &attachmentAccesses);
    } // namespace CacheDetail

    class GVM_RHI_TEST_API VKRenderPassFramebufferCache final
    {
    public:
        struct FramebufferOwner
        {
            vk::Device device = nullptr;
            vk::Framebuffer framebuffer = nullptr;

            ~FramebufferOwner();
            void destroy() noexcept;
        };

        struct FramebufferHandle
        {
            vk::Framebuffer framebuffer = nullptr;
            eastl::shared_ptr<FramebufferOwner> owner;
        };

        void init(vk::Device device, Logger logger);
        void destroy();
        [[nodiscard]] vk::RenderPass getOrCreateRenderPass(const RenderPassDescriptor &descriptor);
        [[nodiscard]] vk::RenderPass getOrCreatePipelineRenderPass(const RenderPipelineDescriptor &descriptor);
        bool isPipelineRenderPassCompatible(vk::RenderPass renderPass, const RenderPipelineDescriptor &descriptor) const;
        [[nodiscard]] FramebufferHandle getOrCreateFramebuffer(
            vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers);
        void invalidateFramebufferCacheForImageView(vk::ImageView imageView);
        [[nodiscard]] size_t getFramebufferCacheSize() const;
        [[nodiscard]] size_t getRenderPassCacheSize() const;
        [[nodiscard]] size_t getPipelineCompatibleRenderPassCacheSize() const;

    private:
        struct CachedPipelineRenderPass
        {
            CacheDetail::PipelineCompatibleRenderPassSignature signature;
            vk::UniqueRenderPass renderPass;
        };

        struct CachedRenderPass
        {
            eastl::vector<CacheDetail::RenderPassAttachmentSignature> colorAttachments;
            CacheDetail::RenderPassAttachmentSignature depthStencilAttachment;
            uint32_t pixelLocalPassCount = 1u;
            eastl::vector<PixelLocalPassAttachmentAccess> pixelLocalAttachmentAccesses;
            eastl::vector<PixelLocalPassAttachmentAccess> effectiveAccesses;
            eastl::vector<vk::SubpassDependency> subpassDependencies;
            vk::UniqueRenderPass renderPass;
        };

        struct FramebufferEntry
        {
            vk::RenderPass renderPass = nullptr;
            eastl::vector<vk::ImageView> attachments;
            uint32_t width = 0u;
            uint32_t height = 0u;
            uint32_t layers = 0u;
            uint64_t lastUsedSerial = 0u;
            eastl::shared_ptr<FramebufferOwner> owner;
        };

        static constexpr size_t MaxFramebufferCacheEntries = 2048u;
        void trimFramebufferCache(eastl::vector<eastl::shared_ptr<FramebufferOwner>> &evictedFramebuffers);
        void ensureAlive(const char *apiName) const;
        FramebufferEntry *findCachedFramebufferLocked(
            uint64_t framebufferHash, vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments,
            uint32_t width, uint32_t height, uint32_t layers);
        eastl::shared_ptr<FramebufferOwner> createFramebufferOwner(
            vk::Device nativeDevice,
            vk::RenderPass renderPass, const eastl::vector<vk::ImageView> &attachments, uint32_t width, uint32_t height, uint32_t layers);
        vk::RenderPass getOrCreateRenderPassImpl(const RenderPassDescriptor &descriptor);

        mutable Mutex mCacheMutex;
        vk::Device mDevice = nullptr;
        Logger mLogger = nullptr;
        bool mDestroyed = false;
        uint64_t mFramebufferAccessSerial = 0u;
        CacheDetail::VKHashBucketCache<CachedPipelineRenderPass> mPipelineRenderPassCache;
        CacheDetail::VKHashBucketCache<CachedRenderPass> mRenderPassCache;
        eastl::unordered_map<VkRenderPass, const CachedRenderPass *> mRenderPassByHandle;
        CacheDetail::VKHashBucketCache<FramebufferEntry> mFramebufferCache;
    };
} // namespace GVM::RHI::Vulkan
