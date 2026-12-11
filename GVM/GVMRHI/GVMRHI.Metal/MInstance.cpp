#define NS_PRIVATE_IMPLEMENTATION
#define CA_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION

#include "MInstance.hpp"
#include "MDevice.hpp"
#include "MSwapchain.hpp"
#include "Private/LoggingCore.hpp"
#include <EASTL/unique_ptr.h>

namespace GVM::RHI::Metal
{
    MInstance::MInstance() = default;

    void MInstance::init(const InstanceDescriptor &descriptor)
    {
        if (mLogContext)
        {
            return;
        }
        mDescriptor = descriptor;
        mLogContext = eastl::make_shared<Internal::LogContext>(GraphicsBackend::Metal);
        mLogger = Internal::createPublicLogger(mLogContext);
        if (descriptor.hasLoggingConfig != False)
        {
            mLogContext->configure(descriptor.logging);
        }
    }

    GraphicsBackend MInstance::getBackend() const { return GraphicsBackend::Metal; }
    LoggingConfig MInstance::getLoggingConfig() const { return mLogContext ? mLogContext->getConfig() : LoggingConfig{}; }
    Logger MInstance::getLogger() const { return mLogger; }
    const eastl::shared_ptr<Internal::LogContext> &MInstance::getLogContext() const { return mLogContext; }
    const InstanceDescriptor &MInstance::getDescriptor() const { return mDescriptor; }

    Device MInstance::createDevice()
    {
        GVM_REQUIRE(!mDestroyed, "MInstance::createDevice was called after the instance was destroyed.");
        if (!mLogContext)
        {
            init();
        }
        if (mDevice == nullptr)
        {
            auto device = eastl::make_unique<MDevice>();
            device->init(this);
            mDevice = device.release();
        }
        return mDevice;
    }

    Swapchain MInstance::createSwapchain(const SwapchainDescriptor &descriptor)
    {
        GVM_REQUIRE(!mDestroyed, "MInstance::createSwapchain was called after the instance was destroyed.");
        if (mSwapchain == nullptr)
        {
            auto swapchain = eastl::make_unique<MSwapchain>();
            swapchain->init(static_cast<MDevice *>(createDevice()), descriptor);
            mSwapchain = swapchain.release();
        }
        return mSwapchain;
    }

    void MInstance::setLoggingConfig(const LoggingConfig &config)
    {
        GVM_REQUIRE(!mDestroyed, "MInstance::setLoggingConfig was called after the instance was destroyed.");
        if (!mLogContext)
        {
            init();
        }
        mLogContext->configure(config);
        mDescriptor.hasLoggingConfig = True;
        mDescriptor.logging = config;
    }

    void MInstance::destroy()
    {
        if (mDestroyed)
        {
            return;
        }
        if (mSwapchain != nullptr)
        {
            mSwapchain->destroy();
        }
        if (mDevice != nullptr)
        {
            mDevice->destroy();
        }
        delete mSwapchain;
        delete mDevice;
        mDevice = nullptr;
        mSwapchain = nullptr;
        flushLogger(mLogger);
        mLogger = nullptr;
        mLogContext.reset();
        mDestroyed = true;
    }
} // namespace GVM::RHI::Metal

namespace GVM::RHI
{
    Instance createInstance(const InstanceDescriptor &descriptor)
    {
        auto instance = eastl::make_unique<Metal::MInstance>();
        instance->init(descriptor);
        return instance.release();
    }

    void destroyInstance(Instance instance)
    {
        instance->destroy();
        delete instance;
    }
} // namespace GVM::RHI
