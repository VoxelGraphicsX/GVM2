#pragma once

#include "UGLIRShaderRoots.hpp"

#include <llvm/ADT/ArrayRef.h>

namespace clang
{
    class ASTContext;
    class VarDecl;
}

namespace UGLC::CodeGen::UGLIR
{
    /** Verifies shader-reachable C++ against UGLIR source restrictions; reports errors directly to Clang DiagnosticsEngine and returns true when clean. */
    bool verifyTranslationUnitForUGLIR(clang::ASTContext &context, llvm::ArrayRef<ShaderClassRoot> roots);

    /** Returns true only for immutable shader constants whose initializer is proven compile-time safe by Clang or a narrow UGL value exception. */
    bool isSafeConstantVarDeclForUGLIR(const clang::VarDecl *varDecl, clang::ASTContext &context);
} // namespace UGLC::CodeGen::UGLIR
