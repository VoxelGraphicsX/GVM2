# Changelog

All notable changes to GVM are documented in this file.

## [0.1.0] - 2026-12-07

### Highlights

- **Single UGLIR Shader Pipeline**: UGLIR is the sole shader compiler pipeline, directly emitting Metal Shading Language (MSL) and SPIR-V 1.4 without legacy HLSL/DXC dependencies.
- **Zero-Exception Fail-Fast Runtime & Compiler**: `GVMRHI`, `GVMCore`, and `UGLC` are built with `-fno-exceptions` (`JSON_NOEXCEPTION=1`, `SPDLOG_NO_EXCEPTIONS=ON`). Invalid API contracts, out-of-range accesses, device loss, and unsupported stencil operations fail fast via `GVM_REQUIRE` / `GVM_FATAL` rather than silently recovering or throwing exceptions.
- **Compile-Time Resource Access Inference**: UGLC performs lexical-scope and loop fixed-point write-flow analysis (`ArgsWriteScan`) on shader constructor arguments to narrow proven read-only storage buffers and textures automatically.
- **Hardened Shared-Library ABI & Packaging**:
  - Added `<GVMRHI/GVMExport.hpp>` (`GVM_RHI_API`, `GVM_CORE_API`) and default hidden symbol visibility across `GVMRHI`, `GVMCore`, `EASTL`, `volk`, and `spirv-reflect-static`.
  - Promoted `EASTL_Helper` to a shared library so `eastl::gpDefaultAllocator` is shared cleanly across module boundaries, and converted `GVM` to an `INTERFACE` umbrella target.
  - Added `<GVMRHI/GVMVersion.hpp>` (`GVM_VERSION_*`, `GVM_UGLC_ABI_VERSION`) with compile-time ABI verification emitted into every generated `generate_result.hpp`, and `UGLC --version`.
  - Installed SDK now packages `GVM::UGLC`, the Clang 20 resource directory (`lib/clang/20`), required LLVM runtime shared libraries with relocatable RPATH, and `GVMPlugin/` (`imgui_impl_GVM`).
- **Compiler & Backend Reliability Fixes**:
  - Fixed SPIR-V codegen edge cases (null argument-buffer guards, single evaluation of member references, terminated short-circuit/ternary branches, local shadowing with `InputAttachment` preservation) and MSL writable-alias narrowing.
  - Added unified storage texture format tables, write-if-changed codegen outputs, and runtime `xcrun --sdk macosx --find metal` discovery on macOS.
  - Hardened Metal/Vulkan backends (single-pass lifecycle guards, framebuffer/pipeline cache lifecycle, Linux WSI surface support, depth-only scope with fail-fast stencil rejection).
- **Sanitizer & CI Verification**:
  - Enforced `halt_on_error=1` and automated sanitizer diagnostic detection in the Node test runner, deduplicated redundant test targets, added pure-CPU fail-fast death tests, and added Linux CI and macOS ASan+UBSan CI jobs.
  - Reconciled third-party license notices (`marl`, `Vulkan-Loader`, `KosmicKrisp`) and removed stale DXC/cxxopts notices.

### Known Scope Boundaries (v0.1.0)

- Depth-only depth attachments are supported; stencil formats and `TextureAspect::StencilOnly` are not yet supported and fail fast.
- Hull and domain (tessellation) shader stages are not yet supported by UGLIR.
