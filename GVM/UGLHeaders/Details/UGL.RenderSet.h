#pragma once
#include "UGL.Resources.h"
#include "UGL.Shaders.h"
#include "UGL.Sync.h"
#include "UGL.Types.h"
#include <functional>
#include <type_traits>
#include <vector>
namespace UGL
{
    /*  struct IRenderComponent
     {
     };

     template <typename T>
     concept IsRenderComponent = std::is_base_of_v<IRenderComponent, T>;

     template <typename T>
     concept IsRenderComponentArray = std::is_array_v<T> && std::is_base_of_v<IRenderComponent, std::remove_extent_t<T>>;
  */
    // template <class T>
    //   requires std::is_base_of_v<IRenderComponent, T>

    /*  class IRenderEntity
     {
     public:
     }; */

    // template <class T>
    //     requires std::is_base_of_v<IRenderEntity, T>
    /*  class RenderEntity final
     {
     public:
         void addComponent(IsRenderComponent auto component)
         {
             // Add the component to the entity
         }
         void addComponents(IsRenderComponentArray auto components)
         {
             // Add the components to the entity
         }
         void updateComponent(IsRenderComponent auto component, uint instanceIndex = 1)
         {
             // Update the component in the entity
         }
         void updateComponents(IsRenderComponentArray auto components, uint instanceStartIndex = 0)
         {
             // Update the components in the entity
         }
     }; */
    template <class T>
    struct RenderEntity
    {
    };

    template <class T>
    struct BufferComponentDataPack
    {
        [[nodiscard]]
        T get(uint renderEntityIndex, uint instanceIndex) const
        {
            return T();
        }
        [[nodiscard]]
        T getRaw(uint index) const
        {
            return T();
        }
        [[nodiscard]]
        bool checkValid(uint renderEntityIndex) const
        {
            return false;
        }

        /* template <class R>
        void set(RenderEntity<R> entity, string dataName, const T *value, uint64_t dataStorageSize, uint instanceStartIndex, uint instanceCount)
        {
            // Set the value in the buffer
        } */
        /*
        template <class R>
        void set(RenderEntity<R> entity, const T *value, uint64_t dataStorageSize, uint instanceStartIndex, uint instanceCount)
        {
            // Set the value in the buffer
        } */
    };

    template <class T>
    struct TextureComponentDataPack
    {
        Texture2D<T> get(uint renderEntityIndex, uint textureIndex) const
        {
            (void)renderEntityIndex;
            (void)textureIndex;
            return {};
        }
    };

    template <class T>
    struct BufferComponent
    {
        BufferComponentDataPack<T> *operator->()
        {
            // Parse-time stub for UGLC: the pack is stateless, so one shared instance avoids a heap allocation per call.
            static BufferComponentDataPack<T> pack;
            return &pack;
        }
        /// Provides read-only member access on const BufferComponent handles inside shader and helper code.
        const BufferComponentDataPack<T> *operator->() const
        {
            static const BufferComponentDataPack<T> pack{};
            return &pack;
        }
    };

    template <class T, uint32_t MaxN>
    struct TextureComponent
    {
        using SampledTextureType = Texture2D<T>;
        TextureComponentDataPack<T> *operator->()
        {
            // Parse-time stub for UGLC: the pack is stateless, so one shared instance avoids a heap allocation per call.
            static TextureComponentDataPack<T> pack;
            return &pack;
        }
        /// Provides read-only member access on const TextureComponent handles inside shader and helper code.
        const TextureComponentDataPack<T> *operator->() const
        {
            static const TextureComponentDataPack<T> pack{};
            return &pack;
        }
    };

    struct IRenderSet
    {
    };

    struct RenderSetAllocInfo
    {
        uint32_t verticesCount = 0;
        uint32_t indicesCount = 0;
        uint32_t instanceCount = 1;
        template <class B>
        void addBuffer(BufferComponent<B> bufferComponent, const string &bufferName, const B *value, uint64_t dataStorageSize, uint32_t instanceCount)
        {
        }
    };

    /// Exposes read-only component fields and entity draw queries on a RenderSetView inside shader code.
    template <class T>
        requires std::is_base_of_v<IRenderSet, T>
    struct RenderSetViewDataPack : public T
    {
        uint getRenderEntityIndexCount(uint renderEntityID) const
        {
            return 0;
        }
        uint getRenderEntityInstanceCount(uint renderEntityID) const
        {
            return 0;
        }
        uint getRenderEntityFirstIndex(uint renderEntityID) const
        {
            return 0;
        }
        int getRenderEntityVertexOffset(uint renderEntityID) const
        {
            return 0;
        }
        uint getRenderEntityGlobalInstanceBase(uint renderEntityID) const
        {
            return 0;
        }
        void getRenderEntityInfo(uint renderEntityID, uint &indexCount, uint &instanceCount, uint &firstIndex, int &vertexOffset, uint &globalInstanceBase) const
        {
        }
        uint getRenderEntityVersion(uint renderEntityID) const
        {
            return 0;
        }
        void getRenderEntityCMDParams(uint cmdIndex, uint &entityID, uint &instanceIndex) const
        {
        }
        bool checkValid(uint renderEntityID) const
        {
            return false;
        }
    };

