#pragma once
#include "GGPUVector.hpp"
#include "GRenderComponent.hpp"
#include "PassResourceAccess.hpp"
#include <EASTL/unique_ptr.h>

namespace GVM::Core
{
    struct TextureComponentCreateInfo
    {
        eastl::string textureComponentName;
        uint64_t dataElementIncreamentCount = 10000;
        uint64_t maxTextureCount = 1024;
    };

    class GVM_CORE_API TextureComponent final : public IRenderComponent
    {
        struct TextureUseInfo
        {
            RenderComponentIndex index = RenderComponentNullIndex;
            int64_t useCount = 0;
        };

        struct ComponentUseInfo
        {
            eastl::vector<eastl::string> textureNames;
        };

        struct TextureSlot
        {
            GVM::RHI::Texture texture;
            GVM::RHI::TextureView view;
        };

        TextureSlot mEmptyTexture;
        GVM::RHI::Buffer mBindlessHandleBuffer;
        uint64_t mPublishedBindlessHandleGeneration = 0u;
        eastl::string mTextureComponentName;
        uint64_t mMaxTextureCount = 0;
        eastl::unique_ptr<GPUVector<uint8_t>> mComponentIndexBuffer;
        ProgressiveData<uint32_t> mComponentIndex;
        eastl::vector<TextureSlot> mTextureSlots;
        uint64_t mTextureLibGenerationCounter = 0;
        mutable eastl::shared_ptr<const eastl::vector<GVM::RHI::TextureView>> mCachedLiveTextureViews;
        mutable uint64_t mCachedLiveTextureViewsGeneration = 0u;
        xGE::Primitive::xFreeList mTextureLibFreeList;
        GVM::RHI::Device mDevice = nullptr;
        ProgressiveData<ComponentUseInfo> mEntities;
        eastl::unordered_map<eastl::string, TextureUseInfo> mTextureUseInfos;

        GVM::RHI::Texture createTexture(const RenderSetTextureComponentTextureInfo &info) const;
        void createFallbackEmptyTexture(const eastl::string &componentName);
        eastl::vector<uint64_t> buildBindlessHandleTable() const;
        eastl::shared_ptr<const eastl::vector<GVM::RHI::TextureView>> getCachedLiveTextureViews() const;
        void uploadBindlessHandleTableHost();

    public:
        [[nodiscard]] RenderComponentType getComponentType() const noexcept override { return RenderComponentType::TextureComponent; }

        void create(GVM::RHI::Device device, const TextureComponentCreateInfo &info);

        void alloc(RenderEntityIndex entity, const RenderSetTextureComponentAllocInfo &allocInfo);
        RenderComponentIndexCopyInfo getComponentIndexAllocInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator) override;
        RenderComponentIndexCopyInfo getComponentIndexRemoveInfo(RenderEntityIndex entity, StagingLinearAllocator &allocator) override;
        uint64_t getPerEntityComponentIndexStorageBytes() const override;
        void appendTextureCopyBlitTask(
            const RenderSetTextureComponentTextureCopyCommand &cmd,
            eastl::vector<BlitPassTaskDescriptor> &blitTasks);
        [[nodiscard]] GVM::RHI::Texture getTextureByName(const eastl::string &textureName) const;
        [[nodiscard]] GVM::RHI::TextureView getTextureViewAtSlot(size_t slotIndex) const override;
        [[nodiscard]] GVM::RHI::Buffer getBindlessHandleBuffer() const;

        GVM::RHI::Buffer getComponentIndexBuffer() const override;
        uint64_t getResourceGenerationCounter() const override;
        uint64_t getComponentIndexBufferGenerationCounter() const override;
        GVM::RHI::BindGroupLayoutEntry getBindGroupLayoutEntry() const override;
        GVM::RHI::BindGroupEntry getResourceBindGroupEntry() const override;
        uint64_t getComponentIndexElementCountForRenderSetAccessBounds() const override;
        uint64_t getResourceElementCountForRenderSetAccessBounds() const override;

        bool needsStorageExpansion() const override;
        void expandStorage(
            GVM::RHI::Device device,
            const GVM::RHI::Buffer &patternBuffer,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks) override;
        void syncBindlessTable(
            GVM::RHI::Device device,
            eastl::vector<ComputePassTaskDescriptor> &computeTasks) override;
        void populateViewComponentData(Private::RenderSetViewComponentData &outData) const override;

        bool check(const eastl::string &textureName) const override;
        bool check(RenderEntityIndex entity) const override;
        void remove(RenderEntityIndex entity) override;
        void destroy() override;
    };
} // namespace GVM::Core
