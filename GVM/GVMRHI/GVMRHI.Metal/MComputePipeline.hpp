#pragma once
#include <GVMRHI/GVMRHI.hpp>
#include <Metal/Metal.hpp>
#include "MDefines.hpp"
namespace GVM::RHI::Metal
{

	class GVM_RHI_TEST_API MComputePipeline final : public ComputePipelineImpl
	{
	public:
		MComputePipeline();
		~MComputePipeline() override = default;
		void init(MDevice *device, const ComputePipelineDescriptor &descriptor);
		MTL::ComputePipelineState *getNativePipelineState() const;
		MTL::Size getLocalThreadGroupSize() const;
        /** Returns the pipeline layout used to validate Args snapshot compatibility. */
        const PipelineLayout &getLayout() const { return mDescriptor.layout; }

	private:
		MDevice *mDevice = nullptr;
		ComputePipelineDescriptor mDescriptor;
		NS::SharedPtr<MTL::ComputePipelineState> mNativePipelineState;
		MTL::Size mLocalThreadGroupSize;
	};

} // namespace GVM::RHI::Metal
