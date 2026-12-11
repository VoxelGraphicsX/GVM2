#include <gtest/gtest.h>

#include <EASTL/atomic.h>
#include <EASTL/intrusive_ptr.h>
#include <EASTL/vector.h>
#include <GVMRHI/GVMRHI.hpp>

#include <atomic>
#include <cstddef>
#include <thread>

namespace
{
    /** Counts its own destruction so tests can assert exactly-once delete under concurrent release. */
    class DestructionCountedObject final : public GVM::RHI::RefCountedObject
    {
    public:
        explicit DestructionCountedObject(eastl::atomic<int> &destructions)
            : mDestructions(destructions)
        {
        }

        ~DestructionCountedObject() override
        {
            mDestructions.fetch_add(1, eastl::memory_order_relaxed);
        }

    private:
        eastl::atomic<int> &mDestructions;
    };

    TEST(RefCountedObjectTests, ConcurrentReleasesDestroyTheObjectExactlyOnce)
    {
        constexpr size_t kObjectCount = 20000;

        eastl::atomic<int> destructions{0};
        eastl::vector<eastl::intrusive_ptr<DestructionCountedObject>> firstReferences;
        eastl::vector<eastl::intrusive_ptr<DestructionCountedObject>> secondReferences;
        firstReferences.reserve(kObjectCount);
        secondReferences.reserve(kObjectCount);
        for (size_t index = 0; index < kObjectCount; ++index)
        {
            DestructionCountedObject *object = new DestructionCountedObject(destructions);
            firstReferences.emplace_back(object);
            secondReferences.emplace_back(object);
        }

        std::atomic<bool> start{false};
        auto releaseAll = [&start](eastl::vector<eastl::intrusive_ptr<DestructionCountedObject>> &references) {
            while (!start.load(std::memory_order_acquire))
            {
            }
            for (auto &reference : references)
            {
                reference.reset();
            }
        };
        std::thread first(releaseAll, std::ref(firstReferences));
        std::thread second(releaseAll, std::ref(secondReferences));
        start.store(true, std::memory_order_release);
        first.join();
        second.join();

        EXPECT_EQ(destructions.load(eastl::memory_order_relaxed), static_cast<int>(kObjectCount));
    }

    TEST(RefCountedObjectTests, ReferenceCountFollowsIntrusivePtrCopiesAndResets)
    {
        eastl::atomic<int> destructions{0};
        auto *object = new DestructionCountedObject(destructions);
        eastl::intrusive_ptr<DestructionCountedObject> first(object);
        EXPECT_EQ(object->getReferenceCount(), 1);

        {
            eastl::intrusive_ptr<DestructionCountedObject> second(first);
            EXPECT_EQ(object->getReferenceCount(), 2);
            eastl::intrusive_ptr<DestructionCountedObject> third = second;
            EXPECT_EQ(object->getReferenceCount(), 3);
            third.reset();
            EXPECT_EQ(object->getReferenceCount(), 2);
        }
        EXPECT_EQ(object->getReferenceCount(), 1);

        first.reset();
        EXPECT_EQ(destructions.load(eastl::memory_order_relaxed), 1);
    }

    TEST(RefCountedObjectTests, TryAddRefPromotesLiveObjectAndRejectsZeroCountObject)
    {
        eastl::atomic<int> destructions{0};
        auto *object = new DestructionCountedObject(destructions);
        // Ref count starts at 0 before first intrusive owner; tryAddRef must refuse promotion.
        EXPECT_FALSE(object->tryAddRef());
        EXPECT_EQ(object->getReferenceCount(), 0);

        GVM::RHI::ResourceRef<DestructionCountedObject> first(object);
        EXPECT_FALSE(first.isNull());
        EXPECT_EQ(object->getReferenceCount(), 1);
        ASSERT_TRUE(object->tryAddRef());
        EXPECT_EQ(object->getReferenceCount(), 2);

        GVM::RHI::ResourceRef<DestructionCountedObject> promoted(object, false);
        EXPECT_EQ(object->getReferenceCount(), 2);
        EXPECT_EQ(first, promoted);

        first.reset();
        EXPECT_TRUE(first.isNull());
        EXPECT_EQ(destructions.load(eastl::memory_order_relaxed), 0);
        EXPECT_EQ(promoted->getReferenceCount(), 1);

        promoted.reset();
        EXPECT_EQ(destructions.load(eastl::memory_order_relaxed), 1);
    }

