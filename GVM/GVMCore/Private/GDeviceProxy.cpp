#include "GDeviceProxy.hpp"
#include <GVMRHI/GVMAssert.hpp>
#include <EASTL/make_intrusive.h>
namespace GVM::Core
{
    DeviceProxyImpl::DeviceProxyImpl(GVM::RHI::Device device)
    {
        GVM_REQUIRE(device != nullptr, "DeviceProxyImpl requires a non-null RHI device.");
        mDevice = device;
        mQueueProxy = eastl::make_intrusive<GVM::Core::QueueProxyImpl>(mDevice, mDevice->getMainQueue(), mDevice->getLogger());
    }

    GVM::RHI::Buffer DeviceProxyImpl::createBuffer(const GVM::RHI::BufferDescriptor &descriptor)
    {
        return mDevice->createBuffer(descriptor);
    }
    GVM::RHI::Texture DeviceProxyImpl::createTexture(const GVM::RHI::TextureDescriptor &descriptor)
    {
        return mDevice->createTexture(descriptor);
    }
    QueueProxy DeviceProxyImpl::graphicsQueue(int index) const
    {
        GVM_REQUIRE(index == 0, "DeviceProxyImpl::graphicsQueue only supports queue index 0.");
        return mQueueProxy;
    }
    GVM::RHI::Sampler DeviceProxyImpl::createSampler(const GVM::RHI::SamplerDescriptor &descriptor)
    {
        return mDevice->createSampler(descriptor);
    }
    GVM::RHI::GpuTimestampFrameProfiler DeviceProxyImpl::createTimestampFrameProfiler(uint32_t maxScopes, const eastl::string &label) const
    {
        GVM_REQUIRE(mDevice != nullptr, "DeviceProxyImpl::createTimestampFrameProfiler requires a valid RHI device.");
        GVM::RHI::GpuTimestampFrameProfiler profiler;
        profiler.init(mDevice, maxScopes, label);
        return profiler;
    }
    GVM::RHI::GpuPassCounterFrameProfiler DeviceProxyImpl::createPassCounterFrameProfiler(uint32_t maxScopes, const eastl::string &label) const
    {
        GVM_REQUIRE(mDevice != nullptr, "DeviceProxyImpl::createPassCounterFrameProfiler requires a valid RHI device.");
        GVM::RHI::GpuPassCounterFrameProfiler profiler;
        profiler.init(mDevice, maxScopes, label);
        return profiler;
    }
    GVM::RHI::Device DeviceProxyImpl::getNativeDevice() const
    {
        return mDevice;
    }
    DeviceProxy::DeviceProxy(GVM::RHI::Device device)
    {
        mImpl = new DeviceProxyImpl(device);
    }
    eastl::intrusive_ptr<DeviceProxyImpl> DeviceProxy::operator->()
    {
        return mImpl;
    }
    DeviceProxy::~DeviceProxy()
    {
    }
} // namespace GVM::Core
