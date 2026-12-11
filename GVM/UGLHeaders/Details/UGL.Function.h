#pragma once

#include "UGL.Types.h"

namespace UGL
{
    /** Formal DSL intrinsic declarations (parsed by UGLC/IDEs; never executed on CPU). */
#ifndef __UGLC_HOST_SHADER_ONLY_STUBS_HPP
#define __UGLC_HOST_SHADER_ONLY_STUBS_HPP
    template <class T>
    T QuadReadLaneAt(T value, uint laneIndex);
    template <class T>
    T QuadReadAcrossX(T value);
    template <class T>
    T QuadReadAcrossY(T value);
    template <class T>
    T QuadReadAcrossDiagonal(T value);

    template <class T>
    T WaveReadAcrossX(T value);
    template <class T>
    T WaveReadAcrossY(T value);
    template <class T>
    T WaveReadAcrossDiagonal(T value);
    uint WaveGetLaneCount();
    uint WaveGetLaneIndex();
    template <class T>
    T WaveReadLaneAt(T value, uint laneIndex);
    template <class T>
    T WaveReadLaneFirst(T value);
    template <class T>
    T WavePrefixSum(T value);
    uint4 WaveActiveBallot(bool predicate);
    uint WaveActiveCountBits(bool predicate);
    uint WavePrefixCountBits(bool predicate);
    template <class T>
    uint4 WaveMatch(T value);
#endif

    void discard_fragment();

    void GroupMemoryBarrier();
    void GroupMemoryBarrierWithGroupSync();
    void DeviceMemoryBarrier();
    void DeviceMemoryBarrierWithGroupSync();
    void AllMemoryBarrierWithGroupSync();

    template <class T>
    T firstbitlow(T value);
    template <class T>
    T firstbithigh(T value);
} // namespace UGL
