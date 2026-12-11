#pragma once
#include "GQueue.hpp"
#include "GShader.hpp"
#include <GVMRHI/GVMRHI.hpp>
namespace GVM::Core
{

    class GVM_CORE_API DeviceProxyImpl final : public GVM::RHI::RefCountedObject
    {
        GVM::RHI::Device mDevice;

        eastl::intrusive_ptr<GVM::Core::QueueProxyImpl> mQueueProxy = nullptr;

        /** Instantiates a generated shader class, preferring the device-taking constructor over default+create(). */
        template <typename T, typename... Args>
        eastl::intrusive_ptr<T> createShaderClass(Args &&...args)
        {
            if constexpr (std::is_constructible_v<T, GVM::RHI::Device, Args...>)
            {
                return eastl::intrusive_ptr<T>(new T(mDevice, std::forward<Args>(args)...));
            }
            else
            {
                eastl::intrusive_ptr<T> instance = new T();
                instance->mDevice = mDevice;
                instance->create(std::forward<Args>(args)...);
                return instance;
            }
        }

    public:
        DeviceProxyImpl(GVM::RHI::Device device);
        GVM::RHI::Buffer createBuffer(const GVM::RHI::BufferDescriptor &descriptor);
        GVM::RHI::Texture createTexture(const GVM::RHI::TextureDescriptor &descriptor);

        template <typename T, typename... Args>
        eastl::intrusive_ptr<T> createBindGroup(Args &&...args)
        {
            eastl::intrusive_ptr<T> bindGroup = new T();
            bindGroup->mDevice = mDevice;
            bindGroup->create(std::forward<Args>(args)...);
            return bindGroup;
        }
        template <typename T, typename... Args>
        eastl::intrusive_ptr<T> createRenderClass(Args &&...args)
        {
            return createShaderClass<T>(std::forward<Args>(args)...);
        }
        template <typename T, typename... Args>
        eastl::intrusive_ptr<T> createComputeClass(Args &&...args)
        {
            return createShaderClass<T>(std::forward<Args>(args)...);
        }

        template <typename T>
        eastl::intrusive_ptr<T> createRenderSet()
        {
            eastl::intrusive_ptr<T> t = new T();
            t->create(mDevice);
            return t;
        }

        QueueProxy graphicsQueue(int index) const;
        GVM::RHI::Sampler createSampler(const GVM::RHI::SamplerDescriptor &descriptor);
        GVM::RHI::GpuTimestampFrameProfiler createTimestampFrameProfiler(uint32_t maxScopes, const eastl::string &label = "GpuTimestampFrameProfiler") const;
        GVM::RHI::GpuPassCounterFrameProfiler createPassCounterFrameProfiler(uint32_t maxScopes, const eastl::string &label = "GpuPassCounterFrameProfiler") const;
        GVM::RHI::Device getNativeDevice() const;
    };

    class GVM_CORE_API DeviceProxy final
    {
        eastl::intrusive_ptr<DeviceProxyImpl> mImpl;

    public:
        DeviceProxy() = default;
        DeviceProxy(GVM::RHI::Device device);
        eastl::intrusive_ptr<DeviceProxyImpl> operator->();
        ~DeviceProxy();
    };

} // namespace GVM::Core