    TEST(RefCountedObjectTests, ResourceRefConvertingMovesRawAssignAndComparisonsWorkCleanly)
    {
        struct DerivedObject final : public GVM::RHI::RefCountedObject
        {
            explicit DerivedObject(eastl::atomic<int> &destructions) : mDestructions(destructions) {}
            ~DerivedObject() override { mDestructions.fetch_add(1, eastl::memory_order_relaxed); }
            eastl::atomic<int> &mDestructions;
        };

        eastl::atomic<int> destructions{0};
        auto *rawA = new DerivedObject(destructions);
        auto *rawB = new DerivedObject(destructions);
        const DerivedObject *constRawA = rawA;
        GVM::RHI::RefCountedObject *baseRawA = rawA;
        const GVM::RHI::RefCountedObject *constBaseRawA = rawA;

        // Converting move construction from ResourceRef<Derived> must transfer ownership and null the source.
        GVM::RHI::ResourceRef<DerivedObject> derivedRef(rawA);
        EXPECT_EQ(rawA->getReferenceCount(), 1);
        GVM::RHI::ResourceRef<GVM::RHI::RefCountedObject> baseRef(eastl::move(derivedRef));
        EXPECT_TRUE(derivedRef.isNull());
        EXPECT_EQ(baseRef.get(), baseRawA);
        EXPECT_EQ(rawA->getReferenceCount(), 1);

        // Converting move construction from eastl::intrusive_ptr<Derived> must also null the source.
        eastl::intrusive_ptr<DerivedObject> intrusiveDerived(rawB);
        EXPECT_EQ(rawB->getReferenceCount(), 1);
        GVM::RHI::ResourceRef<GVM::RHI::RefCountedObject> baseFromIntrusive(eastl::move(intrusiveDerived));
        EXPECT_EQ(intrusiveDerived.get(), nullptr);
        EXPECT_EQ(baseFromIntrusive.get(), rawB);
        EXPECT_EQ(rawB->getReferenceCount(), 1);

        // Raw pointer and const pointer comparisons must resolve unambiguously without ADL conflicts.
        EXPECT_TRUE(baseRef == rawA);
        EXPECT_TRUE(rawA == baseRef);
        EXPECT_FALSE(baseRef != rawA);
        EXPECT_FALSE(rawA != baseRef);
        EXPECT_TRUE(baseRef == constRawA);
        EXPECT_TRUE(constRawA == baseRef);
        EXPECT_TRUE(baseRef == baseRawA);
        EXPECT_TRUE(baseRef == constBaseRawA);
        EXPECT_TRUE(baseRef != rawB);
        EXPECT_TRUE(rawB != baseRef);
        EXPECT_FALSE(baseRef == nullptr);
        EXPECT_FALSE(nullptr == baseRef);
        EXPECT_TRUE(baseRef != nullptr);
        EXPECT_TRUE(nullptr != baseRef);

        // Strict weak ordering via std::less<const void *> must be irreflexive and total for distinct addresses.
        EXPECT_FALSE(baseRef < baseRef);
        EXPECT_NE(baseRef < baseFromIntrusive, baseFromIntrusive < baseRef);

        // Converting move assignment must release previous target and null the moved-from source.
        GVM::RHI::ResourceRef<DerivedObject> derivedRef2(rawB);
        EXPECT_EQ(rawB->getReferenceCount(), 2);
        baseRef = eastl::move(derivedRef2);
        EXPECT_TRUE(derivedRef2.isNull());
        EXPECT_EQ(destructions.load(eastl::memory_order_relaxed), 1);
        EXPECT_EQ(baseRef.get(), rawB);
        EXPECT_EQ(rawB->getReferenceCount(), 2);

        // Raw pointer, nullptr, and empty brace assignment must compile cleanly without ambiguity.
        baseFromIntrusive = {};
        EXPECT_TRUE(baseFromIntrusive.isNull());
        EXPECT_EQ(rawB->getReferenceCount(), 1);
        baseFromIntrusive = static_cast<GVM::RHI::RefCountedObject *>(rawB);
        EXPECT_EQ(baseFromIntrusive.get(), rawB);
        EXPECT_EQ(rawB->getReferenceCount(), 2);
        baseFromIntrusive = nullptr;
        EXPECT_TRUE(baseFromIntrusive.isNull());
        EXPECT_EQ(rawB->getReferenceCount(), 1);
        baseFromIntrusive = static_cast<GVM::RHI::RefCountedObject *>(rawB);
        EXPECT_EQ(baseFromIntrusive.get(), rawB);
        EXPECT_EQ(rawB->getReferenceCount(), 2);

        baseRef.reset();
        baseFromIntrusive.reset();
        EXPECT_EQ(destructions.load(eastl::memory_order_relaxed), 2);
    }
} // namespace
