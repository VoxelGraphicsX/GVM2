#include "RenderSetViewData.hpp"

namespace GVM::Core::Private
{
    namespace
    {
        /** Appends a read-only whole-buffer PassResourceAccess when buffer is non-null. */
        void appendBufferReadAccess(eastl::vector<PassResourceAccess> &accesses, const RHI::Buffer &buffer)
        {
            if (!buffer.isNull())
            {
                accesses.push_back(PassResourceAccess::buffer(RHI::BufferRange(buffer), false));
            }
        }
    } // namespace

    void RenderSetViewData::rebuildCachedReadAccesses()
    {
        cachedReadAccesses.clear();
        appendBufferReadAccess(cachedReadAccesses, accessBoundsBuffer);
        for (const auto &component : components)
        {
            appendBufferReadAccess(cachedReadAccesses, component.indexBuffer);
            appendBufferReadAccess(cachedReadAccesses, component.dataBuffer);
            appendBufferReadAccess(cachedReadAccesses, component.bindlessHandleBuffer);
            if (component.liveTextureViews != nullptr)
            {
                for (const RHI::TextureView &texView : *component.liveTextureViews)
                {
                    if (!texView.isNull())
                    {
                        cachedReadAccesses.push_back(PassResourceAccess::texture(texView, false));
                    }
                }
            }
        }
        appendBufferReadAccess(cachedReadAccesses, entityInfoBuffer);
        appendBufferReadAccess(cachedReadAccesses, cmdParamsBuffer);
        cachedReadAccessesComplete = true;
        for (const auto &access : cachedReadAccesses)
        {
            if (access.resource == nullptr)
            {
                cachedReadAccessesComplete = false;
                break;
            }
        }
    }

    bool RenderSetViewData::isOwnerAlive() const noexcept
    {
        return ownerAlive != nullptr && ownerAlive->load(std::memory_order_acquire);
    }
} // namespace GVM::Core::Private
