#include "Execution.hpp"
#include "../Private/TaskExecutionState.hpp"
#include <GVMRHI/GVMAssert.hpp>

namespace GVM::Core::Private
{
    ExecutionStatus executionStatus(const eastl::shared_ptr<TaskExecutionState> &state)
    {
        GVM_REQUIRE(state != nullptr, "Execution::status called on a moved-from or null Execution.");
        return state->status();
    }

    eastl::string executionError(const eastl::shared_ptr<TaskExecutionState> &state)
    {
        GVM_REQUIRE(state != nullptr, "Execution::error called on a moved-from or null Execution.");
        return state->error();
    }

    bool waitExecution(const eastl::shared_ptr<TaskExecutionState> &state, uint64_t timeoutNanoseconds)
    {
        GVM_REQUIRE(state != nullptr, "Execution::wait called on a moved-from or null Execution.");
        return state->wait(timeoutNanoseconds);
    }

    void cancelExecution(const eastl::shared_ptr<TaskExecutionState> &state)
    {
        GVM_REQUIRE(state != nullptr, "Execution::cancel called on a moved-from or null Execution.");
        state->cancel();
    }

    eastl::any executionResult(const eastl::shared_ptr<TaskExecutionState> &state)
    {
        GVM_REQUIRE(state != nullptr, "Execution::get called on a moved-from or null Execution.");
        return state->result();
    }
}

template class GVM::Core::Execution<void>;
