#include <GVMRHI/GVMRHI.hpp>
#include "GBackendEntryPoints.hpp"

namespace GVM::RHI
{
    namespace
    {
        /** Selects an explicit descriptor backend or the platform default. */
        GraphicsBackend resolvePreferredBackend(const InstanceDescriptor &descriptor)
        {
            if (descriptor.preferredBackend != GraphicsBackend::Undefined)
            {
                return descriptor.preferredBackend;
            }

#if defined(__APPLE__)
            return GraphicsBackend::Metal;
#else
            return GraphicsBackend::Vulkan;
#endif
        }
    } // namespace

    Instance createInstance(const InstanceDescriptor &descriptor)
    {
        switch (resolvePreferredBackend(descriptor))
        {
        case GraphicsBackend::Metal:
#if GVM_RHI_FACTORY_HAS_METAL
            return GVM_RHI_METAL_INTERNAL_createInstance(descriptor);
#else
            GVM_FATAL("GVM::RHI::createInstance requested the Metal backend, but it is not enabled in this build.");
#endif

        case GraphicsBackend::Vulkan:
#if GVM_RHI_FACTORY_HAS_VULKAN
            return GVM_RHI_VULKAN_INTERNAL_createInstance(descriptor);
#else
            GVM_FATAL("GVM::RHI::createInstance requested the Vulkan backend, but it is not enabled in this build.");
#endif

        default:
            GVM_FATAL("GVM::RHI::createInstance could not resolve a valid graphics backend for this platform/build.");
        }
    }

    void setLoggingConfig(Instance instance, const LoggingConfig &config)
    {
        if (instance == nullptr)
        {
            return;
        }
        instance->setLoggingConfig(config);
    }

    LoggingConfig getLoggingConfig(Instance instance)
    {
        if (instance == nullptr)
        {
            return {};
        }
        return instance->getLoggingConfig();
    }

    void destroyInstance(Instance instance)
    {
        if (instance == nullptr)
        {
            return;
        }
        instance->destroy();
        delete instance;
    }
} // namespace GVM::RHI
