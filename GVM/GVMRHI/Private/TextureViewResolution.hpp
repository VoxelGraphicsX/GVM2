#pragma once

#include <EASTL/string.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>

namespace GVM::RHI::Private
{
    /** Returns the texture's label for validation messages, or "unnamed texture" when the label is empty. */
    eastl::string describeTextureLabel(const TextureDescriptor &descriptor);
    /** Returns the label of a texture object for validation messages: "<null>" for a null pointer and "<unnamed>" when the label is empty. */
    eastl::string describeTextureLabel(const TextureImpl *texture);
    /** Returns a short name for a texture dimension used in validation messages. */
    const char *describeTextureDimension(TextureDimension dimension);
    /** Returns a short name for a texture view dimension used in validation messages. */
    const char *describeTextureViewDimension(TextureViewDimension dimension);
    /** Describes dimension, size, layer count, and mip count of a texture for validation messages. */
    eastl::string describeTextureShape(const TextureDescriptor &descriptor);
    /** Describes view dimension, format, and mip/layer ranges of a view for validation messages. */
    eastl::string describeTextureViewShape(const TextureViewDescriptor &descriptor);

    /** Resolves defaulted fields (format, dimension, mip/layer counts) of a view against its texture; fails fast on out-of-range mip/layer indices, invalid dimensions, or unsupported stencil formats/aspects. */
    GVM_RHI_TEST_API TextureViewDescriptor resolveTextureViewDescriptor(const TextureDescriptor &texture, const TextureViewDescriptor &view);

    /** Returns true when every view-identity field of two view descriptors matches; the label is not compared. */
    bool equalTextureViewDescriptors(const TextureViewDescriptor &lhs, const TextureViewDescriptor &rhs);

    /** Weak non-owning view cache of one texture keyed by resolved descriptor; not thread-safe, callers hold their own lock. */
    class TextureViewCache
    {
    public:
        /** Promotes and returns a live cached view via tryAddRef(), pruning expired entries; returns null when absent. */
        TextureView find(const TextureViewDescriptor &resolved);
        /** Records a non-owning pointer to view under the resolved descriptor; view must call remove(this) in its destructor. */
        void insert(const TextureViewDescriptor &resolved, TextureViewImpl *view);
        /** Unregisters a view by exact pointer identity when the view is being destroyed. */
        void remove(const TextureViewImpl *view);
        /** Drops every cached entry without destroying the views. */
        void clear();

    private:
        /** One resolved descriptor and a non-owning weak pointer to the view created for it. */
        struct Entry
        {
            TextureViewDescriptor descriptor = {};
            TextureViewImpl *view = nullptr;
        };

        eastl::vector<Entry> mEntries;
    };
} // namespace GVM::RHI::Private
