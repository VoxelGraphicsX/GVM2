#include "TextureViewResolution.hpp"

#include "GEnumUtils.hpp"

namespace GVM::RHI::Private
{
    namespace
    {
        void validateResolvedTextureView(const TextureDescriptor &tex, const TextureViewDescriptor &view) noexcept
        {
            switch (view.dimension)
            {
            case TextureViewDimension::e1D:
                GVM_REQUIRE(tex.dimension == TextureDimension::e1D && view.baseArrayLayer == 0u && view.arrayLayerCount == 1u,
                    "Invalid 1D TextureView descriptor.");
                return;
            case TextureViewDimension::e2D:
                GVM_REQUIRE(tex.dimension == TextureDimension::e2D && view.arrayLayerCount == 1u,
                    "Invalid 2D TextureView descriptor.");
                return;
            case TextureViewDimension::e2DArray:
                GVM_REQUIRE(tex.dimension == TextureDimension::e2D && view.arrayLayerCount > 1u,
                    "Invalid 2DArray TextureView descriptor.");
                return;
            case TextureViewDimension::Cube:
                GVM_REQUIRE(tex.dimension == TextureDimension::e2D && view.arrayLayerCount == 6u,
                    "Invalid Cube TextureView descriptor.");
                return;
            case TextureViewDimension::CubeArray:
                GVM_REQUIRE(tex.dimension == TextureDimension::e2D && view.arrayLayerCount >= 6u && (view.arrayLayerCount % 6u) == 0u,
                    "Invalid CubeArray TextureView descriptor.");
                return;
            case TextureViewDimension::e3D:
                GVM_REQUIRE(tex.dimension == TextureDimension::e3D && view.baseArrayLayer == 0u && view.arrayLayerCount == 1u,
                    "Invalid 3D TextureView descriptor.");
                return;
            default:
                GVM_FATAL("Unsupported TextureViewDimension.");
            }
        }
    } // namespace

    eastl::string describeTextureLabel(const TextureDescriptor &descriptor)
    {
        return descriptor.label.empty() ? "unnamed texture" : eastl::string(descriptor.label.c_str());
    }

    eastl::string describeTextureLabel(const TextureImpl *texture)
    {
        if (texture == nullptr)
        {
            return "<null>";
        }
        return texture->getLabelName().empty() ? eastl::string("<unnamed>") : eastl::string(texture->getLabelName().c_str());
    }

    const char *describeTextureDimension(TextureDimension dimension)
    {
        switch (dimension)
        {
        case TextureDimension::e1D: return "e1D";
        case TextureDimension::e2D: return "e2D";
        case TextureDimension::e3D: return "e3D";
        default: return "Unknown";
        }
    }

    const char *describeTextureViewDimension(TextureViewDimension dimension)
    {
        switch (dimension)
        {
        case TextureViewDimension::Undefined: return "Undefined";
        case TextureViewDimension::e1D: return "e1D";
        case TextureViewDimension::e2D: return "e2D";
        case TextureViewDimension::e2DArray: return "e2DArray";
        case TextureViewDimension::Cube: return "Cube";
        case TextureViewDimension::CubeArray: return "CubeArray";
        case TextureViewDimension::e3D: return "e3D";
        default: return "Unknown";
        }
    }

    eastl::string describeTextureShape(const TextureDescriptor &d)
    {
        return "dimension=" + eastl::string(describeTextureDimension(d.dimension)) +
            ", size=(" + eastl::to_string(d.size.width) + "x" + eastl::to_string(d.size.height) + "x" + eastl::to_string(d.size.depth) +
            "), layers=" + eastl::to_string(d.arrayLayerCount) + ", mipLevels=" + eastl::to_string(d.mipLevelCount);
    }

    eastl::string describeTextureViewShape(const TextureViewDescriptor &d)
    {
        return "viewDimension=" + eastl::string(describeTextureViewDimension(d.dimension)) +
            ", format=" + eastl::to_string(static_cast<uint32_t>(d.format)) +
            ", baseMipLevel=" + eastl::to_string(d.baseMipLevel) + ", mipLevelCount=" + eastl::to_string(d.mipLevelCount) +
            ", baseArrayLayer=" + eastl::to_string(d.baseArrayLayer) + ", arrayLayerCount=" + eastl::to_string(d.arrayLayerCount);
    }

    TextureViewDescriptor resolveTextureViewDescriptor(const TextureDescriptor &texture, const TextureViewDescriptor &view)
    {
        const uint32_t totalLayers = texture.dimension == TextureDimension::e3D ? 1u : texture.arrayLayerCount;
        GVM_REQUIRE(view.baseMipLevel < texture.mipLevelCount, "createView baseMipLevel out of range.");
        GVM_REQUIRE(view.baseArrayLayer < totalLayers, "createView baseArrayLayer out of range.");
        const uint32_t mipCount = view.mipLevelCount == 0u ? (texture.mipLevelCount - view.baseMipLevel) : view.mipLevelCount;
        const uint32_t layerCount = view.arrayLayerCount == 0u ? (totalLayers - view.baseArrayLayer) : view.arrayLayerCount;
        GVM_REQUIRE(mipCount <= texture.mipLevelCount - view.baseMipLevel, "createView mipLevelCount out of range.");
        GVM_REQUIRE(layerCount <= totalLayers - view.baseArrayLayer, "createView arrayLayerCount out of range.");

        TextureViewDescriptor resolved = view;
        resolved.format = view.format == TextureFormat::Undefined ? texture.format : view.format;
        GVM_REQUIRE(!hasStencilAspect(resolved.format) && resolved.aspect != TextureAspect::StencilOnly,
            "Stencil texture formats and aspects are not supported yet.");
        resolved.dimension = view.dimension == TextureViewDimension::Undefined
            ? getTextureViewDimension(texture.dimension, layerCount)
            : view.dimension;
        resolved.mipLevelCount = mipCount;
        resolved.arrayLayerCount = layerCount;
        validateResolvedTextureView(texture, resolved);
        return resolved;
    }

    bool equalTextureViewDescriptors(const TextureViewDescriptor &a, const TextureViewDescriptor &b)
    {
        return a.format == b.format && a.dimension == b.dimension &&
            a.baseMipLevel == b.baseMipLevel && a.mipLevelCount == b.mipLevelCount &&
            a.baseArrayLayer == b.baseArrayLayer && a.arrayLayerCount == b.arrayLayerCount &&
            a.aspect == b.aspect;
    }

    TextureView TextureViewCache::find(const TextureViewDescriptor &resolved)
    {
        for (auto it = mEntries.begin(); it != mEntries.end();)
        {
            if (equalTextureViewDescriptors(it->descriptor, resolved))
            {
                if (it->view != nullptr && it->view->tryAddRef())
                {
                    return TextureView(it->view, false);
                }
                it = mEntries.erase(it);
                continue;
            }
            ++it;
        }
        return {};
    }

    void TextureViewCache::insert(const TextureViewDescriptor &resolved, TextureViewImpl *view)
    {
        mEntries.push_back({.descriptor = resolved, .view = view});
    }

    void TextureViewCache::remove(const TextureViewImpl *view)
    {
        for (auto it = mEntries.begin(); it != mEntries.end();)
        {
            if (it->view == view)
            {
                it = mEntries.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void TextureViewCache::clear()
    {
        mEntries.clear();
    }
} // namespace GVM::RHI::Private