    template <class T>
        requires std::is_base_of_v<IRenderSet, T>
    class RenderSet;

    /// Immutable, read-only generation view of a RenderSet produced by TaskGraph::add(renderSet) or createView().
    template <class T>
        requires std::is_base_of_v<IRenderSet, T>
    class RenderSetView final
    {
    public:
        /// Creates an empty parse-time RenderSetView stub.
        RenderSetView() = default;

        /// Reports whether this view holds a valid RenderSet generation snapshot.
        [[nodiscard]]
        bool isValid() const
        {
            return false;
        }

        /// Returns the entity high-water count frozen in this view generation.
        [[nodiscard]]
        int getMaxEntityCount() const
        {
            return 0;
        }

        /// Returns the published command-parameter count frozen in this view generation.
        [[nodiscard]]
        uint64_t getCMDParamsCount() const
        {
            return 0;
        }

        /// Returns the full-range vertex buffer frozen in this view generation.
        [[nodiscard]]
        BufferRange<uint, BufferUsage<Vertex, Storage, CopySrc, CopyDst>> vertexBuffer() const
        {
            return Buffer<uint, BufferUsage<Vertex, Storage, CopySrc, CopyDst>>{};
        }

        /// Returns the full-range index buffer frozen in this view generation.
        [[nodiscard]]
        BufferRange<uint, BufferUsage<Index, Storage, CopySrc, CopyDst>> indexBuffer() const
        {
            return Buffer<uint, BufferUsage<Index, Storage, CopySrc, CopyDst>>{};
        }

        /// Returns the index element format frozen in this view generation.
        [[nodiscard]]
        IndexFormat indexFormat() const
        {
            return IndexFormat::Uint32;
        }

        /// Provides shader-only read-only access to the RenderSet's components and entity metadata.
        const RenderSetViewDataPack<T> *operator->() const
        {
            static const RenderSetViewDataPack<T> pack{};
            return &pack;
        }
    };

    /// Unified GPU update package produced by renderSet->prepareUpdate().
    template <class T>
        requires std::is_base_of_v<IRenderSet, T>
    struct RenderSetUpdate final
    {
        RenderSetView<T> view;
        eastl::vector<ComputePassTaskDescriptor> computeTasks;
        eastl::vector<BlitPassTaskDescriptor> blitTasks;
    };

    template <class T>
    struct RenderSetDataPack : public T
    {
        RenderEntity<T> alloc(const RenderSetAllocInfo &info)
        {

            // Allocate the entity
            return {};
        }

        template <class B>
        void set(BufferComponent<B> bufferComponent, RenderEntity<T> entity, string dataName, const B *value, uint64_t dataStorageSize, uint instanceStartIndex, uint instanceCount)
        {
            // Set the value in the buffer
        }

        void remove(RenderEntity<T> entity)
        {
            // Destroy the entity
        }
        uint getRenderEntityIndexCount(uint renderEntityID) const
        {
            return 0;
        }
        uint getRenderEntityInstanceCount(uint renderEntityID) const
        {
            return 0;
        }
        uint getRenderEntityFirstIndex(uint renderEntityID) const
        {
            return 0;
        }
        int getRenderEntityVertexOffset(uint renderEntityID) const
        {
            return 0;
        }
        uint getRenderEntityGlobalInstanceBase(uint renderEntityID) const
        {
            return 0;
        }
        void getRenderEntityInfo(uint renderEntityID, uint &indexCount, uint &instanceCount, uint &firstIndex, int &vertexOffset, uint &globalInstanceBase) const
        {
        }
        uint getRenderEntityVersion(uint renderEntityID) const
        {
            return 0;
        }
        void getRenderEntityCMDParams(uint cmdIndex, uint &entityID, uint &instanceIndex) const
        {
        }
        int getMaxEntityCount()
        {
            return 0;
        }
        uint64_t getCMDParamsCount() const
        {
            return 0;
        }
        bool checkValid(uint renderEntityID) const
        {
            return false;
        }
        void update()
        {
        }
        /// Captures an immutable read-only view of the currently published RenderSet generation on the host.
        RenderSetView<T> createView() const
        {
            return {};
        }
        /// Drains pending updates into standard computeTasks and blitTasks alongside the next immutable RenderSetView.
        RenderSetUpdate<T> prepareUpdate()
        {
            return {};
        }
        void destroy()
        {
            // Destroy the render set
        }
    };

    template <class T>
        requires std::is_base_of_v<IRenderSet, T>
    class RenderSet final
    {
    public:
        RenderSet() = default;
        RenderSetDataPack<T> *operator->()
        {
            // Parse-time stub for UGLC: the pack is stateless, so one shared instance avoids a heap allocation per call.
            static RenderSetDataPack<T> pack;
            return &pack;
        }
        const RenderSetDataPack<T> *operator->() const
        {
            static const RenderSetDataPack<T> pack{};
            return &pack;
        }
    };
} // namespace UGL
