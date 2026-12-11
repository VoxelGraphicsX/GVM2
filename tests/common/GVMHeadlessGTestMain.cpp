#include <gtest/gtest.h>
#include "GVMTestCommon.hpp"

int main(int argc, char **argv)
{
    GVM::Tests::configureTestBackendFromArgs(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
