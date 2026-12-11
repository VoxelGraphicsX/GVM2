import path from 'node:path';

function buildFixturePath(sourceDir, fixtureDir, fileName) {
  return path.join(sourceDir, 'tests', 'uglc', 'fixtures', fixtureDir, fileName);
}

function buildHarnessPath(sourceDir, fileName) {
  return path.join(sourceDir, 'tests', 'uglc', 'harnesses', fileName);
}

function createFixtureCase({
  id,
  title,
  group,
  labels,
  fixtureDir,
  sourceFile,
  extraIncludeDirs = [],
  description,
  validates = [],
  watchouts = [],
  timeoutMs = 90_000,
  expectedExitCode = 0,
  skipDebugArtifacts = false,
  uglcArgs = ['--shader-pipeline=uglir'],
  uglcEnv = {},
  initialArtifacts = {},
  hostCompileSteps = [],
  verify
}) {
  return {
    id,
    title,
    group,
    labels,
    kind: 'uglc-fixture',
    fixtureDir,
    sourceFile,
    extraIncludeDirs,
    description,
    validates,
    watchouts,
    timeoutMs,
    expectedExitCode,
    skipDebugArtifacts,
    uglcArgs,
    uglcEnv,
    initialArtifacts,
    hostCompileSteps,
    verify
  };
}

function createHarnessCase({
  id,
  title,
  group,
  labels,
  sourceFile,
  extraSources = [],
  runArgs = [],
  description,
  validates = [],
  watchouts = [],
  timeoutMs = 60_000,
  verify
}) {
  return {
    id,
    title,
    group,
    labels,
    kind: 'host-harness',
    sourceFile,
    extraSources,
    runArgs,
    description,
    validates,
    watchouts,
    timeoutMs,
    verify
  };
}

/** Checks layout rejection and stale-artifact invalidation on UGLIR. */
function createBufferLayoutDiagnosticCase({ id, sourceFile, diagnostic }) {
  return createFixtureCase({
    id, title: `Buffer layout rejection: ${sourceFile} (UGLIR)`,
    group: 'uglir', labels: ['diagnostic', 'layout', 'regression'],
    fixtureDir: 'invalid-buffer-layout', sourceFile,
    uglcArgs: ['--shader-pipeline=uglir'], expectedExitCode: 1,
    initialArtifacts: { 'generate_result.hpp': 'stale success', 'exports.hpp': 'stale exports' },
    description: 'Rejects a Host/shader layout mismatch before publishing usable shader artifacts.',
    verify: async (t) => {
      await t.expectStepOutputContains('uglc', diagnostic, 'The diagnostic must identify the actual layout failure.');
      await t.expectArtifactNotExists('generate_result.hpp', 'A layout failure must invalidate the generated header.');
      await t.expectArtifactNotExists('exports.hpp', 'A layout failure must invalidate stale exports.');
    }
  });
}

/** Exercises the Args frontend contract separately from native ABI execution in later stages. */
function createConstructorArgumentCases() {
  const options = ['--shader-pipeline=uglir', '--emit-argument-contracts-only'];
  const diagnostics = [
    ['indirect-count-prefix', 'InvalidIndirectCountPrefix.hpp', 'requires 4 constructor arguments followed by 4 operation controls'],
    ['indirect-count-buffer', 'InvalidIndirectCountBuffer.hpp', 'indirectCountBuffer must satisfy IsIndirectBuffer'],
    ['indirect-count-maximum', 'InvalidIndirectCountMaximum.hpp', 'operation control maxDrawCount'],
    ['call-type', 'InvalidCallType.hpp', 'must initialize constructor Args1'],
    ['call-count', 'InvalidCallCount.hpp', 'requires 2 constructor arguments followed by 3 operation controls'],
    ['resource-usage', 'InvalidResourceUsage.hpp', 'must initialize constructor Args0'],
    ['numbering', 'InvalidNumbering.hpp', 'must declare Args1; found Args2'],
    ['duplicate', 'InvalidDuplicateAnnotation.hpp', 'multiple Args annotations'],
    ['missing', 'InvalidMissingAnnotation.hpp', 'must declare Args1; annotation is missing'],
    ['unused-pointer', 'InvalidPointerField.hpp', 'unused.owner contains an unsupported pointer'],
    ['reference', 'InvalidReference.hpp', 'cannot use reference types'],
    ['local-reference', 'InvalidLocalReference.hpp', 'local variable "alias" has reference type'],
    ['const-reference', 'InvalidConstReference.hpp', 'local variable "alias" has reference type'],
    ['rvalue-reference', 'InvalidRvalueReference.hpp', 'local variable "alias" has reference type'],
    ['helper-reference', 'InvalidHelperReference.hpp', 'parameter "value" has reference type'],
    ['constructor-reference', 'InvalidConstructorReference.hpp', 'parameter "value" has reference type'],
    ['reference-return', 'InvalidReferenceReturn.hpp', 'return type of "readArgumentReference" has reference type'],
    ['local-pointer', 'InvalidLocalPointer.hpp', 'local variable "address" has raw pointer type'],
    ['helper-pointer', 'InvalidHelperPointer.hpp', 'parameter "value" has raw pointer type'],
    ['pointer-cast', 'InvalidPointerCast.hpp', 'cast type has raw pointer type'],
    ['reference-cast', 'InvalidReferenceCast.hpp', 'cast type has reference type'],
    ['reference-alias', 'InvalidReferenceAlias.hpp', 'type alias "ArgumentReference" has reference type'],
    ['output-argument', 'InvalidOutputArgument.hpp', "no matching function for call to 'writeArgumentOutput'"],
    ['input-output-argument', 'InvalidInputOutputArgument.hpp', 'OUT and INOUT require a modifiable lvalue'],
    ['slot-mix', 'InvalidSlotMix.hpp', 'cannot use Slot annotations'],
    ['derived-state', 'InvalidDerivedState.hpp', 'shader reads creation-only member derived'],
    ['argument-write', 'InvalidArgumentWrite.hpp', 'const-qualified type'],
    ['argument-vector-write', 'InvalidArgumentVectorWrite.hpp', "returns a const value"],
    ['argument-method-write', 'InvalidArgumentMethodWrite.hpp', "function is not marked const"],
    ['argument-vector-increment', 'InvalidArgumentVectorIncrement.hpp', 'returns a const value'],
    ['argument-matrix-write', 'InvalidArgumentMatrixWrite.hpp', 'returns a const value'],
    ['argument-array-write', 'InvalidArgumentArrayWrite.hpp', 'returns a const value'],
    ['argument-handle-replace', 'InvalidArgumentHandleReplace.hpp', "no viable overloaded '='"],
    ['argument-vector-output', 'InvalidArgumentVectorOutput.hpp', 'OUT and INOUT require a modifiable lvalue'],
    ['argument-vector-reference-output', 'InvalidArgumentVectorReferenceOutput.hpp', "no matching function for call to 'writeVectorReferenceOutput'"],
    ['argument-temporary-output', 'InvalidArgumentTemporaryOutput.hpp', 'OUT and INOUT require a modifiable lvalue'],
    ['argument-mutable', 'InvalidArgumentMutable.hpp', 'cannot be a mutable Args field'],
    ['argument-bind-group', 'InvalidArgumentBindGroup.hpp', 'cannot be a BindGroup'],
    ['argument-template-write', 'InvalidArgumentTemplateWrite.hpp', 'returns a const value'],
    ['control-usage', 'InvalidControlUsage.hpp', 'indirectBuffer must satisfy IsIndirectBuffer'],
    ['slot-indirect-buffer', 'InvalidSlotIndirectBuffer.hpp', 'indirectBuffer must satisfy IsIndirectBuffer'],
    ['slot-indirect-count', 'InvalidSlotIndirectCount.hpp', 'requires 0 constructor arguments followed by 3 operation controls'],
    ['slot-indirect-stride', 'InvalidSlotIndirectStride.hpp', 'operation control stride'],
    ['indirect-prefix', 'InvalidArgumentIndirectPrefix.hpp', 'requires 4 constructor arguments followed by 3 operation controls'],
    ['dispatch-indirect-prefix', 'InvalidArgumentDispatchIndirectPrefix.hpp', 'requires 2 constructor arguments followed by 1 operation controls'],
    ['index-format', 'InvalidIndexFormat.hpp', 'operation control indexFormat'],
    ['legacy-call', 'InvalidLegacyCall.hpp', 'require an explicit draw or dispatch'],
    ['create-count', 'InvalidCreateCount.hpp', 'too few arguments'],
    ['erased-receiver', 'InvalidErasedReceiver.hpp', 'require a concrete shader-class receiver'],
    ['interface-compute', 'InvalidInterfaceCompute.hpp', 'constraints not satisfied for class template'],
    ['interface-render', 'InvalidInterfaceRender.hpp', 'constraints not satisfied for class template'],
    ['interface-pixel-local', 'InvalidInterfacePixelLocal.hpp', 'constraints not satisfied for class template'],
    ['erased-indirect', 'InvalidErasedIndirect.hpp', 'require a concrete shader-class receiver'],
    ['attribute-range', 'InvalidAttributeRange.hpp', "unknown attribute 'Args64'"],
    ['mutable-render-set-args', 'InvalidMutableRenderSetArgs.hpp', 'cannot be a mutable RenderSet<T> in Args; declare an immutable UGL::RenderSetView<T> parameter instead'],
    ['multiple-render-sets', 'InvalidMultipleRenderSets.hpp', 'declares multiple RenderSetView parameters; at most one RenderSetView<T> parameter may appear in Args.'],
    ['nested-render-set', 'InvalidNestedRenderSet.hpp', 'cannot nest RenderSetView inside an array or aggregate']
  ];
  return [
    createFixtureCase({
      id: 'constructor-arguments-resource-arrays', title: 'Constructor Args: typed resources and fixed arrays',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ResourceArguments.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Compiles texture views, samplers, buffer arrays, copied handles, and uniform and non-uniform descriptor access.',
      hostCompileSteps: [{ id: 'host-compile-resource-args', title: 'Compile native resource Args output',
        sourceText: '#include "__GENERATED_HEADER__"\nstatic_assert(std::is_same_v<decltype(ResourceArgumentPayload::images), std::array<GVM::RHI::TextureView, 2>>);\nstatic_assert(std::is_same_v<decltype(ResourceArgumentPayload::outputs), std::array<GVM::RHI::BufferRange, 2>>);\nint main() { return 0; }\n', expectedExitCode: 0 }],
      /** Checks that the same logical inputs receive distinct native image and buffer encodings. */
      verify: async (t) => {
        const varying = await t.readArtifact('spv/ResourceArgumentCompute.spvasm');
        const uniform = await t.readArtifact('spv/ResourceArgumentUniformCompute.spvasm');
        t.recordCheck('Invocation-varying image selections request non-uniform descriptor indexing.',
          varying.includes('SampledImageArrayNonUniformIndexing') && varying.includes('NonUniform'), varying.slice(0, 700));
        t.recordCheck('Root-uniform image selections retain the core dynamic-indexing path.',
          uniform.includes('SampledImageArrayDynamicIndexing') && !uniform.includes('NonUniform'), uniform.slice(0, 700));
        for (const shader of ['ResourceArgumentUniformCompute', 'ResourceArgumentTopLevelArrays'])
        {
          const dumpText = await t.readArtifact(`uglir/${shader}.uglir.txt`);
          const resourceLines = dumpText.split('\n').filter(line => line.trimStart().startsWith('resource '));
          t.recordCheck(`${shader} retains compute visibility for every reachable top-level array resource.`,
            resourceLines.length > 0 && resourceLines.every(line => line.includes(' stages compute')),
            resourceLines.join('\n'));
        }
        await t.expectArtifactExists('msl/ResourceArgumentCompute.msl', 'Metal uses directly encoded resource identifiers.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-metal-native-template', title: 'Constructor Args: native values and templates',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstArgumentFrontend.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Generates required C++ constructors, concrete execution signatures and Metal and Vulkan roots for ordinary and template inputs.',
      hostCompileSteps: [{id: 'host-compile-native-args', title: 'Compile native constructor Args output',
        sourceText: '#include "__GENERATED_HEADER__"\nstatic_assert(!std::is_default_constructible_v<ConstArgumentFrontend>);\nint main() { return 0; }\n', expectedExitCode: 0}],
      /** Confirms native output includes both implemented Metal and Vulkan argument ABIs. */
      verify: async (t) => {
        await t.expectArtifactExists('msl', 'Native Args produces Metal shader output.');
        await t.expectArtifactExists('spv', 'Native Args produces the Vulkan BDA shader output.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-large-values', title: 'Constructor Args: value layouts above the inline limit use heap storage',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'LargeValueArguments.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Emits heap-allocated Args value capture for snapshots larger than the 4 KiB inline buffer.',
      hostCompileSteps: [{ id: 'host-compile-large-values', title: 'Compile the heap-backed Args capture header',
        sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n', expectedExitCode: 0 }],
      /** Confirms large value layouts select the vector-backed capture path. */
      verify: async (t) => {
        await t.expectFileContains('generate_result.hpp', 'eastl::vector<uint8_t> __ugl_values(4176, 0);',
          'Value layouts larger than 4 KiB must use the heap-allocated capture path.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-metal-root-index', title: 'Constructor Args: Metal root index uses the fixed buffer table',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'VertexInputRootIndex.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Emits the fixed Metal Args root buffer index into the vertex and compute MSL while host layouts stay backend-neutral.',
      hostCompileSteps: [{ id: 'host-compile-root-index', title: 'Compile the fixed-index Args output',
        sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n', expectedExitCode: 0 }],
      /** Checks that generated host layouts carry no Metal-specific index and both entry kinds bind Args at buffer(8). */
      verify: async (t) => {
        await t.expectFileNotContains('generate_result.hpp', 'metalRootBufferIndex',
          'Generated host layouts must not carry a Metal-specific Args root index.');
        await t.expectFileContains('msl/RootIndexVertexMesh__vertex.msl', '__ugl_args [[buffer(8)]]',
          'The vertex MSL binds __ugl_args at the fixed Metal Args root index.');
        await t.expectFileContains('msl/RootIndexCompute.msl', '__ugl_args [[buffer(8)]]',
          'The compute MSL binds __ugl_args at the same fixed Metal Args root index.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-access-narrowing', title: 'Constructor Args: unwritten resources narrow to read-only',
      group: 'uglir', labels: ['args', 'positive', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'AccessNarrowing.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Narrows declared writable Args resources that no shader entry writes.',
      /** Checks buffer, storage-texture, and helper-call narrowing outcomes in the generated layouts. */
      verify: async (t) => {
        await t.expectFileContainsInOrder('generate_result.hpp',
          ['AccessNarrowingBuffersPipelineLayout', 'BufferBindingType::ReadOnlyStorage', 'BufferBindingType::Storage,'],
          'The unwritten input narrows to read-only while the written output stays writable.');
        await t.expectFileContainsInOrder('generate_result.hpp',
          ['AccessNarrowingTexturesPipelineLayout', 'StorageTextureAccess::ReadOnly', 'StorageTextureAccess::ReadWrite'],
          'The unwritten source texture narrows to read-only while the destination stays writable.');
        await t.expectFileContainsInOrder('generate_result.hpp',
          ['AccessNarrowingHelperPipelineLayout', 'BufferBindingType::Storage,'],
          'A buffer written through a helper keeps its writable layout binding.');
        await t.expectFileContains('uglir/AccessNarrowingBuffers.uglir.txt', 'resource "input" kind storage_buffer set 0 binding 0 access read',
          'UGLIR reflection records the narrowed read access.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-metal-invalid-buffer-layout', title: 'Constructor Args: native buffer element ABI remains enforced',
      group: 'uglir', labels: ['args', 'negative', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'InvalidArgumentBufferLayout.hpp', uglcArgs: ['--shader-pipeline=uglir'], expectedExitCode: 1,
      description: 'Rejects incompatible Metal buffer strides using the existing uniform and storage layout validator.',
      /** Checks that the native Args path reports the original buffer layout diagnostic. */
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'MSL/Metal', 'Native Args validates buffer element ABI.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-const-resources', title: 'Constructor Args: const inputs preserve writable resource contents',
      group: 'uglir', labels: ['args', 'contract', 'positive', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstArgumentResources.hpp', uglcArgs: options,
      description: 'Preserves RW buffer, texture, atomic, and uniform access through readonly structures and local copies.',
      /** Checks that the readonly input remains visible after resource-only member calls. */
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        const contract = output.classes.find(entry => entry.class === 'ConstArgumentResources');
        t.recordCheck('The material input is used without changing ordinary constructor types.',
          JSON.stringify(contract?.entries[0].arguments) === '[0]', JSON.stringify(contract?.entries));
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-const-isolation', title: 'Constructor Args: shader const views do not change host declarations',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstArgumentFrontendIsolation.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Parses an unused Args template in both frontends while compiling a native zero-argument control shader.',
      hostCompileSteps: [{
        id: 'host-compile-include-only', title: 'Compile the native frontend isolation header',
        sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n', expectedExitCode: 0
      }],
      /** Confirms that frontend isolation preserves native generation on the existing ABI. */
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Native host generation survives shader-only const qualification.');
        await t.expectArtifactExists('msl', 'The native control shader retains Metal output.');
        await t.expectArtifactExists('spv', 'The native control shader retains Vulkan output.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-const-canonical', title: 'Constructor Args: top-level const preserves by-value signature types',
      group: 'uglir', labels: ['args', 'contract', 'positive', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstQualifiedConstructorArguments.hpp', uglcArgs: options,
      description: 'Normalizes explicit top-level const according to C++ by-value function type rules.',
      /** Verifies matching constructor and operation prefixes after canonical const normalization. */
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        const contract = output.classes.find(entry => entry.class === 'ConstQualifiedConstructorArguments');
        t.recordCheck('Top-level qualifiers do not change the by-value argument contract.',
          contract?.parameters.length === 2 && contract.parameters.every(parameter => !parameter.type.startsWith('const ')) &&
          contract.operations[0].parameters.slice(0, 2).every((parameter, index) => parameter.type === contract.parameters[index].type),
          JSON.stringify(contract?.parameters));
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-const-frontend', title: 'Constructor Args: Clang checks const inputs before lowering',
      group: 'uglir', labels: ['args', 'contract', 'positive', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstArgumentFrontend.hpp', uglcArgs: options,
      description: 'Checks early const fields, local value copies, and template substitution without changing the public argument types.',
      /** Verifies that shader-only const qualification does not enter the exported by-value contract. */
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        const plain = output.classes.find(entry => entry.class === 'ConstArgumentFrontend');
        const specialized = output.classes.find(entry => entry.class.startsWith('ConstArgumentTemplate'));
        t.recordCheck('Both concrete inputs retain their ordinary canonical value types.',
          plain?.parameters.length === 2 && Boolean(specialized) &&
          plain.parameters.every(parameter => !parameter.type.startsWith('const ')), JSON.stringify(plain?.parameters));
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-slot-indirect-contract', title: 'Slot indirect calls preserve the constructor binding model',
      group: 'uglir', labels: ['args', 'contract', 'positive', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'SlotIndirectContractCalls.hpp', uglcArgs: options,
      description: 'Checks that sizeof, size_t lvalues, and buffer ranges do not turn Slot receivers into Args classes.',
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        t.recordCheck('Slot classes do not acquire constructor Args contracts from overload resolution.',
          output.classes.length === 0, JSON.stringify(output.classes));
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-slot-indirect-native', title: 'Slot indirect calls retain native host and shader generation',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'SlotIndirectCalls.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Compiles the existing indirect draw API with normal C++ control conversions and no Args ABI.',
      hostCompileSteps: [{
        id: 'host-compile-include-only', title: 'Compile the generated Slot indirect call header',
        sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n', expectedExitCode: 0
      }],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Slot calls retain native host output.');
        await t.expectFileContains('generate_result.hpp', 'drawIndirect', 'Indirect draw calls remain in generated host code.');
        await t.expectArtifactExists('msl', 'Slot shaders retain Metal generation.');
        await t.expectArtifactExists('spv', 'Slot shaders retain Vulkan generation.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-output-modes', title: 'Constructor Args: explicit output modes retain invocation-local writes',
      group: 'uglir', labels: ['args', 'contract', 'positive'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstructorArgumentOutputModes.hpp', uglcArgs: options,
      description: 'Preserves OUT and INOUT parameters while rejecting ordinary references and retaining writable resource contents.',
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        const contract = output.classes.find(entry => entry.class === 'ConstructorArgumentOutputModes');
        t.recordCheck('Output modes on a local copy preserve the complete input use set.',
          JSON.stringify(contract?.entries[0].arguments) === '[0,1]', JSON.stringify(contract?.entries));
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-maximum', title: 'Constructor Args: the 64-argument boundary preserves Args63',
      group: 'uglir', labels: ['args', 'contract', 'positive'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstructorArgumentsMaximum.hpp', uglcArgs: options,
      description: 'Validates the highest supported argument attribute and the constructor macro count boundary.',
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        const contract = output.classes.find(entry => entry.class === 'MaximumArguments');
        t.recordCheck('All 64 constructor positions are preserved before dispatch controls.',
          contract?.parameters.length === 64 && contract?.parameters[63].index === 63 &&
          contract?.operations[0].parameters.length === 67 && JSON.stringify(contract?.entries[0].arguments) === '[0,63]',
          JSON.stringify(contract?.entries));
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-contract', title: 'Constructor Args: recursive class contract and all execution signatures',
      group: 'uglir', labels: ['args', 'contract', 'positive'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstructorArguments.hpp', uglcArgs: options,
      description: 'Validates complete constructor prefixes, lawful resource-view conversions, unused template records, and class-wide entry use.',
      initialArtifacts: { 'generate_result.hpp': 'stale native artifact', 'constructor-arguments.json': 'stale contract' },
      verify: async (t) => {
        const output = JSON.parse(await t.readArtifact('constructor-arguments.json'));
        const mesh = output.classes.find(contract => contract.class === 'ArgumentMesh');
        const compute = output.classes.find(contract => contract.class === 'ArgumentCompute');
        const zero = output.classes.find(contract => contract.class === 'ArgumentZero');
        const specialized = output.classes.find(contract => contract.class.startsWith('ArgumentTemplate'));
        t.recordCheck('Analysis exports logical contracts and does not claim native ABI support.',
          output.version === 1 && output.nativeAbiImplemented === false && Boolean(mesh && compute && zero), JSON.stringify(output.classes.map(c => c.class)));
        if (mesh) {
          t.recordCheck('Every graphics signature preserves all four constructor parameters.',
            mesh.parameters.length === 4 && mesh.operations.length === 6 && mesh.operations.every(op => op.argumentCount === 4 &&
              op.parameters.slice(0, 4).every((p, i) => p.type === mesh.parameters[i].type)), JSON.stringify(mesh.operations));
          const vertex = mesh.entries.find(entry => entry.name === 'vertex');
          const fragment = mesh.entries.find(entry => entry.name === 'fragment');
          t.recordCheck('Graphics entries keep different use sets within one complete class contract.',
            JSON.stringify(vertex?.arguments) === '[0,1]' && JSON.stringify(fragment?.arguments) === '[2]', JSON.stringify(mesh.entries));
          t.recordCheck('Unused concrete template fields are still completed and exported.',
            mesh.parameters[3].fields[0].arrayCount === 2 && mesh.parameters[3].fields[0].fields[0].bits === 32,
            JSON.stringify(mesh.parameters[3]));
          const material = mesh.parameters[2];
          t.recordCheck('A record resource array, buffer, and sampler use recursive resource fields.',
            material.fields[0].arrayCount === 2 && material.fields[0].fields[0].resourceKind !== 0 &&
            material.fields[2].resourceKind !== 0, JSON.stringify(material));
          t.recordCheck('Logical fields are exported without claiming native offsets.',
            mesh.parameters.every(p => !Object.hasOwn(p, 'offset')), JSON.stringify(mesh.parameters));
        }
        if (compute && zero) {
          t.recordCheck('Dispatch has the complete prefix followed by three thread-count controls.',
            compute.operations[0].parameters.length === 5 && zero.parameters.length === 0 && zero.operations[0].parameters.length === 3,
            JSON.stringify(compute.operations));
        }
        t.recordCheck('A concrete shader template exports a completed value contract.',
          specialized?.parameters[0].bits === 32 && specialized?.entries[0].arguments[0] === 0,
          JSON.stringify(specialized));
        const pixel = output.classes.find(contract => contract.class === 'ArgumentPixel');
        t.recordCheck('PixelLocal draw has the same constructor prefix and no operation controls.',
          pixel?.parameters.length === 1 && pixel?.operations[0].parameters.length === 1 &&
          pixel?.entries[0].name === 'pixel' && pixel?.entries[0].arguments[0] === 0, JSON.stringify(pixel));
        await t.expectArtifactNotExists('generate_result.hpp', 'Contract analysis invalidates stale native host code.');
        await t.expectArtifactNotExists('exports.hpp', 'Contract analysis does not publish native exports.');
        await t.expectArtifactNotExists('msl', 'Contract analysis does not publish MSL.');
        await t.expectArtifactNotExists('spv', 'Contract analysis does not publish SPIR-V.');
      }
    }),
    ...diagnostics.map(([id, sourceFile, diagnostic]) => createFixtureCase({
      id: `constructor-arguments-invalid-${id}`, title: `Constructor Args rejection: ${id}`,
      group: 'uglir', labels: ['args', 'contract', 'diagnostic'], fixtureDir: 'constructor-arguments', sourceFile,
      uglcArgs: options, expectedExitCode: 1,
      description: 'Rejects an invalid constructor contract or execution call before publishing analysis or native artifacts.',
      initialArtifacts: { 'constructor-arguments.json': 'stale contract', 'generate_result.hpp': 'stale native artifact' },
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', diagnostic, 'The error identifies the violated constructor or operation contract.');
        await t.expectArtifactNotExists('constructor-arguments.json', 'Failed analysis invalidates stale contracts.');
        await t.expectArtifactNotExists('generate_result.hpp', 'Failed analysis invalidates stale native artifacts.');
      }
    })),
    createFixtureCase({
      id: 'constructor-arguments-invalid-multiple-diagnostics', title: 'Constructor Args rejection: reports independent errors in one run',
      group: 'uglir', labels: ['args', 'contract', 'diagnostic'], fixtureDir: 'constructor-arguments',
      sourceFile: 'InvalidMultipleDiagnostics.hpp', uglcArgs: options, expectedExitCode: 1,
      description: 'Reports independent contract and call-site errors across classes before failing the run.',
      /** Verifies that two class errors and one call-site error are all diagnosed. */
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'must declare Args1; annotation is missing.',
          'The first class contract error is diagnosed.');
        await t.expectStepOutputContains('uglc', 'multiple Args annotations on one declaration.',
          'The second class contract error is diagnosed.');
        await t.expectStepOutputContains('uglc', 'requires 1 constructor arguments followed by 3 operation controls',
          'The independent call-site error is diagnosed.');
        await t.expectArtifactNotExists('constructor-arguments.json', 'Failed analysis invalidates stale contracts.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-invalid-attribute-range-native', title: 'Constructor Args: native compilation rejects Args64',
      group: 'uglir', labels: ['args', 'diagnostic', 'regression'], fixtureDir: 'constructor-arguments',
      sourceFile: 'InvalidAttributeRange.hpp', uglcArgs: ['--shader-pipeline=uglir'], expectedExitCode: 1,
      description: 'Rejects an unknown Args attribute during native compilation and invalidates stale host and shader artifacts.',
      initialArtifacts: {
        'generate_result.hpp': 'stale native artifact', 'exports.hpp': 'stale exports',
        'constructor-arguments.json': 'stale contract', 'shader-compilation.json': 'stale compilation',
        'msl/stale.metal': 'stale Metal shader', 'spv/stale.spv': 'stale SPIR-V shader'
      },
      /** Verifies that native rejection clears all seeded host, contract, and shader artifacts. */
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', "error: unknown attribute 'Args64'", 'Unknown Args attributes must be compilation errors on the native path.');
        await t.expectArtifactNotExists('generate_result.hpp', 'Rejected attributes invalidate stale native host code.');
        await t.expectArtifactNotExists('exports.hpp', 'Rejected attributes invalidate stale exports.');
        await t.expectArtifactNotExists('constructor-arguments.json', 'Rejected attributes invalidate stale constructor contracts.');
        await t.expectArtifactNotExists('shader-compilation.json', 'Rejected attributes invalidate stale compilation manifests.');
        await t.expectArtifactNotExists('msl', 'Rejected attributes invalidate stale Metal shaders.');
        await t.expectArtifactNotExists('spv', 'Rejected attributes invalidate stale SPIR-V shaders.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-native-operations', title: 'Constructor Args: native indexed, indirect, and PixelLocal operation contracts',
      group: 'uglir', labels: ['args', 'positive', 'regression', 'host-compile'], fixtureDir: 'constructor-arguments',
      sourceFile: 'ConstructorArguments.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Generates complete operation signatures and native shader arguments with Legacy disabled.',
      hostCompileSteps: [{ id: 'host-compile-native-operations', title: 'Compile native operation signatures',
        sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n', expectedExitCode: 0 }],
      /** Checks that every operation retains the constructor prefix and that PixelLocal tasks retain their phase contract. */
      verify: async (t) => {
        const host = await t.readArtifact('generate_result.hpp');
        t.recordCheck('Indexed and indirect operations record control resources into the pass independently of shader Args.',
          host.includes('__ugl_pass->setIndexBuffer(__ugl_indexBuffer, __ugl_indexFormat);') &&
          host.includes('__ugl_pass->drawIndexed(__ugl_indexCount, __ugl_instanceCount, __ugl_firstIndex, __ugl_baseVertex, __ugl_firstInstance);') &&
          host.includes('__ugl_pass->dispatchWorkgroupsIndirect(__ugl_indirectBuffer);') &&
          host.includes('__ugl_pass->drawIndirect(__ugl_indirectBuffer, __ugl_indirectCommandCount, __ugl_stride);') &&
          host.includes('__ugl_pass->drawIndexedIndirect(__ugl_indirectBuffer, __ugl_indirectCommandCount, __ugl_stride);') &&
          host.includes('__ugl_pass->drawIndirectCount(__ugl_indirectBuffer, __ugl_indirectCountBuffer, __ugl_maxDrawCount, __ugl_stride);') &&
          host.includes('__ugl_pass->drawIndexedIndirectCount(__ugl_indirectBuffer, __ugl_indirectCountBuffer, __ugl_maxDrawCount, __ugl_stride);') &&
          !host.includes('__ugl_record') &&
          !host.includes('Private::capture') &&
          !host.includes('__ugl_descriptor.indexBuffer') &&
          !host.includes('__ugl_descriptor.indirectBuffer') &&
          !host.includes('__ugl_descriptor.indirectCountBuffer') &&
          host.includes('uint32_t __ugl_maxDrawCount, uint32_t __ugl_stride = 0'),
          'Native operations record explicit inputs through the RHI encoder inside Core tasks without ownership in public RHI ranges.');
        t.recordCheck('PixelLocal draw retains its phase requirement and records drawPixels.',
          host.includes('phaseRequirement = GVM::Core::RenderPassPhaseRequirement::PixelLocalOnly') && host.includes('drawPixels();'),
          'PixelLocal arguments retain ordinary phase semantics.');
        await t.expectArtifactExists('msl', 'Native Args emits Metal shader output.');
        await t.expectArtifactExists('spv', 'Native Args emits Vulkan shader output.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-render-set-graph',
      title: 'Constructor Args: pure-Args RenderSetView<T> BDA/bindless ABI and in-graph TaskGraph lowering',
      group: 'uglir',
      labels: ['args', 'positive', 'render-set', 'task-graph', 'host-compile'],
      fixtureDir: 'constructor-arguments',
      sourceFile: 'RenderSetArguments.hpp',
      uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Compiles [[Args0]] RenderSetView<T> over pure Args BDA/bindless slots, explicit VB/IB bindings, Uint16/Uint32 index validation, and RenderSet::prepareUpdate() -> computePass/blitPass -> RenderSetView<T>.',
      hostCompileSteps: [{
        id: 'host-compile-render-set-args',
        title: 'Compile generated RenderSetView Args and TaskGraph C++ header',
        sourceText: [
          '#include "__GENERATED_HEADER__"',
          '#include <type_traits>',
          'static_assert(GeometryArgsRenderSet::UGLHasVertexBuffer && GeometryArgsRenderSet::UGLHasIndexBuffer);',
          'static_assert(Uint16GeometryArgsRenderSet::UGLHasVertexBuffer && Uint16GeometryArgsRenderSet::UGLHasIndexBuffer);',
          'static_assert(std::is_same_v<decltype(RenderSetTemplateBox<GeometryArgsRenderSet>::set), eastl::intrusive_ptr<GeometryArgsRenderSet>>);',
          'static_assert(std::is_same_v<decltype(RenderSetTemplateBox<GeometryArgsRenderSet>::view), GVM::Core::RenderSetView<GeometryArgsRenderSet>>);',
          'static_assert(GVM::Core::Private::containsNonExportableGraphResources<RenderSetTemplateBox<GeometryArgsRenderSet>>);',
          'int main() { return 0; }',
          ''
        ].join('\n'),
        expectedExitCode: 0
      }],
      verify: async (t) => {
        const host = await t.readArtifact('generate_result.hpp');
        const cullMsl = await t.readArtifact('msl/RenderSetArgsCullCompute.msl');
        const cullRawSpv = await t.readArtifact('spv/RenderSetArgsCullCompute.raw.spvasm');
        t.recordCheck('MSL binds pure UGLArgs at [[buffer(8)]] without hybrid BindGroup [[buffer(0)]].',
          !cullMsl.includes('[[buffer(0)]]') && cullMsl.includes('__ugl_args [[buffer(8)]]'),
          'Expected pure UGLArgs root buffer 8 without BindGroup 0 in MSL.');
        const descriptorSetByVar = new Map();
        const bindingByVar = new Map();
        for (const line of cullRawSpv.split('\n')) {
          const setMatch = line.match(/^\s*OpDecorate\s+(%\S+)\s+DescriptorSet\s+(\d+)\s*$/);
          if (setMatch) {
            descriptorSetByVar.set(setMatch[1], Number(setMatch[2]));
          }
          const bindingMatch = line.match(/^\s*OpDecorate\s+(%\S+)\s+Binding\s+(\d+)\s*$/);
          if (bindingMatch) {
            bindingByVar.set(bindingMatch[1], Number(bindingMatch[2]));
          }
        }
        const set0Bindings = new Set();
        const otherSets = new Set();
        for (const [varId, setIndex] of descriptorSetByVar.entries()) {
          const bindingIndex = bindingByVar.get(varId);
          if (bindingIndex === undefined) {
            continue;
          }
          if (setIndex === 0) {
            set0Bindings.add(bindingIndex);
          } else {
            otherSets.add(`${setIndex}:${bindingIndex}`);
          }
        }
        t.recordCheck('SPIR-V places VKArgumentTable alone in DescriptorSet 0 (bindings 0 and 2) and uses BDA for all RenderSetView buffers.',
          otherSets.size === 0 && set0Bindings.size === 2 && set0Bindings.has(0) && set0Bindings.has(2),
          `set0=[${[...set0Bindings].sort((a, b) => a - b).join(',')}], other=[${[...otherSets].join(',')}]`);
        t.recordCheck('Host shader generation encodes pure Args BDA/bindless-handle buffer slots, usesBindlessResourceTable, and avoids per-slot texture views, setBindGroup, or implicit VB/IB.',
          host.includes('geometry.appendPassReadAccesses(__ugl_task.resources);') &&
          host.includes('geometry.accessBoundsBufferRange()') &&
          host.includes('geometry.componentBindlessHandleBufferRange(') &&
          host.includes('.usesBindlessResourceTable = true') &&
          !host.includes('geometry.componentTextureView(') &&
          !host.includes('__ugl_pass->setBindGroup(') &&
          !host.includes('geometry.getVertexBuffer()') &&
          !host.includes('geometry.getIndexBuffer()') &&
          host.includes('__ugl_pass->setIndexBuffer(__ugl_indexBuffer, __ugl_indexFormat);'),
          'Expected pure Args RenderSetView O(1) bindless handle-buffer encoding without componentTextureView, setBindGroup, or implicit VB/IB.');
      }
    }),
    createFixtureCase({
      id: 'constructor-arguments-invalid-render-set-index-element',
      title: 'Constructor Args: RenderSet rejects invalid [[RenderSetIndexBuffer]] element types',
      group: 'uglir',
      labels: ['args', 'diagnostic', 'render-set', 'regression'],
      fixtureDir: 'constructor-arguments',
      sourceFile: 'InvalidRenderSetIndexElement.hpp',
      uglcArgs: ['--shader-pipeline=uglir'],
      expectedExitCode: 1,
      initialArtifacts: { 'generate_result.hpp': 'stale native artifact', 'exports.hpp': 'stale exports' },
      description: 'Rejects a RenderSet whose [[RenderSetIndexBuffer]] component does not use a 16-bit or 32-bit unsigned integer element type.',
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'must use a 16-bit or 32-bit unsigned integer element type (Uint16 / Uint32)',
          'Invalid RenderSetIndexBuffer element types must fail codegen explicitly.');
        await t.expectArtifactNotExists('generate_result.hpp', 'Failed RenderSet codegen invalidates stale generated header.');
        await t.expectArtifactNotExists('exports.hpp', 'Failed RenderSet codegen invalidates stale exports.');
      }
    })
  ];
}

/** Creates an UGLIR verifier fixture that must fail with a specific source-bound diagnostic feature. */
function createExperimentalUglirDiagnosticCase({
  id,
  title,
  fixtureDir,
  sourceFile,
  feature,
  expectedOutputs = []
}) {
  return createFixtureCase({
    id,
    title,
    group: 'uglir',
    labels: ['uglir', 'uglir', 'verifier', 'diagnostic'],
    fixtureDir,
    sourceFile,
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 1,
    description: 'Runs the UGLIR verifier against a shader fixture that intentionally crosses one unsupported source-language boundary.',
    validates: [
      `The verifier reports the unsupported feature category: ${feature}.`,
      'The diagnostic is emitted by the UGLIR verifier path instead of the legacy shader emitters.'
    ],
    verify: async (t) => {
      await t.expectStepOutputContains('uglc', 'UGLIR verifier:', 'Diagnostic output should come from the UGLIR verifier.');
      await t.expectStepOutputContains('uglc', feature, `Diagnostic output should name the unsupported feature "${feature}".`);
      for (const expectedOutput of expectedOutputs) {
        await t.expectStepOutputContains('uglc', expectedOutput, `Diagnostic output should contain "${expectedOutput}".`);
      }
      await t.expectArtifactNotExists('generate_result.hpp', 'Verifier failures should not write the generated host artifact.');
      await t.expectArtifactNotExists('msl', 'Verifier failures should not write experimental MSL debug artifacts.');
      await t.expectArtifactNotExists('hlsl', 'Verifier failures should not write experimental HLSL debug artifacts.');
      await t.expectArtifactNotExists('spv', 'Verifier failures should not write experimental direct SPIR-V debug artifacts.');
    }
  });
}

/** Creates an UGLIR fixture that must reach the direct SPIR-V writer and fail there without using DXC fallback. */
function createExperimentalUglirSPIRVEmitterDiagnosticCase() {
  return createFixtureCase({
    id: 'experimental-uglir-invalid-spirv-binary-operator',
    title: 'Experimental UGLIR SPIR-V emitter: unsupported binary operator is rejected',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'spirv', 'diagnostic'],
    fixtureDir: 'experimental-uglir-invalid-spirv-float-literal',
    sourceFile: 'ExperimentalUGLIRInvalidSPIRVFloatLiteral.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 1,
    description: 'Runs a compute shader that passes the experimental verifier and lowering stages, then fails at the Phase-6 direct SPIR-V writer boundary.',
    validates: [
      'The diagnostic is emitted by the direct UGLIR SPIR-V emitter rather than by verifier or lowering.',
      'The experimental path does not fall back to the legacy HLSL-to-DXC SPIR-V path.'
    ],
    verify: async (t) => {
      await t.expectStepOutputContains('uglc', 'UGLIR SPIR-V emitter:', 'Diagnostic output should come from the direct SPIR-V writer.');
      await t.expectStepOutputContains('uglc', 'unsupported binary operator', 'Diagnostic output should name the unsupported SPIR-V expression lowering.');
      await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'Experimental direct SPIR-V failures should not be reported as DXC failures.');
      await t.expectArtifactNotExists('generate_result.hpp', 'SPIR-V emitter failures should not write the generated host artifact.');
      await t.expectArtifactNotExists('spv', 'SPIR-V emitter failures should not write direct SPIR-V debug artifacts.');
    }
  });
}

/** Creates an UGLIR fixture that reads a UniformBuffer through experimental MSL and direct SPIR-V. */
function createExperimentalUglirUniformBufferComputeCase() {
  return createFixtureCase({
    id: 'experimental-uglir-uniform-buffer-compute',
    title: 'Experimental UGLIR shader pipeline: uniform buffer compute artifact',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'uniform-buffer', 'msl', 'spirv', 'positive'],
    fixtureDir: 'experimental-uglir-uniform-buffer-compute',
    sourceFile: 'ExperimentalUGLIRUniformBufferCompute.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs a compute shader that reads UniformBuffer<T> data and writes a storage output through the UGLIR MSL and direct SPIR-V path.',
    validates: [
      'UniformBuffer<T> is no longer rejected by the Phase-10 preflight boundary.',
      'The direct SPIR-V writer emits a Uniform storage-class Block with descriptor decorations.',
      'Uniform field reads lower to OpAccessChain plus OpLoad rather than falling back to DXC.'
    ],
    verify: async (t) => {
      await t.expectStepOutputNotContains('uglc', 'UniformBuffer resources are not supported', 'UniformBuffer should no longer be rejected by the direct SPIR-V preflight pass.');
      await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'Experimental direct SPIR-V path should not report DXC failures.');
      await t.expectArtifactExists('generate_result.hpp', 'UniformBuffer fixture should write the generated host artifact.');
      await t.expectArtifactExists('uglir/ExperimentalUGLIRUniformBufferComputePass.uglir.txt', 'UniformBuffer fixture should write the UGLIR text dump.');
      await t.expectArtifactExists('msl/ExperimentalUGLIRUniformBufferComputePass.msl', 'UniformBuffer fixture should write the MSL debug source.');
      await t.expectArtifactNotExists('hlsl', 'Experimental UGLIR no longer writes HLSL debug source.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRUniformBufferComputePass.spvasm', 'UniformBuffer fixture should write direct SPIR-V disassembly.');
      await t.expectFileContains('uglir/ExperimentalUGLIRUniformBufferComputePass.uglir.txt', 'resource "bindGroup.params" kind uniform_buffer set 0 binding 0', 'UGLIR reflection should classify the params resource as a uniform buffer.');
      await t.expectFileContains('uglir/ExperimentalUGLIRUniformBufferComputePass.uglir.txt', 'field "addend" type "u32" semantic "" location 0 offset 0', 'UGLIR type dump should preserve the host-layout field offset.');
      await t.expectFileContains('msl/ExperimentalUGLIRUniformBufferComputePass.msl', 'constant ExperimentalUGLIRUniformBufferComputeParams* params [[id(0)]]', 'MSL should bind the uniform payload inside the bind-group argument buffer.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.raw.spvasm', 'OpDecorate %UniformBlock_ExperimentalUGLIRUniformBufferComputeParams Block', 'SPIR-V should decorate the resource wrapper as a Block.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.raw.spvasm', 'OpVariable %_ptr_Uniform_UniformBlock_ExperimentalUGLIRUniformBufferComputeParams Uniform', 'SPIR-V should declare the uniform resource in Uniform storage class.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.raw.spvasm', 'OpDecorate %bindGroup_params DescriptorSet 0', 'SPIR-V should decorate the uniform descriptor set.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.raw.spvasm', 'OpDecorate %bindGroup_params Binding 0', 'SPIR-V should decorate the uniform binding.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.raw.spvasm', 'OpAccessChain %_ptr_Uniform_uint %bindGroup_params %uint_0', 'SPIR-V should access the uniform field through the Uniform block.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.spvasm', 'OpLoad %uint', 'SPIR-V should load the uniform field before arithmetic.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.spvasm', 'OpIAdd %uint', 'SPIR-V should add the uniform value to the literal.');
      await t.expectFileContains('spv/ExperimentalUGLIRUniformBufferComputePass.spvasm', 'OpStore', 'SPIR-V should store the computed value to the writable storage buffer.');
    }
  });
}

/** Creates an UGLIR fixture that validates scalar/vector UniformBuffer payload support. */
function createExperimentalUglirInvalidUniformScalarCase() {
  return createFixtureCase({
    id: 'experimental-uglir-invalid-uniform-scalar',
    title: 'Experimental UGLIR SPIR-V emitter: scalar uniform payload is block-wrapped',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'uniform-buffer', 'spirv', 'positive'],
    fixtureDir: 'experimental-uglir-invalid-uniform-scalar',
    sourceFile: 'ExperimentalUGLIRInvalidUniformScalar.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Confirms the direct SPIR-V backend wraps a scalar/vector UniformBuffer<T> payload in a valid Uniform block.',
    validates: [
      'The scalar/vector uniform payload is reflected as a uniform buffer.',
      'The generated SPIR-V uses Uniform storage, a Block decoration, and an access-chain load.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('generate_result.hpp', 'Scalar/vector uniform fixture should generate successfully.');
      await t.expectArtifactNotExists('hlsl', 'Experimental UGLIR should not write HLSL debug artifacts.');
      await t.expectFileContains('uglir/ExperimentalUGLIRInvalidUniformScalarPass.uglir.txt', 'resource "bindGroup.params" kind uniform_buffer set 0 binding 0', 'UGLIR reflection should classify the vector payload as a uniform buffer.');
      await t.expectFileContains('spv/ExperimentalUGLIRInvalidUniformScalarPass.spvasm', 'Block', 'SPIR-V should decorate the wrapped scalar/vector uniform payload as a Block.');
      await t.expectFileContains('spv/ExperimentalUGLIRInvalidUniformScalarPass.spvasm', 'Uniform', 'SPIR-V should use Uniform storage for the scalar/vector payload.');
      await t.expectFileContains('spv/ExperimentalUGLIRInvalidUniformScalarPass.raw.spvasm', 'OpDecorate %bindGroup_params DescriptorSet 0', 'SPIR-V should decorate the scalar/vector uniform descriptor set.');
      await t.expectFileContains('spv/ExperimentalUGLIRInvalidUniformScalarPass.raw.spvasm', 'OpDecorate %bindGroup_params Binding 0', 'SPIR-V should decorate the scalar/vector uniform binding.');
      await t.expectFileContains('spv/ExperimentalUGLIRInvalidUniformScalarPass.spvasm', 'OpAccessChain', 'SPIR-V should access the wrapped uniform payload through an access chain.');
      await t.expectFileContains('spv/ExperimentalUGLIRInvalidUniformScalarPass.spvasm', 'OpLoad', 'SPIR-V should load the wrapped uniform payload.');
    }
  });
}

/** Creates the positive UGLIR fixture that should generate host artifacts from UGLIR-derived MSL and direct SPIR-V. */
function createExperimentalUglirComputeBasicLoweringCase(embedMetallib = true) {
  return createFixtureCase({
    id: 'experimental-uglir-compute-basic-msl-direct-spirv',
    title: 'Experimental UGLIR shader pipeline: compute-basic generates MSL and direct SPIR-V',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'msl', 'spirv', 'artifact', 'positive'],
    fixtureDir: 'compute-basic',
    sourceFile: 'ComputeBasic.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the UGLIR verifier, lowering, MSL emitter, and direct SPIR-V writer on a valid minimal compute shader.',
    validates: [
      'The verifier accepts the shader-reachable code in the compute-basic fixture.',
      'The experimental path writes deterministic UGLIR text and JSON dumps.',
      'The generated host artifact embeds UGLIR-derived MSL and an empty HLSL shadow payload.',
      'The embedded SPIR-V words are emitted directly from UGLIR and validated by SPIRV-Tools.'
    ],
    verify: async (t) => {
      await t.expectStepOutputNotContains('uglc', 'no emitter is wired in Phase 3', 'Phase-4 positive case should no longer stop at the Phase-3 missing emitter boundary.');
      await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'Experimental direct SPIR-V path should not report DXC compilation failures.');
      await t.expectStepOutputNotContains('uglc', 'UGLIR verifier:', 'Positive lowering case should not produce unsupported-feature diagnostics.');
      await t.expectArtifactExists('generate_result.hpp', 'Experimental Phase-4 path should write the generated host header.');
      await t.expectArtifactExists('exports.hpp', 'Experimental Phase-4 path should write generated exports.');
      await t.expectArtifactExists('uglir/ComputeBasicPass.uglir.txt', 'Experimental path should write the compute-basic UGLIR text dump.');
      await t.expectArtifactExists('msl/ComputeBasicPass.msl', 'Experimental path should write a prelude-plus-body MSL debug file.');
      await t.expectArtifactNotExists('hlsl', 'Experimental path should not write HLSL debug artifacts.');
      await t.expectArtifactExists('spv/ComputeBasicPass.spv.txt', 'Experimental path should write a direct SPIR-V word dump.');
      await t.expectArtifactExists('spv/ComputeBasicPass.spvasm', 'Experimental path should write SPIRV-Tools disassembly for the direct module.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'module "ComputeBasicPass"', 'Text dump should name the compute class module.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'stage compute entry_kind compute entry true', 'Text dump should contain a compute entry function.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'workgroup_size 8 1 1', 'Text dump should preserve the compute workgroup size.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'semantic "DispatchThreadID"', 'Text dump should preserve the compute builtin parameter semantic.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'resource "bindGroup.values" kind storage_buffer', 'Text dump should include the lowered bind-group storage buffer resource.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'expr store type "u32"', 'Buffer assignment must retain the type of the value it stores.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'expr binary type "u32"', 'Text dump should contain the arithmetic binary expression.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'op "+"', 'Text dump should preserve the addition operator.');
      await t.expectFileContains('uglir/ComputeBasicPass.uglir.txt', 'expr subscript type "u32"', 'Text dump should contain the buffer subscript expression.');

      const generatedSources = await readGeneratedShaderSources(t, 'generate_result.hpp');
      t.recordCheck('Generated MSL source should come from the UGLIR MSL emitter.', (
        generatedSources.mslSource.includes('kernel void computeMain') &&
        generatedSources.mslSource.includes('[[thread_position_in_grid]]') &&
        generatedSources.mslSource.includes('[[buffer(0)]]') &&
        generatedSources.mslSource.includes('bindGroup->values[index]')
      ), generatedSources.mslSource);
      await t.expectArtifactNotExists('hlsl', 'Experimental UGLIR should not write HLSL debug artifacts.');
      await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t computeShaderArtifact_SpirvWords[] = {', 'Experimental direct writer should embed SPIR-V words.');
      const embeddedHeader = await t.readArtifact('generate_result.hpp');
      const metalBytes = embeddedHeader.match(/computeShaderArtifact_MetallibBytes\[\]\s*=\s*\{([^}]+)\}/s);
      if (embedMetallib) {
        t.recordCheck('Generated C++ embeds a real metallib with MTLB magic alongside SPIR-V.',
          metalBytes !== null && metalBytes[1].split(',').slice(0, 4).map(Number).join(',') === '77,84,76,66',
          metalBytes ? 'MTLB byte payload present.' : 'Missing metallib array.');
      } else {
        t.recordCheck('Generated C++ omits embedded metallib bytes when offline Metal compilation is disabled.',
          metalBytes === null,
          metalBytes ? 'Unexpected metallib array present.' : 'Confirmed metallib array omitted.');
      }
      await t.expectFileNotContains('generate_result.hpp', 'metallibByteSize', 'Vector length is the only Metal binary size.');
      const spirvWords = await readSpirvWordArray(t, 'generate_result.hpp', 'computeShaderArtifact_SpirvWords', 'Experimental UGLIR direct writer should produce a valid SPIR-V module.');
      t.recordCheck('Experimental UGLIR SPIR-V payload should be non-empty.', spirvWords !== null && spirvWords.length > 0, spirvWords ? `words=${spirvWords.length}` : 'Missing SPIR-V words.');
      await t.expectFileContains('msl/ComputeBasicPass.msl', '#include <metal_stdlib>', 'MSL debug file should include the shared Metal prelude.');
      await t.expectFileContains('msl/ComputeBasicPass.msl', 'kernel void computeMain', 'MSL debug file should include the UGLIR-derived compute entry.');
      await t.expectFileContains('spv/ComputeBasicPass.raw.spvasm', 'OpEntryPoint GLCompute %computeMain "computeMain"', 'Direct SPIR-V should expose the compute entry point.');
      await t.expectFileContains('spv/ComputeBasicPass.raw.spvasm', 'OpExecutionMode %computeMain LocalSize 8 1 1', 'Direct SPIR-V should preserve the compute workgroup size.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'BuiltIn GlobalInvocationId', 'Direct SPIR-V should map DispatchThreadID to GlobalInvocationId.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'DescriptorSet 0', 'Direct SPIR-V should decorate the storage buffer descriptor set.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'Binding 0', 'Direct SPIR-V should decorate the storage buffer binding.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'StorageBuffer', 'Direct SPIR-V should use a storage-buffer resource variable.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'OpLoad', 'Direct SPIR-V should load the storage-buffer element.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'OpIAdd', 'Direct SPIR-V should lower the addition.');
      await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'OpStore', 'Direct SPIR-V should store the result.');
    }
  });
}

/** Creates the positive UGLIR fixture that covers helper and control-flow MSL plus direct SPIR-V emission. */
function createExperimentalUglirControlFlowLoweringCase() {
  return createFixtureCase({
    id: 'experimental-uglir-compute-control-flow-direct-spirv-artifact',
    title: 'Experimental UGLIR shader pipeline: compute control flow generates artifact',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'msl', 'spirv', 'control-flow'],
    fixtureDir: 'experimental-uglir-compute-control-flow',
    sourceFile: 'ExperimentalUGLIRComputeControlFlow.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs UGLIR lowering, MSL emission, and direct SPIR-V emission on a compute shader that uses a user helper plus if/for/while/return control flow.',
    validates: [
      'A direct user helper function is materialized as an internal UGLIR function.',
      'If, for, while, and return statements are represented in UGLIR, UGLIR-derived MSL, and direct SPIR-V.'
    ],
    verify: async (t) => {
      await t.expectStepOutputNotContains('uglc', 'no emitter is wired in Phase 3', 'Control-flow case should no longer stop at the Phase-3 missing emitter boundary.');
      await t.expectArtifactExists('generate_result.hpp', 'Control-flow fixture should write the generated host header.');
      await t.expectArtifactExists('uglir/ExperimentalUGLIRComputeControlFlowPass.uglir.txt', 'Control-flow fixture should write a UGLIR text dump.');
      await t.expectArtifactExists('msl/ExperimentalUGLIRComputeControlFlowPass.msl', 'Control-flow fixture should write a UGLIR-derived MSL debug file.');
      await t.expectArtifactNotExists('hlsl', 'Control-flow fixture should not write HLSL debug artifacts.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRComputeControlFlowPass.spvasm', 'Control-flow fixture should write direct SPIR-V disassembly.');
      await t.expectFileContains('uglir/ExperimentalUGLIRComputeControlFlowPass.uglir.txt', 'function "experimentalUGLIRControlFlowHelper" linkage internal', 'User helper should be lowered as an internal function.');
      await t.expectFileContains('uglir/ExperimentalUGLIRComputeControlFlowPass.uglir.txt', 'stmt if', 'Control-flow dump should contain an if statement.');
      await t.expectFileContains('uglir/ExperimentalUGLIRComputeControlFlowPass.uglir.txt', 'stmt for', 'Control-flow dump should contain a for statement.');
      await t.expectFileContains('uglir/ExperimentalUGLIRComputeControlFlowPass.uglir.txt', 'stmt while', 'Control-flow dump should contain a while statement.');
      await t.expectFileContains('uglir/ExperimentalUGLIRComputeControlFlowPass.uglir.txt', 'stmt return', 'Control-flow dump should contain a return statement.');
      await t.expectFileContains('msl/ExperimentalUGLIRComputeControlFlowPass.msl', 'uint experimentalUGLIRControlFlowHelper(uint value', 'UGLIR-derived MSL should emit the user helper function.');
      await t.expectFileContains('msl/ExperimentalUGLIRComputeControlFlowPass.msl', 'if (', 'UGLIR-derived MSL should emit an if statement.');
      await t.expectFileContains('msl/ExperimentalUGLIRComputeControlFlowPass.msl', 'for (', 'UGLIR-derived MSL should emit a for loop.');
      await t.expectFileContains('msl/ExperimentalUGLIRComputeControlFlowPass.msl', 'while (', 'UGLIR-derived MSL should emit a while loop.');
      await t.expectFileContains('msl/ExperimentalUGLIRComputeControlFlowPass.msl', 'bindGroup->values[threadID.x]', 'UGLIR-derived MSL should emit the resource store.');
      const spirvWords = await readSpirvWordArray(t, 'generate_result.hpp', 'computeShaderArtifact_SpirvWords', 'Control-flow UGLIR direct writer should produce a valid SPIR-V module.');
      t.recordCheck('Control-flow UGLIR SPIR-V payload should be non-empty.', spirvWords !== null && spirvWords.length > 0, spirvWords ? `words=${spirvWords.length}` : 'Missing SPIR-V words.');
      await t.expectFileContains('spv/ExperimentalUGLIRComputeControlFlowPass.raw.spvasm', 'experimentalUGLIRControlFlowHelper', 'Raw SPIR-V diagnostics should retain the helper function debug name.');
      await t.expectFileContains('spv/ExperimentalUGLIRComputeControlFlowPass.spvasm', 'OpSelectionMerge', 'Direct SPIR-V should emit structured selection for if statements.');
      await t.expectFileContains('spv/ExperimentalUGLIRComputeControlFlowPass.spvasm', 'OpLoopMerge', 'Direct SPIR-V should emit structured loops for for/while statements.');
      await t.expectFileContains('spv/ExperimentalUGLIRComputeControlFlowPass.spvasm', 'OpStore', 'Direct SPIR-V should emit the resource store.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates render vertex/fragment artifact generation. */
function createExperimentalUglirRenderBasicCase() {
  return createFixtureCase({
    id: 'experimental-uglir-render-basic-msl-direct-spirv',
    title: 'Experimental UGLIR Phase 8: render-basic generates vertex/fragment artifacts',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'render', 'msl', 'spirv'],
    fixtureDir: 'render-basic',
    sourceFile: 'RenderBasic.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs a minimal render class through UGLIR-derived MSL and direct SPIR-V for both vertex and fragment shader artifacts.',
    validates: [
      'Render vertex and fragment entries lower into separate UGLIR modules.',
      'Texture and sampler bindings are reflected through UGLIR and emitted by all experimental backends.',
      'The generated host artifact remains compatible with the existing render shader artifact seam.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('generate_result.hpp', 'Experimental render-basic should write the generated host header.');
      await t.expectArtifactExists('exports.hpp', 'Experimental render-basic should write generated exports.');
      for (const stem of ['RenderBasicPass__vertex', 'RenderBasicPass__fragment']) {
        await t.expectArtifactExists(`uglir/${stem}.uglir.txt`, `${stem} UGLIR text dump should exist.`);
        await t.expectArtifactExists(`msl/${stem}.msl`, `${stem} MSL debug output should exist.`);
        await t.expectArtifactNotExists(`hlsl/${stem}.hlsl`, `${stem} HLSL debug output should not exist.`);
        await t.expectArtifactExists(`spv/${stem}.spvasm`, `${stem} SPIR-V disassembly should exist.`);
      }
      await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact vertexShaderArtifact', 'Host wrapper should contain the vertex shader artifact.');
      await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact fragmentShaderArtifact', 'Host wrapper should contain the fragment shader artifact.');
      await t.expectFileContains('uglir/RenderBasicPass__vertex.uglir.txt', 'entry_kind vertex', 'UGLIR vertex module should preserve vertex entry kind.');
      await t.expectFileContains('uglir/RenderBasicPass__fragment.uglir.txt', 'entry_kind fragment', 'UGLIR fragment module should preserve fragment entry kind.');
      await t.expectFileContains('msl/RenderBasicPass__vertex.msl', 'vertex RenderBasicVertexOutput vertexMain', 'MSL should emit the vertex entry point.');
      await t.expectFileContains('msl/RenderBasicPass__fragment.msl', 'fragment RenderBasicFrameBuffer fragmentMain', 'MSL should emit the fragment entry point.');
      await t.expectFileContains('msl/RenderBasicPass__fragment.msl', 'bindGroup->texture0.sample(bindGroup->sampler0, inputValue.uv)', 'MSL should emit sampled texture access from UGLIR.');
      await t.expectFileContains('spv/RenderBasicPass__vertex.raw.spvasm', 'OpEntryPoint Vertex %vertexMain "vertexMain"', 'Direct SPIR-V should expose the vertex entry point.');
      await t.expectFileContains('spv/RenderBasicPass__fragment.raw.spvasm', 'OpEntryPoint Fragment %fragmentMain "fragmentMain"', 'Direct SPIR-V should expose the fragment entry point.');
      await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'DescriptorSet 0', 'Direct SPIR-V should decorate texture/sampler descriptor sets.');
      await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'Binding 1', 'Direct SPIR-V should decorate the sampled texture binding.');
      await t.expectFileContains('spv/RenderBasicPass__vertex.raw.spvasm', 'OpStore %pos_0', 'Direct SPIR-V vertex body should store the position output.');
      await t.expectFileContains('spv/RenderBasicPass__vertex.raw.spvasm', 'OpStore %uv_0', 'Direct SPIR-V vertex body should store the varying output.');
      await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'OpSampledImage', 'Direct SPIR-V fragment body should combine the texture and sampler.');
      await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'OpImageSampleImplicitLod', 'Direct SPIR-V fragment body should emit the texture sample.');
      await t.expectFileContains('spv/RenderBasicPass__fragment.raw.spvasm', 'OpStore %color', 'Direct SPIR-V fragment body should store the color output.');
    }
  });
}

/** Verifies hardware clipping without inserting fragment discard or user varying locations. */
function createRenderClipDistanceCase() {
  return createFixtureCase({
    id: 'render-clip-distance-msl-direct-spirv',
    title: 'Hardware clip distances preserve portable raster clipping',
    group: 'uglir',
    labels: ['uglir', 'render', 'msl', 'spirv', 'clip-distance'],
    fixtureDir: 'render-clip-distance',
    sourceFile: 'RenderClipDistance.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Compiles four vertex clip planes into Metal and direct SPIR-V.',
    validates: ['ClipDistance is a vertex builtin rather than a user varying.',
      'Metal fragment inputs exclude vertex-only clip planes.'],
    verify: async (t) => {
      await t.expectFileContains('msl/RenderClipDistancePass__vertex.msl',
        'float planes [[clip_distance]][4];', 'Metal preserves four hardware clip planes.');
      await t.expectFileNotContains('msl/RenderClipDistancePass__fragment.msl',
        '[[clip_distance]]', 'Metal fragment inputs exclude vertex-only clip distances.');
      await t.expectFileContains('spv/RenderClipDistancePass__vertex.spvasm',
        'OpCapability ClipDistance', 'Vulkan declares the required device capability.');
      await t.expectFileContains('spv/RenderClipDistancePass__vertex.spvasm',
        'BuiltIn ClipDistance', 'SPIR-V exports the hardware builtin.');
      await t.expectFileContains('spv/RenderClipDistancePass__vertex.spvasm',
        'OpAccessChain', 'Clip planes use scalar stores compatible with MoltenVK.');
    }
  });
}

/** Rejects clip arrays outside the guaranteed portable eight-plane limit. */
function createInvalidRenderClipDistanceCase() {
  return createFixtureCase({
    id: 'invalid-render-clip-distance-array',
    title: 'Clip-distance arrays must contain one to eight float planes',
    group: 'negative',
    labels: ['render', 'clip-distance', 'negative'],
    fixtureDir: 'invalid-render-clip-distance',
    sourceFile: 'InvalidRenderClipDistance.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 1,
    description: 'Rejects a nine-plane vertex clip array at the interface boundary.',
    validates: ['Invalid clip arrays fail before backend compilation.'],
    verify: async (t) => {
      await t.expectStepOutputContains('uglc', 'float array containing one to eight planes',
        'The diagnostic identifies the portable clip-distance contract.');
    }
  });
}

/** Creates the positive UGLIR fixture that guards Vulkan row-major matrix-vector lowering. */
function createExperimentalUglirMatrixVectorMulVulkanCase() {
  return createFixtureCase({
    id: 'experimental-uglir-matrix-vector-mul-vulkan',
    title: 'Experimental UGLIR: matrix-vector mul matches Vulkan row-major SPIR-V ABI',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'render', 'spirv', 'matrix'],
    fixtureDir: 'experimental-uglir-matrix-vector-mul-vulkan',
    sourceFile: 'ExperimentalUGLIRMatrixVectorMulVulkan.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs a non-symmetric float4x4 * float4 vertex transform through the direct SPIR-V writer so row-major matrix ABI regressions are visible in disassembly.',
    validates: [
      'The experimental path emits direct SPIR-V without HLSL or DXC.',
      'The direct writer lowers matrix-vector multiplication to explicit dot products instead of relying on native SPIR-V matrix op orientation.',
      'The generated vertex module keeps the non-symmetric transform observable for direction-sensitive checks.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('spv/ExperimentalUGLIRMatrixVectorMulVulkanPass__vertex.raw.spvasm', 'Raw direct SPIR-V disassembly should exist for matrix diagnostics.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRMatrixVectorMulVulkanPass__vertex.spvasm', 'Optimized direct SPIR-V disassembly should exist for matrix diagnostics.');
      await t.expectArtifactNotExists('hlsl', 'Experimental matrix-vector fixture should not write HLSL debug artifacts.');
      const rawSpv = await t.readArtifact('spv/ExperimentalUGLIRMatrixVectorMulVulkanPass__vertex.raw.spvasm');
      t.recordCheck('Raw direct SPIR-V should lower matrix-vector multiplication with explicit dot products.', rawSpv.includes('OpDot %float'), rawSpv);
      t.recordCheck('Raw direct SPIR-V should not depend on native matrix-vector op orientation.', !rawSpv.includes('OpMatrixTimesVector') && !rawSpv.includes('OpVectorTimesMatrix'), rawSpv);
      t.recordCheck('Raw direct SPIR-V should keep the asymmetric matrix constants visible for direction-sensitive diagnostics.', rawSpv.includes('OpConstant %float 13') && rawSpv.includes('OpConstant %float 16'), rawSpv);
      const extractedMatrixVectors = new Set();
      for (const line of rawSpv.split('\n')) {
        const match = line.match(/^\s*(%\w+) = OpCompositeExtract %v4float %\w+ [0-3]$/);
        if (match) {
          extractedMatrixVectors.add(match[1]);
        }
      }
      const directExtractDotCount = rawSpv.split('\n').filter((line) => {
        const match = line.match(/^\s*%\w+ = OpDot %float %\w+ (%\w+)$/);
        return match && extractedMatrixVectors.has(match[1]);
      }).length;
      t.recordCheck('Raw direct SPIR-V should dot the input vector directly with extracted matrix vectors, matching DXC row-major Vulkan ABI.', directExtractDotCount >= 4, rawSpv);
    }
  });
}

/** Creates the positive UGLIR fixture that validates Texture2DArray gather lowering on render stages. */
function createExperimentalUglirTexture2DArrayGatherCase() {
  return createFixtureCase({
    id: 'experimental-uglir-texture2darray-gather',
    title: 'Experimental UGLIR Phase 8: Texture2DArray gather render artifact',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'render', 'texture', 'gather'],
    fixtureDir: 'texture2darray-gather-lowering',
    sourceFile: 'Texture2DArrayGatherLowering.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the Texture2DArray gather fixture through the experimental render pipeline.',
    validates: [
      'Texture2DArray resources retain their array dimension in UGLIR reflection.',
      'Gather calls lower as texture intrinsics in UGLIR-derived MSL and direct SPIR-V.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('uglir/Texture2DArrayGatherPass__fragment.uglir.txt', 'Texture2DArray fragment UGLIR dump should exist.');
      await t.expectArtifactExists('spv/Texture2DArrayGatherPass__fragment.spvasm', 'Texture2DArray fragment SPIR-V disassembly should exist.');
      await t.expectFileContains('uglir/Texture2DArrayGatherPass__fragment.uglir.txt', 'texture_dimension "2d_array"', 'UGLIR reflection should preserve the texture array dimension.');
      await t.expectFileContains('uglir/Texture2DArrayGatherPass__fragment.uglir.txt', 'name "gatherGreen"', 'UGLIR should lower gatherGreen as a texture intrinsic call.');
      await t.expectFileContains('msl/Texture2DArrayGatherPass__fragment.msl', 'component::y', 'MSL should emit the green gather component.');
      await t.expectArtifactNotExists('hlsl/Texture2DArrayGatherPass__fragment.hlsl', 'Experimental texture gather should not write HLSL debug source.');
      await t.expectFileContains('spv/Texture2DArrayGatherPass__fragment.spvasm', 'OpEntryPoint Fragment', 'Direct SPIR-V should emit a fragment entry for the gather fixture.');
      await t.expectFileContains('spv/Texture2DArrayGatherPass__fragment.spvasm', 'OpCapability ImageGatherExtended', 'Direct SPIR-V should declare the gather-offset capability.');
      await t.expectFileContains('spv/Texture2DArrayGatherPass__fragment.spvasm', ' 2D 2 1 0 1 Unknown', 'Direct SPIR-V should declare an arrayed sampled image type without depending on the generated result id.');
      await t.expectFileContains('spv/Texture2DArrayGatherPass__fragment.spvasm', 'OpImageGather', 'Direct SPIR-V should emit the gather operation.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates storage texture compute emission. */
function createExperimentalUglirStorageTextureComputeCase() {
  return createFixtureCase({
    id: 'experimental-uglir-storage-texture-compute',
    title: 'Experimental UGLIR Phase 8: storage texture compute artifact',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'compute', 'storage-texture', 'spirv'],
    fixtureDir: 'storage-texture-vulkan-format-lowering',
    sourceFile: 'StorageTextureVulkanFormatLowering.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs a compute shader with two RWTexture2D resources through UGLIR-derived MSL and direct SPIR-V.',
    validates: [
      'Storage texture formats are preserved in UGLIR reflection and direct SPIR-V image types.',
      'The direct SPIR-V writer emits storage images and OpImageWrite.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('spv/StorageTextureVulkanFormatPass.spvasm', 'Storage texture SPIR-V disassembly should exist.');
      await t.expectFileContains('uglir/StorageTextureVulkanFormatPass.uglir.txt', 'kind storage_texture', 'UGLIR should reflect storage texture resources.');
      await t.expectArtifactNotExists('hlsl/StorageTextureVulkanFormatPass.hlsl', 'Experimental storage texture compute should not write HLSL debug source.');
      await t.expectFileContains('spv/StorageTextureVulkanFormatPass.spvasm', ' 2D 2 0 0 2 Rgba8', 'SPIR-V should declare RGBA8 storage image semantics without depending on the generated result id.');
      await t.expectFileContains('spv/StorageTextureVulkanFormatPass.spvasm', ' 2D 2 0 0 2 R32f', 'SPIR-V should declare R32F storage image semantics without depending on the generated result id.');
      await t.expectFileContains('spv/StorageTextureVulkanFormatPass.spvasm', 'OpImageWrite', 'SPIR-V should emit storage image writes.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates DSL render-set erasure into ordinary resources. */
function createExperimentalUglirRenderSetShaderABICase() {
  return createFixtureCase({
    id: 'experimental-uglir-render-set-shader-abi',
    title: 'Experimental UGLIR: render-set DSL erases to ordinary resources',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'render', 'component-table', 'spirv'],
    fixtureDir: 'render-set-shader-abi',
    sourceFile: 'RenderSetShaderABI.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the render-set shader ABI fixture through AST-side erasure and ordinary resource backend paths.',
    validates: [
      'DSL render-set resources are reflected as ordinary component tables, texture arrays, and draw metadata buffers.',
      'UGLIR expressions use ordinary subscript, member, binary, and conditional operations rather than backend pseudo-calls.',
      'Direct SPIR-V consumes the generic indexed-resource ABI without HLSL or DXC.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('spv/RenderSetShaderABIPass__vertex.spvasm', 'Component-table vertex SPIR-V disassembly should exist.');
      await t.expectArtifactExists('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'Component-table raw writer SPIR-V disassembly should exist.');
      await t.expectArtifactNotExists('hlsl/RenderSetShaderABIPass__vertex.hlsl', 'Experimental component-table path should not write HLSL debug source.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource "renderSet.AccessBounds" kind storage_buffer set 0 binding 0', 'UGLIR should reflect the generic access-bounds table at binding 0.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource "renderSet.albedoIndexTable" kind storage_buffer set 0 binding 1', 'UGLIR should reflect the generic texture index table.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource "renderSet.albedo" kind texture set 0 binding 2 access read element "half4" array_count 5', 'UGLIR should reflect the texture descriptor array (MaxN + 1 fallback empty slot) after its index table.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource "renderSet.DrawInfo" kind storage_buffer set 0 binding 7', 'UGLIR should reflect draw metadata as an ordinary storage buffer.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource "renderSet.CommandParams" kind storage_buffer set 0 binding 8', 'UGLIR should reflect command parameters as an ordinary storage buffer.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource_role "access_bounds"', 'UGLIR should classify the generic access-bounds role.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource_role "texture_index_table"', 'UGLIR should classify the generic texture-index role.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource_role "texture_value"', 'UGLIR should classify the generic texture-value role.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource_role "draw_info"', 'UGLIR should classify the generic draw-info role.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'resource_role "command_params"', 'UGLIR should classify the generic command-params role.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'op "!="', 'UGLIR checkValid lowering should reject sentinel draw-info counts.');
      await t.expectFileContains('uglir/RenderSetShaderABIPass__vertex.uglir.txt', 'literal type "u32" intrinsic none construct_kind none value "4294967295"', 'UGLIR checkValid lowering should materialize the uint sentinel literal.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %renderSet_albedo DescriptorSet 0', 'SPIR-V should decorate the indexed texture descriptor set.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %renderSet_AccessBounds Binding 0', 'SPIR-V should decorate the generic access-bounds binding.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %renderSet_albedoIndexTable Binding 1', 'SPIR-V should decorate the texture index-table binding.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %renderSet_albedo Binding 2', 'SPIR-V should decorate the texture descriptor-array binding.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %renderSet_DrawInfo Binding 7', 'SPIR-V should decorate the draw-info binding.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %renderSet_CommandParams Binding 8', 'SPIR-V should decorate the command-params binding.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'ArrayStride 16', 'Raw direct SPIR-V should layout struct buffer arrays before optimization.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpDecorate %gl_InstanceIndex BuiltIn InstanceIndex', 'SPIR-V should use the vertex InstanceIndex builtin for draw-command decode.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.spvasm', 'OpTypeRuntimeArray %', 'SPIR-V should represent texture components as a runtime descriptor array.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.spvasm', 'OpImageFetch', 'SPIR-V should emit texture descriptor-array fetches.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpAccessChain %_ptr_StorageBuffer_v2uint %renderSet_CommandParams', 'SPIR-V should decode draw IDs from command parameters.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpAccessChain %_ptr_StorageBuffer_v2uint %renderSet_AccessBounds', 'SPIR-V should read the generic access-bounds table.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpAccessChain %_ptr_StorageBuffer_uint %renderSet_albedoIndexTable', 'SPIR-V should read the texture index table.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.raw.spvasm', 'OpAccessChain %_ptr_StorageBuffer_Storage_UGL_DrawInfo_ %renderSet_DrawInfo', 'SPIR-V should load generic draw-info records.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.spvasm', 'OpINotEqual %bool', 'SPIR-V should reject sentinel draw-info counts in checkValid.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.spvasm', 'OpSelect %uint', 'SPIR-V should use explicit safe-index selects for bounds hardening.');
      await t.expectFileContains('spv/RenderSetShaderABIPass__vertex.spvasm', 'OpLoad %uint', 'SPIR-V should load decoded scalar data from storage buffers.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates render template specialization names. */
function createExperimentalUglirStaticVariantRenderCase() {
  return createFixtureCase({
    id: 'experimental-uglir-static-variant-render',
    title: 'Experimental UGLIR Phase 8: static variant render specializations',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'render', 'template', 'specialization'],
    fixtureDir: 'shader-static-variant-render',
    sourceFile: 'ShaderStaticVariantRender.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs two render class template specializations through the experimental render pipeline.',
    validates: [
      'Stable UGLIR symbol names include render template specialization parameters.',
      'Each specialization emits independent vertex and fragment artifacts.'
    ],
    verify: async (t) => {
      const stems = [
        'StaticVariantRenderPass__TOpaqueMaterialPolicy_TStaticVariantBindGroup_OpaqueMaterialPolicy_TStaticVariantFrameBuffer_OpaqueMaterialPolicy_TStaticVariantVertexInput_OpaqueMaterialPolicy_I16',
        'StaticVariantRenderPass__TCutoutMaterialPolicy_TStaticVariantBindGroup_CutoutMaterialPolicy_TStaticVariantFrameBuffer_CutoutMaterialPolicy_TStaticVariantVertexInput_CutoutMaterialPolicy_I32'
      ];
      for (const stem of stems) {
        await t.expectArtifactExists(`uglir/${stem}__vertex.uglir.txt`, `${stem} vertex UGLIR dump should exist.`);
        await t.expectArtifactExists(`uglir/${stem}__fragment.uglir.txt`, `${stem} fragment UGLIR dump should exist.`);
        await t.expectArtifactExists(`spv/${stem}__vertex.spvasm`, `${stem} vertex SPIR-V disassembly should exist.`);
        await t.expectArtifactExists(`spv/${stem}__fragment.spvasm`, `${stem} fragment SPIR-V disassembly should exist.`);
        await t.expectFileContains(`spv/${stem}__vertex.spvasm`, 'OpStore', `${stem} vertex SPIR-V body should store stage outputs.`);
        await t.expectFileContains(`spv/${stem}__fragment.spvasm`, 'OpStore', `${stem} fragment SPIR-V body should store framebuffer outputs.`);
      }
    }
  });
}

/** Creates the positive UGLIR fixture that validates pixel-local render artifacts. */
function createExperimentalUglirPixelLocalDeferredScreenCase() {
  return createFixtureCase({
    id: 'experimental-uglir-pixel-local-deferred-screen',
    title: 'Experimental UGLIR Phase 8: pixel-local deferred screen artifacts',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'pixel-local', 'render', 'spirv'],
    fixtureDir: 'pixel-local-deferred-screen',
    sourceFile: 'PixelLocalDeferredScreen.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs a deferred pixel-local render flow through the experimental render and pixel-local pipeline.',
    validates: [
      'IRenderClass producer artifacts and IPixelLocalRenderClass pixel artifacts are both generated.',
      'Pixel-local entries use fragment backend stage with PixelLocal UGLIR entry kind.',
      'Direct SPIR-V validates all generated pixel-local modules.'
    ],
    verify: async (t) => {
      for (const stem of ['PixelLocalGBufferPass__vertex', 'PixelLocalGBufferPass__fragment', 'PixelLocalLightingPass__pixel', 'PixelLocalTonemapPass__pixel']) {
        await t.expectArtifactExists(`uglir/${stem}.uglir.txt`, `${stem} UGLIR dump should exist.`);
        await t.expectArtifactExists(`msl/${stem}.msl`, `${stem} MSL debug output should exist.`);
        await t.expectArtifactNotExists(`hlsl/${stem}.hlsl`, `${stem} HLSL debug output should not exist.`);
        await t.expectArtifactExists(`spv/${stem}.spvasm`, `${stem} SPIR-V disassembly should exist.`);
      }
      await t.expectFileContains('uglir/PixelLocalLightingPass__pixel.uglir.txt', 'entry_kind pixel_local', 'Lighting pass UGLIR should preserve PixelLocal entry kind.');
      await t.expectFileContains('uglir/PixelLocalTonemapPass__pixel.uglir.txt', 'entry_kind pixel_local', 'Tonemap pass UGLIR should preserve PixelLocal entry kind.');
      await t.expectFileContains('uglir/PixelLocalLightingPass__pixel.uglir.txt', 'resource "inputValue.albedo" kind input_attachment', 'Lighting pass UGLIR should reflect pixel-local albedo as an input attachment resource.');
      await t.expectFileContains('uglir/PixelLocalLightingPass__pixel.uglir.txt', 'resource "inputValue.gbufferDepth" kind input_attachment', 'Lighting pass UGLIR should reflect pixel-local gbuffer depth as an input attachment resource.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.raw.spvasm', 'OpEntryPoint Fragment %fragmentMain "fragmentMain"', 'Pixel-local lighting direct SPIR-V should use fragment execution model.');
      await t.expectFileContains('spv/PixelLocalTonemapPass__pixel.raw.spvasm', 'OpEntryPoint Fragment %fragmentMain "fragmentMain"', 'Pixel-local tonemap direct SPIR-V should use fragment execution model.');
      await t.expectFileNotContains('spv/PixelLocalGBufferPass__fragment.spvasm', 'DepthReplacing', 'Pixel-local producer fragment should not declare native depth replacement for pixel-local depth attachments.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpCapability InputAttachment', 'Pixel-local lighting SPIR-V should declare the input-attachment capability.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpCapability Float16', 'Pixel-local lighting SPIR-V should declare native Float16 support for half attachments.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpTypeFloat 16', 'Pixel-local lighting SPIR-V should define a native half type.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', ' SubpassData 2 0 0 2 Unknown', 'Pixel-local lighting SPIR-V should declare a Vulkan subpass-data image type without depending on the generated result id.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'InputAttachmentIndex 0', 'Pixel-local lighting SPIR-V should decorate the first input attachment index.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'InputAttachmentIndex 1', 'Pixel-local lighting SPIR-V should decorate the second input attachment index.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpImageRead %v4float', 'Pixel-local lighting SPIR-V should read pixel-local inputs through subpass image reads.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpFConvert %v4half', 'Pixel-local lighting SPIR-V should convert color input reads into native half4 values.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpCompositeExtract %float', 'Pixel-local lighting SPIR-V should extract scalar R32 input attachments from the four-component subpass load.');
      await t.expectFileContains('spv/PixelLocalLightingPass__pixel.raw.spvasm', 'OpStore %lighting', 'Pixel-local lighting SPIR-V should store the lighting output.');
      await t.expectFileContains('spv/PixelLocalTonemapPass__pixel.spvasm', 'OpCapability InputAttachment', 'Pixel-local tonemap SPIR-V should declare the input-attachment capability.');
      await t.expectFileContains('spv/PixelLocalTonemapPass__pixel.spvasm', 'OpImageRead %v4float', 'Pixel-local tonemap SPIR-V should read lighting through a subpass image read.');
      await t.expectFileContains('spv/PixelLocalTonemapPass__pixel.raw.spvasm', 'OpStore %present', 'Pixel-local tonemap SPIR-V should store the final present output.');
      await t.expectFileNotContains('spv/PixelLocalTonemapPass__pixel.raw.spvasm', 'OpStore %depth', 'Pixel-local tonemap SPIR-V should not store pixel-local depth as native fragment depth.');
    }
  });
}

/** Creates the positive UGLIR fixture that requires native 16-bit half SPIR-V emission. */
function createExperimentalUglirNativeHalfSPIRVCase() {
  return createFixtureCase({
    id: 'experimental-uglir-native-half-spirv',
    title: 'Experimental UGLIR Phase 9: native half direct SPIR-V',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'compute', 'half', 'spirv'],
    fixtureDir: 'hlsl-native-half-vulkan',
    sourceFile: 'HLSLNativeHalfVulkan.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs a half-heavy compute shader through UGLIR-derived MSL/HLSL/direct SPIR-V and requires real 16-bit float types.',
    validates: [
      'Direct SPIR-V declares Float16 and emits OpTypeFloat 16.',
      'Half values retain 16-bit representation while arithmetic evaluates in float and rounds back to half.',
      'The storage image write path accepts half values without falling back to DXC.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('spv/HLSLNativeHalfVulkanPass.spvasm', 'Native half direct SPIR-V disassembly should exist.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpCapability Float16', 'Direct SPIR-V should declare native Float16 support.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpTypeFloat 16', 'Direct SPIR-V should define a native 16-bit float type.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpTypeVector %half 4', 'Direct SPIR-V should define half4 as a vector of native half components.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpFConvert %v4half', 'Direct SPIR-V should convert sampled values into native half4 values.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpVectorTimesScalar %v4float', 'UGL half vector-scalar arithmetic should evaluate in float before rounding.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpFAdd %v4float', 'UGL half addition should evaluate in float before rounding.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpFConvert %v4float', 'Half operands should explicitly widen for arithmetic.');
      await t.expectFileNotContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'NoContraction', 'Half arithmetic must not impose costly contraction barriers on Vulkan targets.');
      await t.expectFileContains('spv/HLSLNativeHalfVulkanPass.spvasm', 'OpImageWrite', 'Direct SPIR-V should write the native-half result to the storage image.');
    }
  });
}

/** Creates the positive UGLIR fixture that locks WVM-inspired direct SPIR-V regression coverage. */
function createExperimentalUglirWVMRegressionCase() {
  return createFixtureCase({
    id: 'experimental-uglir-wvm-regressions',
    title: 'Experimental UGLIR: WVM-inspired intrinsic and resource alias regressions',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'spirv', 'msl', 'wvm-regression'],
    fixtureDir: '../../rhi_cases',
    sourceFile: 'ExperimentalUGLIRWVMRegressionSuite.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs minimized shaders covering the WVM diagnostics that previously exposed direct SPIR-V intrinsic, derivative, and resource alias bugs.',
    validates: [
      'sincos writes both out parameters in raw direct SPIR-V.',
      'all(boolN), sign(halfN), local StructuredBuffer aliases, fixed array parameters, and member methods lower without source rewrites.',
      'sampleLevel, sampleGrad, ddx, and ddy lower to explicit SPIR-V and MSL operations.',
      'Experimental HLSL remains bypassed.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('generate_result.hpp', 'WVM regression fixture should write the generated host artifact.');
      await t.expectFileNotContains('generate_result.hpp', 'hlslSource', 'Generated shader artifact should not expose legacy HLSL source fields.');
      await t.expectArtifactNotExists('hlsl', 'Experimental UGLIR should not write HLSL debug artifacts.');

      await t.expectArtifactExists('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'Compute raw SPIR-V disassembly should exist for writer diagnostics.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRWVMRegressionComputePass.spvasm', 'Compute optimized SPIR-V disassembly should exist for runtime artifact diagnostics.');
      await t.expectFileNotContains('spv/ExperimentalUGLIRWVMRegressionComputePass.spvasm', 'OpName ', 'Optimized runtime SPIR-V must omit debug names.');
      await t.expectFileNotContains('spv/ExperimentalUGLIRWVMRegressionComputePass.spvasm', 'OpMemberName ', 'Optimized runtime SPIR-V must omit member debug names.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'OpName ', 'Raw writer diagnostics must retain debug names.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', ' Sin ', 'Raw direct SPIR-V should emit the sine half of sincos.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', ' Cos ', 'Raw direct SPIR-V should emit the cosine half of sincos.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'OpStore', 'Raw direct SPIR-V should store intrinsic out-parameter results.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'OpAll', 'Raw direct SPIR-V should lower all(boolN) to OpAll.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'OpBitwiseAnd', 'Binary vector operator& must not be rejected as unary address-of.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'FSign', 'Raw direct SPIR-V should lower sign(halfN) through GLSL.std.450 FSign.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'OpCapability Float16', 'Raw direct SPIR-V should keep native half support enabled.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionComputePass.raw.spvasm', 'OpTypeFloat 16', 'Raw direct SPIR-V should define native half type.');

      await t.expectArtifactExists('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.raw.spvasm', 'Texture fragment raw SPIR-V disassembly should exist.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.spvasm', 'Texture fragment optimized SPIR-V disassembly should exist.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.raw.spvasm', 'OpDPdx', 'Raw direct SPIR-V should lower ddx to OpDPdx.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.raw.spvasm', 'OpDPdy', 'Raw direct SPIR-V should lower ddy to OpDPdy.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.raw.spvasm', 'OpImageSampleExplicitLod', 'Raw direct SPIR-V should use explicit image sampling for sampleLevel/sampleGrad.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.raw.spvasm', 'Lod', 'Raw direct SPIR-V should include a Lod image operand.');
      await t.expectFileContains('spv/ExperimentalUGLIRWVMRegressionTexturePass__fragment.raw.spvasm', 'Grad', 'Raw direct SPIR-V should include a Grad image operand.');
      const computeMsl = await t.readArtifact('msl/ExperimentalUGLIRWVMRegressionComputePass.msl');
      for (const name of ['roundedCancellation', 'vectorCancellation']) {
        const declaration = computeMsl.split('\n').find(line => line.includes(` ${name} =`)) ?? '';
        t.recordCheck(`${name} should retain half rounding boundaries without duplicate float conversions.`,
          declaration.includes('__uglc_half_multiply<') && declaration.includes('__uglc_half_subtract<') &&
          !/float([234])?\(float\1\(/.test(declaration), declaration);
      }
      for (const name of ['ReadFirstResource', 'ForwardFirstResource']) {
        const signatures = computeMsl.split('\n').filter(line => line.startsWith('inline __attribute__((always_inline)) uint experimentalUGLIRWVMRegression' + name));
        t.recordCheck(`${name} should pass only its directly or transitively required resource.`,
          signatures.length === 2 && signatures.every(line => line.includes('valuesA') && !line.includes('valuesB') && !line.includes('bindGroup_output')),
          signatures.join('\n'));
      }
      const pureSignatures = computeMsl.split('\n').filter(line => line.startsWith('inline __attribute__((always_inline)) uint experimentalUGLIRWVMRegressionReadFixedArray'));
      t.recordCheck('Pure array helpers should be inline and have no resource parameters.',
        pureSignatures.length === 2 && pureSignatures.every(line => !line.includes('bindGroup_')),
        pureSignatures.join('\n'));
      await t.expectFileContains('msl/ExperimentalUGLIRWVMRegressionComputePass.msl', '[[id(2)]]', 'Helper pruning must retain the output resource in the class argument buffer.');

      await t.expectFileContains('msl/ExperimentalUGLIRWVMRegressionTexturePass__fragment.msl', 'dfdx', 'MSL should lower ddx to dfdx.');
      await t.expectFileContains('msl/ExperimentalUGLIRWVMRegressionTexturePass__fragment.msl', 'dfdy', 'MSL should lower ddy to dfdy.');
      await t.expectFileContains('msl/ExperimentalUGLIRWVMRegressionTexturePass__fragment.msl', 'level(', 'MSL should lower sampleLevel through explicit level sampling.');
      await t.expectFileContains('msl/ExperimentalUGLIRWVMRegressionTexturePass__fragment.msl', 'gradient2d', 'MSL should lower sampleGrad through explicit gradients.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates class-template compute specialization names and if constexpr lowering. */
function createExperimentalUglirStaticVariantComputeTemplateCase() {
  return createFixtureCase({
    id: 'experimental-uglir-static-variant-compute-template',
    title: 'Experimental UGLIR C++20: compute class template specializations generate distinct artifacts',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'cpp20', 'template', 'constexpr', 'spirv'],
    fixtureDir: 'shader-static-variant-compute',
    sourceFile: 'ShaderStaticVariantCompute.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the experimental compute pipeline on two class-template specializations with NTTP workgroup sizes and an if constexpr body.',
    validates: [
      'The UGLIR pipeline lowers only concrete class-template specializations.',
      'Stable UGLIR symbols keep the two NTTP variants separate.',
      'if constexpr contributes only the selected branch to UGLIR and generated backends.'
    ],
    verify: async (t) => {
      for (const stem of ['StaticVariantComputePass__I8', 'StaticVariantComputePass__I16']) {
        await t.expectArtifactExists(`uglir/${stem}.uglir.txt`, `UGLIR text dump should exist for ${stem}.`);
        await t.expectArtifactExists(`msl/${stem}.msl`, `UGLIR-derived MSL debug output should exist for ${stem}.`);
        await t.expectArtifactNotExists(`hlsl/${stem}.hlsl`, `UGLIR-derived HLSL debug output should not exist for ${stem}.`);
        await t.expectArtifactExists(`spv/${stem}.spvasm`, `Direct SPIR-V disassembly should exist for ${stem}.`);
        await t.expectFileContains(`uglir/${stem}.uglir.txt`, `module "${stem}"`, `UGLIR module should use the stable specialization symbol for ${stem}.`);
        await t.expectFileNotContains(`uglir/${stem}.uglir.txt`, 'if constexpr', `UGLIR dump should not preserve source if constexpr syntax for ${stem}.`);
      }
      await t.expectFileContains('uglir/StaticVariantComputePass__I8.uglir.txt', 'workgroup_size 8 1 1', 'Workgroup-8 specialization should preserve its NTTP workgroup size.');
      await t.expectFileContains('uglir/StaticVariantComputePass__I16.uglir.txt', 'workgroup_size 16 1 1', 'Workgroup-16 specialization should preserve its NTTP workgroup size.');
      await t.expectFileContains('spv/StaticVariantComputePass__I8.spvasm', 'LocalSize 8 1 1', 'Direct SPIR-V should preserve the workgroup-8 execution mode.');
      await t.expectFileContains('spv/StaticVariantComputePass__I16.spvasm', 'LocalSize 16 1 1', 'Direct SPIR-V should preserve the workgroup-16 execution mode.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates function-template policy callbacks and struct support. */
function createExperimentalUglirTemplatePolicyClassCallbackCase() {
  return createFixtureCase({
    id: 'experimental-uglir-template-policy-class-callback',
    title: 'Experimental UGLIR C++20: function-template policy callbacks generate MSL/direct SPIR-V',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'cpp20', 'template', 'policy', 'struct', 'spirv'],
    fixtureDir: 'template-function-class-callback',
    sourceFile: 'TemplateFunctionClassCallback.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the experimental compute pipeline on a function template instantiated with two stateless policy classes.',
    validates: [
      'Function-template specializations receive stable UGLIR symbols.',
      'Policy methods lower as ordinary helper functions.',
      'The direct SPIR-V writer supports user struct parameters, returns, and member load/store.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('generate_result.hpp', 'Policy callback fixture should generate host artifacts.');
      await t.expectArtifactExists('uglir/TemplateFunctionClassCallbackPass.uglir.txt', 'Policy callback fixture should write a UGLIR text dump.');
      await t.expectArtifactExists('msl/TemplateFunctionClassCallbackPass.msl', 'Policy callback fixture should write UGLIR-derived MSL.');
      await t.expectArtifactNotExists('hlsl/TemplateFunctionClassCallbackPass.hlsl', 'Policy callback fixture should not write UGLIR-derived HLSL.');
      await t.expectArtifactExists('spv/TemplateFunctionClassCallbackPass.raw.spvasm', 'Policy callback fixture should write raw direct SPIR-V disassembly for writer diagnostics.');
      await t.expectArtifactExists('spv/TemplateFunctionClassCallbackPass.spvasm', 'Policy callback fixture should write direct SPIR-V disassembly.');
      await t.expectFileContains('uglir/TemplateFunctionClassCallbackPass.uglir.txt', 'runCallback__T', 'UGLIR should contain concrete runCallback function-template specializations.');
      await t.expectFileContains('uglir/TemplateFunctionClassCallbackPass.uglir.txt', 'EvenCallback.init', 'UGLIR should contain the even policy init helper.');
      await t.expectFileContains('uglir/TemplateFunctionClassCallbackPass.uglir.txt', 'AlwaysCallback.init', 'UGLIR should contain the always policy init helper.');
      await t.expectFileContains('uglir/TemplateFunctionClassCallbackPass.uglir.txt', 'type "TemplateFunctionClassCallbackHelpers::Context"', 'UGLIR should contain the policy Context struct type.');
      await t.expectFileContains('msl/TemplateFunctionClassCallbackPass.msl', 'struct TemplateFunctionClassCallbackHelpers__Context', 'MSL should emit the Context struct definition.');
      await t.expectFileContains('spv/TemplateFunctionClassCallbackPass.raw.spvasm', 'OpFunctionCall', 'Raw direct SPIR-V should lower policy calls as helper function calls before optimization.');
      await t.expectFileContains('spv/TemplateFunctionClassCallbackPass.spvasm', 'OpStore', 'Direct SPIR-V should store the transformed policy result.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates concepts/requires success through Clang-instantiated helpers. */
function createExperimentalUglirConceptsRequiresPolicyCase() {
  return createFixtureCase({
    id: 'experimental-uglir-concepts-requires-policy',
    title: 'Experimental UGLIR C++20: concepts/requires accepted helpers lower after Clang instantiation',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'cpp20', 'concepts', 'requires'],
    fixtureDir: 'experimental-uglir-concepts-requires-policy',
    sourceFile: 'ExperimentalUGLIRConceptsRequiresPolicy.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the experimental compute pipeline on a constrained helper template whose requires clause has already passed Clang semantic analysis.',
    validates: [
      'Concept and requires syntax does not leak into UGLIR.',
      'Only the instantiated helper and policy method are lowered.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('generate_result.hpp', 'Concepts/requires fixture should generate host artifacts.');
      await t.expectArtifactExists('uglir/ExperimentalUGLIRConceptsRequiresPolicyPass.uglir.txt', 'Concepts/requires fixture should write a UGLIR text dump.');
      await t.expectFileContains('uglir/ExperimentalUGLIRConceptsRequiresPolicyPass.uglir.txt', 'applyPolicy__T', 'UGLIR should contain the instantiated constrained helper.');
      await t.expectFileContains('uglir/ExperimentalUGLIRConceptsRequiresPolicyPass.uglir.txt', 'AddFivePolicy.transform', 'UGLIR should contain the resolved policy method helper.');
      await t.expectFileNotContains('uglir/ExperimentalUGLIRConceptsRequiresPolicyPass.uglir.txt', 'TransformPolicy', 'UGLIR should not preserve concept-only AST symbols.');
      await t.expectFileNotContains('uglir/ExperimentalUGLIRConceptsRequiresPolicyPass.uglir.txt', 'requires TransformPolicy', 'UGLIR should not preserve requires-clause AST syntax.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRConceptsRequiresPolicyPass.spvasm', 'Concepts/requires fixture should write direct SPIR-V disassembly.');
    }
  });
}

/** Creates the positive UGLIR fixture that validates non-escaping lambda lowering. */
function createExperimentalUglirLambdaComputeCase() {
  return createFixtureCase({
    id: 'experimental-uglir-lambda-compute',
    title: 'Experimental UGLIR C++20: non-escaping lambdas lower into internal helper calls',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'cpp20', 'lambda', 'spirv'],
    fixtureDir: 'experimental-uglir-lambda-compute',
    sourceFile: 'ExperimentalUGLIRLambdaCompute.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Runs the experimental compute pipeline on immediate and local non-escaping lambdas with value captures and a resource write.',
    validates: [
      'Each supported lambda lowers into an internal UGLIR helper.',
      'Capture values become explicit helper parameters.',
      'MSL and direct SPIR-V emit helper calls instead of preserving C++ lambda syntax.'
    ],
    verify: async (t) => {
      await t.expectArtifactExists('generate_result.hpp', 'Lambda fixture should generate host artifacts.');
      await t.expectArtifactExists('uglir/ExperimentalUGLIRLambdaComputePass.uglir.txt', 'Lambda fixture should write a UGLIR text dump.');
      await t.expectArtifactExists('msl/ExperimentalUGLIRLambdaComputePass.msl', 'Lambda fixture should write UGLIR-derived MSL.');
      await t.expectArtifactNotExists('hlsl/ExperimentalUGLIRLambdaComputePass.hlsl', 'Lambda fixture should not write UGLIR-derived HLSL.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRLambdaComputePass.raw.spvasm', 'Lambda fixture should write raw direct SPIR-V disassembly for writer diagnostics.');
      await t.expectArtifactExists('spv/ExperimentalUGLIRLambdaComputePass.spvasm', 'Lambda fixture should write direct SPIR-V disassembly.');
      await t.expectFileContains('uglir/ExperimentalUGLIRLambdaComputePass.uglir.txt', '.lambda0', 'UGLIR should contain the first lowered lambda helper.');
      await t.expectFileContains('uglir/ExperimentalUGLIRLambdaComputePass.uglir.txt', 'capture_base', 'UGLIR lambda helper should expose value capture parameters.');
      await t.expectFileContains('uglir/ExperimentalUGLIRLambdaComputePass.uglir.txt', 'capture_result', 'UGLIR lambda helper should expose the captured result parameter.');
      await t.expectFileContains('msl/ExperimentalUGLIRLambdaComputePass.msl', 'lambda', 'MSL should contain sanitized lambda helper calls.');
      await t.expectFileContains('spv/ExperimentalUGLIRLambdaComputePass.raw.spvasm', 'OpFunctionCall', 'Raw direct SPIR-V should lower lambda calls as helper function calls before optimization.');
    }
  });
}

/** Verifies the common experimental direct-SPIR-V artifact policy for one fixture output. */
async function expectExperimentalSpirvOnlyPolicy(t, stems) {
  await t.expectArtifactExists('generate_result.hpp', 'Experimental fixture should write the generated host artifact.');
  await t.expectFileNotContains('generate_result.hpp', 'hlslSource', 'Generated shader artifact should not expose legacy HLSL source fields.');
  await t.expectArtifactNotExists('hlsl', 'Experimental UGLIR should not write HLSL debug artifacts.');

  for (const stem of stems) {
    await t.expectArtifactExists(`spv/${stem}.raw.spvasm`, `${stem} should write raw direct SPIR-V disassembly for writer diagnostics.`);
    await t.expectArtifactExists(`spv/${stem}.spvasm`, `${stem} should write optimized direct SPIR-V disassembly for runtime artifact diagnostics.`);
    await t.expectArtifactExists(`spv/${stem}.raw.spv.txt`, `${stem} should write a raw direct SPIR-V word dump.`);
    await t.expectArtifactExists(`spv/${stem}.spv.txt`, `${stem} should write an optimized direct SPIR-V word dump.`);
  }
}

/** Creates the UGLIR fixture that locks structured scalar, vector, matrix, swizzle, and construct metadata. */
function createExperimentalUglirSymbolicValueTypesCase() {
  const stem = 'ExperimentalUGLIRSymbolicValueTypesPass';
  return createFixtureCase({
    id: 'experimental-uglir-symbolic-value-types',
    title: 'Experimental UGLIR: symbolic value type metadata',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'value-types', 'spirv', 'msl'],
    fixtureDir: 'experimental-uglir-symbolic-value-types',
    sourceFile: 'ExperimentalUGLIRSymbolicValueTypes.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Compiles a minimal compute shader that exercises structured value-type metadata instead of backend string parsing.',
    validates: [
      'UGLIR text and JSON expose scalar kind, vector width, matrix shape, and construct metadata.',
      'MSL and direct SPIR-V are generated from the structured value-type metadata.',
      'Experimental HLSL remains bypassed.'
    ],
    verify: async (t) => {
      await expectExperimentalSpirvOnlyPolicy(t, [stem]);
      await t.expectArtifactExists(`uglir/${stem}.uglir.txt`, 'Value-type fixture should write a UGLIR text dump.');
      await t.expectArtifactExists(`msl/${stem}.msl`, 'Value-type fixture should write UGLIR-derived MSL.');

      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'scalar_kind half', 'UGLIR text should describe half values with scalar_kind metadata.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'scalar_kind float', 'UGLIR text should describe float values with scalar_kind metadata.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'vector_width 4', 'UGLIR text should describe vector width metadata.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'matrix 3x3', 'UGLIR text should describe matrix dimensions.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'construct_kind vector_from_components', 'UGLIR text should expose normalized vector construct metadata.');

      await t.expectFileContains(`msl/${stem}.msl`, 'half4', 'MSL should emit half vectors from structured type metadata.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpTypeFloat 16', 'Raw direct SPIR-V should declare native half from structured type metadata.');
    }
  });
}

/** Creates the UGLIR fixture that locks structured resource metadata and backend declarations. */
function createExperimentalUglirSymbolicResourcesCase() {
  const stem = 'ExperimentalUGLIRSymbolicResourcesPass';
  return createFixtureCase({
    id: 'experimental-uglir-symbolic-resources',
    title: 'Experimental UGLIR: symbolic resource metadata',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'resources', 'spirv', 'msl'],
    fixtureDir: 'experimental-uglir-symbolic-resources',
    sourceFile: 'ExperimentalUGLIRSymbolicResources.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Compiles a compute shader that declares buffers, uniforms, sampled textures, storage textures, and a sampler through structured UGLIR resource metadata.',
    validates: [
      'UGLIR reflection exposes resource kind, access mode, texture dimension, texture format, and set/binding.',
      'MSL uses the argument-buffer ABI and direct SPIR-V emits descriptor/image/storage markers.',
      'Experimental HLSL remains bypassed.'
    ],
    verify: async (t) => {
      await expectExperimentalSpirvOnlyPolicy(t, [stem]);
      await t.expectArtifactExists(`uglir/${stem}.uglir.txt`, 'Resource fixture should write a UGLIR text dump.');
      await t.expectArtifactExists(`msl/${stem}.msl`, 'Resource fixture should write UGLIR-derived MSL.');

      const text = await t.readArtifact(`uglir/${stem}.uglir.txt`);
      t.recordCheck('UGLIR text dump should expose structured resource kinds, dimensions, formats, and bindings.', (
        text.includes('kind storage_buffer') &&
        text.includes('kind uniform_buffer') &&
        text.includes('kind texture') &&
        text.includes('kind storage_texture') &&
        text.includes('kind sampler') &&
        text.includes('access read_write') &&
        text.includes('texture_dimension "2d_array"') &&
        text.includes('texture_dimension "3d"') &&
        text.includes('texture_format "RGBA8Unorm"') &&
        text.includes('binding 9')
      ), text);

      await t.expectFileContains(`msl/${stem}.msl`, '[[buffer(0)]]', 'MSL should bind the single bind group through the Metal argument-buffer slot.');
      await t.expectFileContains(`msl/${stem}.msl`, '[[id(9)]]', 'MSL argument buffer should preserve the highest resource binding id.');
      await t.expectFileContains(`msl/${stem}.msl`, 'uint3(bindGroup->arrayTexture.get_width(), bindGroup->arrayTexture.get_height(), bindGroup->arrayTexture.get_array_size())', 'MSL array-texture getDimensions should return width, height, and layer count as a uint3.');
      await t.expectFileContains(`msl/${stem}.msl`, 'uint3(bindGroup->volumeTexture.get_width(), bindGroup->volumeTexture.get_height(), bindGroup->volumeTexture.get_depth())', 'MSL volume-texture getDimensions should return width, height, and depth as a uint3.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'DescriptorSet 0', 'Raw direct SPIR-V should decorate resources with descriptor set metadata.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'Binding 9', 'Raw direct SPIR-V should decorate storageVolume with binding metadata.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpImageWrite', 'Raw direct SPIR-V should emit storage image writes.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpImageSampleExplicitLod', 'Raw direct SPIR-V should emit explicit sampled texture operations that are valid in compute.');
    }
  });
}

/** Checks stage semantics on an uninstantiated member record of a shader class template. */
function createExperimentalUglirNestedStageOutputCase() {
  return createFixtureCase({
    id: 'experimental-uglir-nested-stage-output',
    title: 'Experimental UGLIR: nested template stage output',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'stage-io', 'render', 'spirv', 'msl'],
    fixtureDir: 'experimental-uglir-nested-stage-output',
    sourceFile: 'NestedStageOutput.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Instantiates factory-referenced shader entries and nested stage records, retaining only the selected if constexpr branch.',
    validates: ['Both direct backends retain nested template stage fields without synthetic Metal Y negation.'],
    verify: async (t) => {
      const vertexStem = 'NestedStagePass__I0__vertex';
      const fragmentStem = 'NestedStagePass__I0__fragment';
      await expectExperimentalSpirvOnlyPolicy(t, [vertexStem, fragmentStem]);
      await t.expectFileContains(`msl/${vertexStem}.msl`, '[[position]]', 'Nested vertex output must retain its position semantic.');
      await t.expectFileNotContains(`msl/${vertexStem}.msl`, '.position.y = -', 'Nested vertex output must not emit synthetic Metal Y negation.');
      await t.expectFileContains(`spv/${vertexStem}.raw.spvasm`, 'BuiltIn Position', 'Nested vertex output must retain the SPIR-V position decoration.');
      await t.expectFileContains(`spv/${vertexStem}.raw.spvasm`, 'Location 1', 'Nested indexed varyings must retain their locations.');
    }
  });
}

/** Creates the UGLIR fixture that locks symbolic stage IO and builtin semantic metadata. */
function createExperimentalUglirStageIOSemanticsCase() {
  const vertexStem = 'ExperimentalUGLIRStageIOSemanticsPass__vertex';
  const fragmentStem = 'ExperimentalUGLIRStageIOSemanticsPass__fragment';
  return createFixtureCase({
    id: 'experimental-uglir-stage-io-semantics',
    title: 'Experimental UGLIR: symbolic stage IO semantics',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'stage-io', 'render', 'spirv', 'msl'],
    fixtureDir: 'experimental-uglir-stage-io-semantics',
    sourceFile: 'ExperimentalUGLIRStageIOSemantics.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Compiles a minimal render shader that exercises VertexID, InstanceID, VertexInput0, Position, AttributeN, color, and depth metadata.',
    validates: [
      'UGLIR dumps include semanticKind and semanticIndex for stage inputs and outputs.',
      'MSL and SPIR-V map the symbolic semantics to native stage ABI markers.',
      'Experimental HLSL remains bypassed.'
    ],
    verify: async (t) => {
      await expectExperimentalSpirvOnlyPolicy(t, [vertexStem, fragmentStem]);
      await t.expectArtifactExists(`uglir/${vertexStem}.uglir.txt`, 'Stage IO vertex module should write a UGLIR text dump.');
      await t.expectArtifactExists(`uglir/${fragmentStem}.uglir.txt`, 'Stage IO fragment module should write a UGLIR text dump.');

      const vertexText = await t.readArtifact(`uglir/${vertexStem}.uglir.txt`);
      const fragmentText = await t.readArtifact(`uglir/${fragmentStem}.uglir.txt`);
      t.recordCheck('Vertex UGLIR dump should expose builtin and indexed semantic metadata.', (
        vertexText.includes('semantic "VertexID"') &&
        vertexText.includes('semantic "InstanceID"') &&
        vertexText.includes('semantic "VertexInput0"') &&
        vertexText.includes('semantic "Position"') &&
        vertexText.includes('semantic "Attribute1"')
      ), vertexText);
      t.recordCheck('Fragment UGLIR dump should expose stage input, color output, and depth output metadata.', (
        fragmentText.includes('semantic "StageInput"') &&
        fragmentText.includes('semantic "Color"') &&
        fragmentText.includes('semantic "Depth"')
      ), fragmentText);

      await t.expectFileContains(`msl/${vertexStem}.msl`, '[[vertex_id]]', 'MSL vertex entry should map VertexID to Metal vertex_id.');
      await t.expectFileContains(`msl/${vertexStem}.msl`, '[[instance_id]]', 'MSL vertex entry should map InstanceID to Metal instance_id.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, '[[stage_in]]', 'MSL fragment entry should materialize the stage input record.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, '[[depth(less)]]', 'MSL fragment output should expose native depth(less) for the active DepthStencilAttachmentWritePattern::Less field.');
      await t.expectFileContains(`spv/${vertexStem}.raw.spvasm`, 'OpEntryPoint Vertex', 'Raw direct SPIR-V should declare a vertex entry point.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpEntryPoint Fragment', 'Raw direct SPIR-V should declare a fragment entry point.');
      await t.expectFileContains(`spv/${vertexStem}.raw.spvasm`, 'BuiltIn VertexIndex', 'Raw direct SPIR-V should decorate VertexID with VertexIndex.');
      await t.expectFileContains(`spv/${vertexStem}.raw.spvasm`, 'BuiltIn InstanceIndex', 'Raw direct SPIR-V should decorate InstanceID with InstanceIndex.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'DepthReplacing', 'Raw direct SPIR-V should declare depth replacement only for the active native depth output.');
    }
  });
}

/** Compiles the backend readback shaders and verifies ordinary ABI declarations and explicit atomic addressing. */
function createAtomicStorageCase(sourceDir, embedMetallib = true) {
  const stems = ['AtomicStorageVectorPass', 'AtomicStoragePublicationPass'];
  return createFixtureCase({
    id: 'uglir-atomic-storage', title: 'UGLIR atomics preserve storage addresses, value copies, and ordering',
    group: 'uglir', labels: ['uglir', 'atomic', 'regression', 'compute', 'msl', 'spirv'],
    fixtureDir: 'atomic-storage', sourceFile: 'AtomicStorageCodegen.hpp',
    extraIncludeDirs: [path.join(sourceDir, 'tests/rhi_cases')],
    uglcArgs: ['--shader-pipeline=uglir', ...(embedMetallib ? ['--emit-metallib=on'] : []), '--dsl-dir=' + path.join(sourceDir, 'tests/rhi_cases')],
    description: 'Compiles the exact GPU regressions for vector/scalar atomics, copied values, strong CAS, and cross-workgroup publication.',
    verify: async (t) => {
      await expectExperimentalSpirvOnlyPolicy(t, stems);
      const source = await t.readArtifact('msl/AtomicStorageVectorPass.msl');
      t.recordCheck('Vector components use scalar storage pointers with the correct address space.',
        source.includes('((device uint*)&(') && source.includes('((device int*)&(') &&
        source.includes('(*(device atomic_uint*)&(') && source.includes('(*(threadgroup atomic_uint*)&('),
        'Expected operation-local device and workgroup atomic views and scalar vector accesses.');
      t.recordCheck('Resource, struct, and workgroup declarations retain ordinary data types.',
        source.includes('uint4 counters;') && source.includes('uint scalar;') &&
        source.includes('threadgroup uint shared[4]') && !source.includes('atomic_uint scalar;'),
        'Expected ordinary buffer and workgroup storage declarations.');
      t.recordCheck('Invocation-local copies and configuration fields do not acquire implicit atomic reads.',
        !source.includes('atomicLoad(snapshot.') && !source.includes('atomicLoad(configuration.') &&
        !source.includes('atomicLoad(copy.'), 'Copied values must remain ordinary values.');
      t.recordCheck('Strong compare-exchange retries weak failures and scoped fences retain ordering.',
        source.includes('expected == compare') &&
        source.includes('mem_flags::mem_device, memory_order_seq_cst, thread_scope_device') &&
        source.includes('mem_flags::mem_threadgroup, memory_order_seq_cst, thread_scope_threadgroup') &&
        !source.includes('atomic_thread_fence(mem_flags::mem_device, memory_order_relaxed)'),
        'Expected strong CAS and effective fences for both storage scopes.');
      await t.expectFileContains('spv/AtomicStorageVectorPass.raw.spvasm', 'OpAtomicCompareExchange',
        'Vulkan retains strong compare-exchange.');
      await t.expectFileContains('spv/AtomicStoragePublicationPass.raw.spvasm', 'OpMemoryBarrier',
        'Explicit publication fences remain visible in unoptimized SPIR-V.');
    }
  });
}

/** Creates the UGLIR fixture that locks compute-safe intrinsic call metadata. */
function createExperimentalUglirIntrinsicCallKindsComputeCase() {
  const stem = 'ExperimentalUGLIRIntrinsicCallKindsComputePass';
  return createFixtureCase({
    id: 'experimental-uglir-intrinsic-call-kinds-compute',
    title: 'Experimental UGLIR: compute intrinsic call kinds',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'intrinsic-call-kind', 'compute', 'spirv'],
    fixtureDir: 'experimental-uglir-intrinsic-call-kinds-compute',
    sourceFile: 'ExperimentalUGLIRIntrinsicCallKindsCompute.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Compiles compute-safe math, bitcast, barrier, atomic, all, sign, and sincos calls through structured IntrinsicCallKind metadata.',
    validates: [
      'UGLIR dump exposes intrinsicKind strings backed by IntrinsicCallKind metadata.',
      'Raw direct SPIR-V includes the expected intrinsic instruction families.',
      'Optimized SPIR-V exists and experimental HLSL remains bypassed.'
    ],
    verify: async (t) => {
      await expectExperimentalSpirvOnlyPolicy(t, [stem]);
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic math_sincos', 'UGLIR text should classify sincos as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic atomic_add', 'UGLIR text should classify atomicAdd as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic group_memory_barrier_with_group_sync', 'UGLIR text should classify group sync barrier as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic math_all', 'UGLIR text should classify all(boolN) as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic math_sign', 'UGLIR text should classify sign(halfN) as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic bitcast_asuint', 'UGLIR text should classify asuint as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic bitcast_asfloat', 'UGLIR text should classify asfloat as an intrinsic call.');
      await t.expectFileContains(`uglir/${stem}.uglir.txt`, 'intrinsic math_atan2', 'UGLIR text should classify atan2 as an intrinsic call.');

      await t.expectFileContains(`spv/${stem}.raw.spvasm`, ' Sin ', 'Raw direct SPIR-V should emit sine for sincos.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, ' Cos ', 'Raw direct SPIR-V should emit cosine for sincos.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpAtomicIAdd', 'Raw direct SPIR-V should emit an atomic add.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpControlBarrier', 'Raw direct SPIR-V should emit a control barrier.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpBitcast', 'Raw direct SPIR-V should emit bitcasts.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'OpAll', 'Raw direct SPIR-V should lower all(boolN) to OpAll.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, 'FSign', 'Raw direct SPIR-V should lower sign(halfN) through GLSL.std.450.');
      await t.expectFileContains(`spv/${stem}.raw.spvasm`, ' Atan2 ', 'Raw direct SPIR-V should lower atan2 through GLSL.std.450.');
    }
  });
}

/** Creates the UGLIR fixture that locks fragment texture and derivative intrinsic call metadata. */
function createExperimentalUglirIntrinsicCallKindsFragmentCase() {
  const vertexStem = 'ExperimentalUGLIRIntrinsicCallKindsFragmentPass__vertex';
  const fragmentStem = 'ExperimentalUGLIRIntrinsicCallKindsFragmentPass__fragment';
  return createFixtureCase({
    id: 'experimental-uglir-intrinsic-call-kinds-fragment',
    title: 'Experimental UGLIR: fragment intrinsic call kinds',
    group: 'uglir',
    labels: ['uglir', 'uglir', 'intrinsic-call-kind', 'fragment', 'texture', 'spirv', 'msl'],
    fixtureDir: 'experimental-uglir-intrinsic-call-kinds-fragment',
    sourceFile: 'ExperimentalUGLIRIntrinsicCallKindsFragment.hpp',
    uglcArgs: ['--shader-pipeline=uglir'],
    expectedExitCode: 0,
    description: 'Compiles fragment texture, derivative, dimensions, discard, and clip calls through structured IntrinsicCallKind metadata.',
    validates: [
      'UGLIR dump exposes texture, derivative, dimensions, discard, and clip intrinsic call kinds.',
      'MSL emits native texture APIs, derivatives, and the clip helper.',
      'Raw direct SPIR-V emits image, derivative, discard, and conditional clip kill operations.'
    ],
    verify: async (t) => {
      await expectExperimentalSpirvOnlyPolicy(t, [vertexStem, fragmentStem]);
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic texture_sample', 'UGLIR text should classify texture sample as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic texture_sample_level', 'UGLIR text should classify sampleLevel as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic texture_sample_grad', 'UGLIR text should classify sampleGrad as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic texture_gather_red', 'UGLIR text should classify gatherRed as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic texture_read', 'UGLIR text should classify texture read as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic texture_get_dimensions', 'UGLIR text should classify getDimensions as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic math_ddx', 'UGLIR text should classify ddx as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic math_ddy', 'UGLIR text should classify ddy as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic discard_fragment', 'UGLIR text should classify discard_fragment as an intrinsic call.');
      await t.expectFileContains(`uglir/${fragmentStem}.uglir.txt`, 'intrinsic clip', 'UGLIR text should classify clip as an intrinsic call.');

      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'dfdx', 'MSL should lower ddx to dfdx.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'dfdy', 'MSL should lower ddy to dfdy.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'sample(', 'MSL should emit native texture sampling.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'level(', 'MSL should emit explicit level sampling.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'gradient2d', 'MSL should emit explicit gradient sampling.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'gather', 'MSL should emit texture gather.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'discard_fragment', 'MSL should emit fragment discard.');
      await t.expectFileContains(`msl/${fragmentStem}.msl`, 'UGLC_clip', 'MSL should lower clip to the prelude helper.');

      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpImageSampleImplicitLod', 'Raw direct SPIR-V should emit implicit-lod sampling.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpImageSampleExplicitLod', 'Raw direct SPIR-V should emit explicit-lod sampling.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'Grad', 'Raw direct SPIR-V should include gradient image operands.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpImageGather', 'Raw direct SPIR-V should emit texture gather.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpImageFetch', 'Raw direct SPIR-V should emit texture read/load.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpImageQuerySize', 'Raw direct SPIR-V should emit texture dimensions query.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpDPdx', 'Raw direct SPIR-V should emit ddx.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpDPdy', 'Raw direct SPIR-V should emit ddy.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpKill', 'Raw direct SPIR-V should emit discard.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpBranchConditional', 'Raw direct SPIR-V should emit conditional control flow for clip.');
      await t.expectFileContains(`spv/${fragmentStem}.raw.spvasm`, 'OpAny', 'Raw direct SPIR-V should reduce vector clip comparisons with OpAny.');
    }
  });
}

async function expectSnippetsInOrder(t, relativePath, snippets, description) {
  let content = '';
  try {
    content = await t.readArtifact(relativePath);
  } catch (error) {
    t.recordCheck(description, false, `Missing artifact: ${relativePath}`);
    return false;
  }

  let searchStart = 0;
  for (const snippet of snippets) {
    const index = content.indexOf(snippet, searchStart);
    if (index === -1) {
      t.recordCheck(description, false, `Could not find expected text in order: ${snippet}`);
      return false;
    }
    searchStart = index + snippet.length;
  }

  t.recordCheck(description, true, `Confirmed ordered snippets in ${relativePath}`);
  return true;
}

/**
 * Extracts the embedded MSL and HLSL source payloads from one generated shader artifact header.
 */
async function readGeneratedShaderSources(t, relativePath) {
  let content = '';
  try {
    content = await t.readArtifact(relativePath);
  } catch (error) {
    t.recordCheck(`Read generated shader sources from ${relativePath}.`, false, `Missing artifact: ${relativePath}`);
    return { mslSource: '', hlslSource: '' };
  }

  const mslOpenMarker = '__UGL__Global__MSLHeader + R"GVM_MSL(';
  const mslStart = content.indexOf(mslOpenMarker);
  const mslContentStart = mslStart === -1 ? -1 : mslStart + mslOpenMarker.length;
  const mslEnd = mslContentStart === -1 ? -1 : content.indexOf(')GVM_MSL",', mslContentStart);
  const mslSource = mslContentStart === -1 || mslEnd === -1 ? '' : content.slice(mslContentStart, mslEnd);
  return { mslSource, hlslSource: '' };
}

async function readSpirvWordArray(t, relativePath, arrayName, description) {
  let content = '';
  try {
    content = await t.readArtifact(relativePath);
  } catch (error) {
    t.recordCheck(description, false, `Missing artifact: ${relativePath}`);
    return null;
  }

  const escapedArrayName = arrayName.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
  const arrayPattern = new RegExp(`static constexpr uint32_t ${escapedArrayName}\\[\\] = \\{([\\s\\S]*?)\\n\\s*\\};`);
  const match = arrayPattern.exec(content);
  if (!match) {
    t.recordCheck(description, false, `Missing SPIR-V word array: ${arrayName}`);
    return null;
  }

  const words = [];
  for (const wordMatch of match[1].matchAll(/0x([0-9A-Fa-f]+)u?/g)) {
    words.push(Number.parseInt(wordMatch[1], 16) >>> 0);
  }

  if (words.length < 5 || words[0] !== 0x07230203) {
    t.recordCheck(description, false, `${arrayName} does not look like a SPIR-V module.`);
    return null;
  }

  return words;
}

function spirvHasInstruction(words, opcode, predicate) {
  for (let offset = 5; offset < words.length;) {
    const instruction = words[offset];
    const wordCount = instruction >>> 16;
    const currentOpcode = instruction & 0xffff;
    if (wordCount === 0 || offset + wordCount > words.length) {
      return false;
    }

    if (currentOpcode === opcode && predicate(words, offset, wordCount)) {
      return true;
    }
    offset += wordCount;
  }

  return false;
}

async function expectSpirvHasTypeFloatWidth(t, relativePath, arrayName, width, description) {
  const words = await readSpirvWordArray(t, relativePath, arrayName, description);
  if (!words) {
    return false;
  }

  const found = spirvHasInstruction(words, 22, (moduleWords, offset, wordCount) => wordCount >= 3 && moduleWords[offset + 2] === width);
  t.recordCheck(description, found, found
    ? `Found OpTypeFloat ${width} in ${arrayName}.`
    : `Did not find OpTypeFloat ${width} in ${arrayName}.`);
  return found;
}

async function expectSpirvHasCapability(t, relativePath, arrayName, capability, description) {
  const words = await readSpirvWordArray(t, relativePath, arrayName, description);
  if (!words) {
    return false;
  }

  const found = spirvHasInstruction(words, 17, (moduleWords, offset, wordCount) => wordCount >= 2 && moduleWords[offset + 1] === capability);
  t.recordCheck(description, found, found
    ? `Found SPIR-V capability ${capability} in ${arrayName}.`
    : `Did not find SPIR-V capability ${capability} in ${arrayName}.`);
  return found;
}

/** Verifies public pipeline selection locks UGLIR as the sole shader pipeline. */
function createPipelineSelectionCases() {
  return [
    { id: 'default', args: [], pipeline: 'UGLIR' },
    { id: 'legacy', args: ['--shader-pipeline=legacy'], error: 'Legacy shader pipeline has been removed; --shader-pipeline must be uglir.' },
    { id: 'uglir', args: ['--shader-pipeline=uglir'], pipeline: 'UGLIR' },
    { id: 'removed-alias', args: ['--experimental-uglir-shader-pipeline'], error: 'does not exist' },
    { id: 'removed-optimization', args: ['--experimental-uglir-no-spirv-optimization'], error: 'does not exist' },
    { id: 'duplicate', args: ['--shader-pipeline=uglir', '--shader-pipeline=legacy'], error: 'Specify --shader-pipeline only once' },
    { id: 'invalid', args: ['--shader-pipeline=invalid'], error: '--shader-pipeline must be uglir.' }
  ].map(spec => createFixtureCase({
    id: `shader-pipeline-${spec.id}`, title: `Public shader pipeline: ${spec.id}`,
    group: 'regressions', labels: ['pipeline', 'regression'],
    fixtureDir: 'compute-basic', sourceFile: 'ComputeBasic.hpp', uglcArgs: spec.args,
    expectedExitCode: spec.error ? 1 : 0, description: 'Locks UGLIR as the sole shader pipeline without fallback.',
    verify: async (t) => {
      if (spec.error) {
        await t.expectStepOutputContains('uglc', spec.error, 'Invalid pipeline selection must fail explicitly.');
        await t.expectArtifactNotExists('generate_result.hpp', 'Selection failure must not publish an artifact.');
      } else {
        await t.expectStepOutputContains('uglc', `UGLC shader pipeline: ${spec.pipeline}`, 'The requested pipeline must actually be selected.');
        await t.expectArtifactExists('generate_result.hpp', 'Compilation must publish a host artifact.');
        const provenance = JSON.parse(await t.readArtifact('shader-compilation.json'));
        t.recordCheck('Default UGLIR is formal and never falls back.', provenance.pipeline === 'UGLIR' && !("experimental" in provenance) && provenance.fallbackUsed === false);
        await t.expectArtifactExists('spv/ComputeBasicPass.spvasm', 'UGLIR must emit direct SPIR-V.');
      }
    }
  }));
}

export function getTestRegistry(sourceDir, profile) {
  const embedMetallib = profile?.embedMetallib ?? (process.platform === 'darwin');
  return [
    ...[
      ['projection-write', 'InvalidTaskProjectionWrite.hpp', 'Deferred task field projections cannot be assigned'],
      ['view-export', 'InvalidTaskViewExport.hpp', 'GPU results must export the parent Texture allocation'],
      ['texture-cpu', 'InvalidTaskTextureCpu.hpp', 'CPU graph tasks cannot contain GPU resources'],
      ['attachment-export', 'InvalidTaskAttachmentExport.hpp', 'Graph results require CPU values or Buffer/Texture allocation handles'],
      ['resource', 'InvalidTaskResource.hpp', 'CPU graph tasks cannot contain GPU resources'],
      ['buffer-element', 'InvalidTaskBufferElement.hpp', 'CPU graph tasks cannot contain GPU resources'],
      ['render-mutable', 'InvalidTaskRenderMutable.hpp', 'RenderNode build must use const configuration'],
      ['render-node-const', 'InvalidTaskRenderNodeConst.hpp', 'Explicit RenderNode parameter must have non-const reference type RenderNode &.'],
      ['render-node-cpu', 'InvalidTaskRenderNodeCpu.hpp', 'UGL::RenderNode can only be passed by mutable reference to RenderNode methods.'],
      ['buffer-cpu', 'InvalidTaskBufferCpu.hpp', 'CPU graph tasks cannot contain GPU resources'],
      ['reference', 'InvalidTaskReference.hpp', 'pointers, references'],
      ['address', 'InvalidTaskAddress.hpp', 'address-of'],
      ['global', 'InvalidTaskGlobal.hpp', 'shared global or static storage'],
      ['static-member', 'InvalidTaskStaticMember.hpp', 'shared global or static storage'],
      ['pointer-call', 'InvalidTaskPointerCall.hpp', 'pointer-valued calls'],
      ['destructor-effect', 'InvalidTaskDestructorEffect.hpp', 'shared global or static storage'],
      ['container-ctor-effect', 'InvalidTaskContainerCtorEffect.hpp', 'shared global or static storage'],
      ['default-arg-effect', 'InvalidTaskDefaultArgEffect.hpp', 'shared global or static storage'],
      ['mutable-constant', 'InvalidTaskMutableConstant.hpp', 'mutable subobjects'],
      ['function-pointer', 'InvalidTaskFunctionPointer.hpp', 'function pointer'],
      ['native-effect', 'InvalidTaskNativeEffect.hpp', 'no complete source effect contract'],
      ['transitive-resource', 'InvalidTaskTransitiveResource.hpp', 'CPU graph tasks cannot contain GPU resources'],
      ['render-set-cpu', 'InvalidTaskRenderSetCpu.hpp', 'CPU graph tasks cannot contain GPU resources or graph runtime objects: UGL::RenderSet.'],
      ['render-set-render-node', 'InvalidTaskRenderSetRenderNode.hpp', 'RenderNode cannot invoke host-only RenderSet mutation method'],
      ['render-set-view-export', 'InvalidTaskRenderSetViewExport.hpp', 'GPU graph results cannot export RenderSetView handles; consume RenderSetView inside GPU render nodes instead.'],
      ['render-node-resource-map', 'InvalidTaskRenderNodeResourceMap.hpp', 'RenderNode cannot invoke host-only resource mutation or mapping method']
    ].map(([suffix, sourceFile, diagnostic]) => createFixtureCase({
      id: `invalid-task-${suffix}`,
      title: `Task graph rejects ${suffix}`,
      group: 'diagnostics',
      labels: ['diagnostic', 'task-graph', 'ownership', 'effects'],
      fixtureDir: `invalid-task-${suffix}`,
      sourceFile,
      description: 'Checks the unified graph CPU value and transitive effect contract before native code generation.',
      uglcArgs: ['--shader-pipeline=uglir'],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', diagnostic, 'Graph diagnostics must identify the invalid ownership or effect.');
        await t.expectStepOutputContains('uglc', sourceFile, 'Graph diagnostics must identify the source file.');
      }
    })),
    ...createConstructorArgumentCases(),
    ...createPipelineSelectionCases(),
    ...[
      { id: 'float3-storage', sourceFile: 'Float3Storage.hpp', diagnostic: 'MSL/Metal StructuredBuffer buffer layout mismatch' },
      { id: 'struct-tail-storage', sourceFile: 'StructTailStorage.hpp', diagnostic: 'implicit tail padding' },
      { id: 'scalar-vector-storage', sourceFile: 'ScalarVectorStorage.hpp', diagnostic: 'DSL/C++ offset = 4 bytes' },
      { id: 'three-component-matrix-storage', sourceFile: 'ThreeComponentMatrixStorage.hpp', diagnostic: 'DSL/C++ size = 24 bytes' },
      { id: 'narrow-uniform-matrix', sourceFile: 'NarrowUniformMatrix.hpp', diagnostic: 'matrix with stride 8 not satisfying alignment to 16' }
    ].map(layout => createBufferLayoutDiagnosticCase({ ...layout,
      id: `experimental-uglir-invalid-layout-${layout.id}` })),
    createFixtureCase({
      id: 'render-basic-success',
      title: 'Render smoke: texture bind group and fragment target generation',
      group: 'smoke',
      labels: ['smoke', 'render', 'bindgroup', 'visibility'],
      fixtureDir: 'render-basic',
      sourceFile: 'RenderBasic.hpp',
      description: 'Uses a minimal texture+sampler render class to verify the main render codegen path still produces vertex/fragment visibility, explicit bind-group resource bindings, vertex layout, and render target setup.',
      validates: [
        'UGLC can generate `generate_result.hpp` and `exports.hpp` for a valid render DSL fixture.',
        'Bind-group visibility for a render-only bind group includes both vertex and fragment stages.',
        'Vertex attribute layout, explicit bind-group resource bindings, and fragment target array generation remain intact.'
      ],
      watchouts: [
        'This case is the quickest signal if core render pipeline generation regresses after visitor changes.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Generated render header should exist.');
        await t.expectArtifactExists('exports.hpp', 'Generated exports header should exist.');
        await t.expectArtifactExists('dsl_single_header.hpp', 'Merged DSL single-header artifact should exist by default.');
        await t.expectFileContains('dsl_single_header.hpp', 'class RenderBasicPass final : public IRenderClass', 'Merged DSL single-header should contain the original DSL class declaration.');
        await t.expectFileNotContains('dsl_single_header.hpp', 'struct ShaderArtifact', 'Merged DSL single-header should not contain generated shader artifact support.');
        await t.expectFileContains('generate_result.hpp', 'struct ShaderArtifact', 'Generated headers should define the shared shader artifact bundle support type.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact vertexShaderArtifact', 'Render fixtures should emit a structured vertex shader artifact bundle.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t vertexShaderArtifact_SpirvWords[] = {', 'Render vertex stages should embed compiled SPIR-V into the generated header.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t fragmentShaderArtifact_SpirvWords[] = {', 'Render fragment stages should embed compiled SPIR-V into the generated header.');
        await t.expectFileContains('spv/RenderBasicPass__vertex.spvasm', 'Location 0', 'Render vertex SPIR-V should preserve vertex-input location 0.');
        await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'DescriptorSet 0', 'Render fragment SPIR-V should emit DescriptorSet 0 for bind-group resources.');
        await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'Binding 1', 'Render fragment SPIR-V should emit Binding 1 for the sampled texture.');
        await t.expectFileContains('spv/RenderBasicPass__fragment.spvasm', 'Binding 0', 'Render fragment SPIR-V should emit Binding 0 for the sampler.');
        await t.expectFileContains('generate_result.hpp', 'inline GVM::RHI::ShaderModuleDescriptor MakeShaderModuleDescriptor(', 'Generated shader artifact support should expose a shared shader-module descriptor helper.');
        await t.expectFileContains('generate_result.hpp', 'descriptor.code = artifact.mslSource;', 'Generated shader module descriptors should always preserve the MSL payload.');
        await t.expectFileContains('generate_result.hpp', 'descriptor.spirv.assign(artifact.spv, artifact.spv + artifact.spvWordCount);', 'Generated shader module descriptors should forward embedded SPIR-V payloads when present.');
        await t.expectFileContains('generate_result.hpp', 'createShaderModule(UGLC::Generated::MakeShaderModuleDescriptor("RenderBasicPassVertexShader", vertexShaderArtifact))', 'Render create() code should use the shared shader-module descriptor helper for the vertex stage.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].binding = 1', 'Bind-group layout entry 0 should follow the explicit [[Binding1]] annotation.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[1].binding = 0', 'Bind-group layout entry 1 should follow the explicit [[Binding0]] annotation.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].visibility = GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment', 'Render bind-group visibility should include both vertex and fragment.');
        await t.expectFileContains('generate_result.hpp', 'texture0 [[id(1)]]', 'Generated MSL bind-group resources should use the explicit [[Binding1]] id.');
        await t.expectFileContains('generate_result.hpp', 'sampler0 [[id(0)]]', 'Generated MSL bind-group resources should use the explicit [[Binding0]] id.');
        await t.expectFileContains('generate_result.hpp', 'fragmentState.targets.resize(1)', 'Render fixture should allocate exactly one color target.');
        await t.expectFileContains('generate_result.hpp', 'vertexState.buffers[0].attributes[0].shaderLocation = 0', 'First vertex attribute should stay bound to shader location 0.');
        await t.expectFileContains('generate_result.hpp', 'vertexState.buffers[0].attributes[1].shaderLocation = 1', 'Second vertex attribute should stay bound to shader location 1.');
      }
    }),
    createFixtureCase({
      id: 'dsl-single-header-disabled',
      title: 'Artifact option: merged DSL single-header can be disabled',
      group: 'artifacts',
      labels: ['artifact', 'dsl', 'single-header', 'cli'],
      fixtureDir: 'render-basic',
      sourceFile: 'RenderBasic.hpp',
      uglcArgs: ['--emit-dsl-single-header=off'],
      description: 'Confirms the default merged DSL artifact can be disabled without affecting the generated runtime headers.',
      validates: [
        '`--emit-dsl-single-header=off` suppresses only `dsl_single_header.hpp`.',
        'The normal generated runtime header and exports header are still emitted.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Generated render header should still exist when merged DSL output is disabled.');
        await t.expectArtifactExists('exports.hpp', 'Generated exports header should still exist when merged DSL output is disabled.');
        await t.expectArtifactNotExists('dsl_single_header.hpp', 'Merged DSL single-header artifact should not be written when disabled.');
      }
    }),
    createFixtureCase({
      id: 'invalid-dsl-single-header-option',
      title: 'Diagnostic: merged DSL single-header option validates on/off',
      group: 'diagnostics',
      labels: ['diagnostic', 'artifact', 'dsl', 'single-header', 'cli'],
      fixtureDir: 'render-basic',
      sourceFile: 'RenderBasic.hpp',
      uglcArgs: ['--emit-dsl-single-header=maybe'],
      description: 'Confirms UGLC rejects invalid values for the merged DSL single-header command-line switch.',
      expectedExitCode: 1,
      validates: [
        '`--emit-dsl-single-header` accepts only on/off values.',
        'Invalid values fail explicitly before artifacts are emitted with ambiguous configuration.'
      ],
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', '--emit-dsl-single-header', 'Diagnostic output should name the invalid option.');
        await t.expectStepOutputContains('uglc', 'on/off', 'Diagnostic output should state the accepted on/off values.');
      }
    }),
    createFixtureCase({
      id: 'invalid-implicit-half-conversion',
      title: 'Diagnostic: half scalar construction must be explicit',
      group: 'diagnostics',
      labels: ['diagnostic', 'shader', 'half', 'conversion', 'typing'],
      fixtureDir: 'invalid-implicit-half-conversion',
      sourceFile: 'InvalidImplicitHalfConversion.hpp',
      description: 'Confirms shader code cannot copy-initialize half from a float literal.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'no viable conversion', 'Clang should reject implicit float-to-half copy initialization.');
        await t.expectStepOutputContains('uglc', 'half', 'Diagnostic output should name the half destination type.');
      }
    }),
    createFixtureCase({
      id: 'invalid-implicit-vector-precision-conversion',
      title: 'Diagnostic: vector precision conversion must be explicit',
      group: 'diagnostics',
      labels: ['diagnostic', 'shader', 'half', 'vector', 'conversion', 'typing'],
      fixtureDir: 'invalid-implicit-vector-precision-conversion',
      sourceFile: 'InvalidImplicitVectorPrecisionConversion.hpp',
      description: 'Confirms shader code cannot copy-initialize a half vector from a float vector.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'no viable conversion', 'Clang should reject implicit float-vector to half-vector copy initialization.');
        await t.expectStepOutputContains('uglc', 'half4', 'Diagnostic output should name the half4 destination type.');
      }
    }),
    createFixtureCase({
      id: 'invalid-implicit-framebuffer-payload-conversion',
      title: 'Diagnostic: framebuffer payload precision conversion must be explicit',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'framebuffer', 'half', 'conversion', 'typing'],
      fixtureDir: 'invalid-implicit-framebuffer-payload-conversion',
      sourceFile: 'InvalidImplicitFramebufferPayloadConversion.hpp',
      description: 'Confirms ColorAttachment payload assignment follows the same explicit precision-conversion rule as ordinary shader values.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', "no viable overloaded '='", 'Clang should reject implicit float4 assignment to a half4 framebuffer payload.');
        await t.expectStepOutputContains('uglc', 'ColorAttachment', 'Diagnostic output should identify the framebuffer attachment assignment.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-class-helper-method',
      title: 'Diagnostic: RenderClass cannot declare helper methods',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'shader-class', 'validation'],
      fixtureDir: 'invalid-render-class-helper-method',
      sourceFile: 'InvalidRenderClassHelperMethod.hpp',
      description: 'Confirms IRenderClass only accepts constructor, vertex, and fragment methods.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject helper methods declared on RenderClass.');
        await t.expectStepOutputContains('uglc', 'InvalidRenderClassHelperMethod.hpp', 'Diagnostic output should identify the invalid render helper source.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-class-create-overload',
      title: 'Diagnostic: RenderClass cannot declare create overload helpers',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'shader-class', 'validation', 'create'],
      fixtureDir: 'invalid-render-class-create-overload',
      sourceFile: 'InvalidRenderClassCreateOverload.hpp',
      description: 'Confirms IRenderClass accepts only the annotated constructor create method and rejects ordinary create overloads.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'RenderClass "InvalidRenderClassCreateOverloadPass" cannot declare helper method "create"', 'Diagnostic output should name the invalid create overload.');
        await t.expectStepOutputContains('uglc', 'Only the selected constructor and shader entry methods are allowed.', 'Diagnostic output should explain that ordinary shader-class methods are not part of the DSL surface.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-class-helper-method',
      title: 'Diagnostic: PixelLocalRenderClass cannot declare helper methods',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'shader-class', 'validation'],
      fixtureDir: 'invalid-pixel-local-class-helper-method',
      sourceFile: 'InvalidPixelLocalClassHelperMethod.hpp',
      description: 'Confirms IPixelLocalRenderClass only accepts constructor and pixel methods.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject helper methods declared on PixelLocalRenderClass.');
        await t.expectStepOutputContains('uglc', 'InvalidPixelLocalClassHelperMethod.hpp', 'Diagnostic output should identify the invalid pixel-local helper source.');
      }
    }),
    createFixtureCase({
      id: 'invalid-compute-class-helper-method',
      title: 'Diagnostic: ComputeClass cannot declare helper methods',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'shader-class', 'validation'],
      fixtureDir: 'invalid-compute-class-helper-method',
      sourceFile: 'InvalidComputeClassHelperMethod.hpp',
      description: 'Confirms IComputeClass only accepts constructor and compute methods.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject helper methods declared on ComputeClass.');
        await t.expectStepOutputContains('uglc', 'InvalidComputeClassHelperMethod.hpp', 'Diagnostic output should identify the invalid compute helper source.');
      }
    }),
    createFixtureCase({
      id: 'invalid-dsl-reserved-vertex-binding',
      title: 'Diagnostic: shader binding variables cannot use reserved DSL name vertex',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'dsl', 'reserved-identifier', 'binding'],
      fixtureDir: 'invalid-dsl-reserved-vertex-binding',
      sourceFile: 'InvalidDSLReservedVertexBinding.hpp',
      description: 'Confirms shader-class BindGroup/RenderSet binding variables cannot use `vertex` as their shader-visible name.',
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGL DSL reserves variable identifier "vertex" for shader stage names.', 'Diagnostic output should explain that vertex is a DSL-reserved variable identifier.');
        await t.expectStepOutputContains('uglc', 'Rename shader binding variable "vertex"', 'Diagnostic output should identify the shader binding variable role.');
      }
    }),
    createFixtureCase({
      id: 'pixel-local-deferred-screen',
      title: 'Render feature: pixel-local deferred lighting renderPass phase',
      group: 'render-feature',
      labels: ['render-feature', 'render', 'pixel-local', 'deferred', 'node'],
      fixtureDir: 'pixel-local-deferred-screen',
      sourceFile: 'PixelLocalDeferredScreen.hpp',
      description: 'Covers the node-test render-feature category for the pixel-local deferred path: GBuffer, Lighting, Tonemap, pixelLocalPass, nextPixelLocalPass, and queue->renderPass phase lowering.',
      validates: [
        'UGLC accepts the strict pixel-local DSL names and renderPass phase syntax.',
        'Raster GBuffer lowers to GVM::Core::IRenderClass, while pixel-only Lighting and Tonemap lower to GVM::Core::IPixelLocalRenderClass.',
        'Lighting and tonemap pixel passes read only the previous in-tile attachments they actually use through [[PixelLocalInput]] and Vulkan SubpassInput lowering.',
        'The generated renderer uses pixelLocalPass and nextPixelLocalPass inside queue->renderPass from the node render-feature category.'
      ],
      watchouts: [
        'The matching visual validation belongs to the GVM render-feature window suite, so this node case stays focused on generated source and host compilation.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated pixel-local render-feature header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Pixel-local deferred screen fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'queue->renderPass("PixelLocalDeferredScreen", deferredFrame, GVM::Core::pixelLocalPass(', 'Renderer should submit the pixel-local phase through queue->renderPass.');
        await t.expectFileContains('generate_result.hpp', 'class PixelLocalGBufferPass : public GVM::Core::IRenderClass', 'GBuffer should lower as a normal raster render class that can participate in pixelLocalPass.');
        await t.expectFileOccurrenceCount('generate_result.hpp', 'public GVM::Core::IPixelLocalRenderClass', 2, 'Lighting and tonemap should lower to GVM::Core::IPixelLocalRenderClass.');
        await t.expectFileNotContains('generate_result.hpp', 'this->pixelLocal = true', 'Generated pixel-local passes should rely on explicit pipelineDescriptor.pixelLocalAttachmentAccess metadata instead of a dead host-side flag.');
        await t.expectFileContains('generate_result.hpp', 'gbufferPass->run(3u, 1u, 0u, 0u)', 'Pixel-local phase should preserve ordinary raster draw tasks.');
        await t.expectFileOccurrenceCount('generate_result.hpp', 'GVM::Core::nextPixelLocalPass()', 2, 'Pixel-local phase should mark two subpass boundaries.');
        await t.expectFileContains('generate_result.hpp', 'lightingPass->run()', 'Lighting should draw the full attachment extent in the pixel-local phase.');
        await t.expectFileContains('generate_result.hpp', 'tonemapPass->run()', 'Tonemap should draw the full attachment extent in the pixel-local phase.');
        await t.expectFileNotContains('generate_result.hpp', ['lightingPass->run', '(width, height)'].join(''), 'Lighting should no longer carry an explicit pixel extent.');
        await t.expectFileNotContains('generate_result.hpp', ['tonemapPass->run', '(width, height)'].join(''), 'Tonemap should no longer carry an explicit pixel extent.');
        await t.expectFileNotContains('generate_result.hpp', 'GVM::Core::pixelLocalTasks', 'Generated output should not use the old pixelLocalTasks API.');
        await t.expectFileNotContains('generate_result.hpp', 'class PixelLocalGBufferPass : public GVM::Core::IPixelLocalRenderClass', 'GBuffer should no longer lower as a pixel-only render class.');
        await t.expectFileNotContains('generate_result.hpp', 'tasks.drawPixels', 'Generated output should not use removed pixel-local builder methods.');
        await t.expectFileNotContains('generate_result.hpp', 'PixelLocalPassTaskDescriptor<', 'Generated output should not use typed pixel-local task descriptors.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact fragmentShaderArtifact', 'Pixel-local passes should still emit fragment-stage shader artifacts.');
        await t.expectFileContains('generate_result.hpp', 'fragmentShaderArtifact_SpirvWords', 'Pixel-local fragment shaders should embed SPIR-V for the Vulkan path.');
        await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpCapability InputAttachment', 'Lighting SPIR-V should declare InputAttachment capability for Vulkan subpass inputs.');
        await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'InputAttachmentIndex 0', 'Lighting SPIR-V should bind albedo at input attachment index 0.');
        await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'InputAttachmentIndex 1', 'Lighting SPIR-V should bind gbufferDepth at input attachment index 1.');
        await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'OpImageRead', 'Lighting SPIR-V should read pixel-local subpass inputs via OpImageRead.');
        await t.expectFileContains('spv/PixelLocalTonemapPass__pixel.spvasm', 'InputAttachmentIndex 0', 'Tonemap SPIR-V should compact its lighting input attachment to index 0.');
        await t.expectFileNotContains('spv/PixelLocalTonemapPass__pixel.spvasm', 'InputAttachmentIndex 1', 'Tonemap SPIR-V should not keep a sparse input attachment index.');
        await t.expectFileContains('msl/PixelLocalLightingPass__pixel.msl', 'fragment PixelLocalDeferredFrame', 'Default MSL pixel-local path should emit a framebuffer-fetch fragment entry.');
        await t.expectFileContains('msl/PixelLocalLightingPass__pixel.msl', '[[color(0)]]', 'Default MSL pixel-local path should read previous pixel-local attachments through framebuffer fetch color inputs.');
        await t.expectFileNotContains('generate_result.hpp', ['PixelLocalDeferredFrame_PixelLocal', 'Imageblock'].join(''), 'MSL pixel-local code should not emit the removed framebuffer struct.');
        await t.expectFileNotContains('generate_result.hpp', ['image', 'block<PixelLocalDeferredFrame_PixelLocal', 'Imageblock'].join(''), 'MSL pixel-local code should not emit removed local-storage parameters.');
        await t.expectFileNotContains('generate_result.hpp', 'kernel void fragmentMain', 'MSL pixel-local code should emit a fragment entry, not a kernel entry.');
        await t.expectFileNotContains('generate_result.hpp', 'inputValue.depth = _UGLC_currentPixel.depth;', 'MSL must not materialize native depth as a pixel-local input value.');
        await t.expectFileNotContains('generate_result.hpp', '[[depth(any)]]', 'MSL pixel-local framebuffer-fetch inputs must not contain native depth fields.');
        await t.expectFileNotContains('generate_result.hpp', 'pixelLocalAttachmentAccess.depthRead', 'Pipeline metadata should not expose unsupported native depth reads.');
        await t.expectFileContains('spv/PixelLocalGBufferPass__fragment.spvasm', 'Location 0', 'GBuffer SPIR-V should write albedo to Location 0.');
        await t.expectFileContains('spv/PixelLocalGBufferPass__fragment.spvasm', 'Location 1', 'GBuffer SPIR-V should write gbufferDepth to Location 1.');
        await t.expectFileContains('spv/PixelLocalLightingPass__pixel.spvasm', 'Location 2', 'Lighting SPIR-V should write lighting to Location 2.');
        await t.expectFileContains('spv/PixelLocalTonemapPass__pixel.spvasm', 'Location 3', 'Tonemap SPIR-V should write present to Location 3.');
      }
    }),
    createFixtureCase({
      id: 'pixel-local-clip',
      title: 'Render feature: pixel-local clip builtin lowers in pixel passes',
      group: 'render-feature',
      labels: ['render-feature', 'render', 'pixel-local', 'clip', 'node'],
      fixtureDir: 'pixel-local-clip',
      sourceFile: 'PixelLocalClip.hpp',
      description: 'Covers `clip()` inside IPixelLocalRenderClass::pixel() while preserving pixelLocalPass and full-attachment run() lowering.',
      validates: [
        'UGLC accepts clip inside pixel-local pixel shader entries.',
        'The generated renderer still uses pixelLocalPass and nextPixelLocalPass.',
        'The pixel-local shader source lowers clip through backend-native HLSL and MSL paths.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated pixel-local clip header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Pixel-local clip fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'queue->renderPass("PixelLocalClip", frame, GVM::Core::pixelLocalPass(', 'Renderer should submit the clip pass through pixelLocalPass.');
        await t.expectFileContains('generate_result.hpp', 'gbufferPass->run(3u, 1u, 0u, 0u)', 'Pixel-local clip phase should preserve the raster producer draw task.');
        await t.expectFileContains('generate_result.hpp', 'GVM::Core::nextPixelLocalPass()', 'Pixel-local clip phase should keep the explicit phase boundary.');
        await t.expectFileContains('generate_result.hpp', 'lightingPass->run()', 'Pixel-local clip pass should draw the full attachment extent.');
        await t.expectFileContains('generate_result.hpp', 'clip(', 'HLSL pixel-local source should lower clip to the native HLSL intrinsic.');
        await t.expectFileContains('generate_result.hpp', 'UGLC_clip', 'MSL pixel-local source should lower clip to the prelude helper.');
        await t.expectFileNotContains('generate_result.hpp', ['lightingPass->run', '(width, height)'].join(''), 'Pixel-local clip pass should not gain an extent-based run API.');
      }
    }),
    createFixtureCase({
      id: 'render-vertex-only',
      title: 'Regression: vertex-only render classes do not synthesize fragment pipeline state',
      group: 'regressions',
      labels: ['regression', 'render', 'vertex-only', 'pipeline'],
      fixtureDir: 'render-vertex-only',
      sourceFile: 'RenderVertexOnly.hpp',
      description: 'Covers the vertex-only render path so optional fragment support does not regress back into unconditional fragment shader creation.',
      validates: [
        'Render classes without a fragment entry still generate successfully.',
        'Generated create() code does not reference `fragmentShaderArtifact`, fragment shader module creation, or fragment state setup.',
        'The generated header stays syntactically valid for host compilation.'
      ],
      watchouts: [
        'Without this regression, vertex-only or future depth-only passes can silently pick up undefined fragment references during code generation.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated vertex-only render header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Vertex-only render fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact vertexShaderArtifact', 'Vertex-only render fixture should still emit a vertex shader artifact bundle.');
        await t.expectFileContains('generate_result.hpp', 'uint32_t spvWordCount = 0', 'Generated shader artifact support should reserve a stable SPIR-V slot.');
        await t.expectFileNotContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact fragmentShaderArtifact', 'Vertex-only render fixture should not synthesize a fragment shader artifact bundle.');
        await t.expectFileNotContains('generate_result.hpp', 'createShaderModule({.label = "RenderVertexOnlyPassFragmentShader"', 'Vertex-only render fixture should not create a fragment shader module.');
        await t.expectFileNotContains('generate_result.hpp', 'this->pipelineDescriptor.fragment = fragmentState', 'Vertex-only render fixture should not synthesize fragment state assignment.');
      }
    }),
    createFixtureCase({
      id: 'render-discard-fragment',
      title: 'Regression: fragment discard builtin lowers to backend-native shader code',
      group: 'regressions',
      labels: ['regression', 'render', 'fragment', 'discard', 'hlsl', 'msl'],
      fixtureDir: 'render-discard-fragment',
      sourceFile: 'RenderDiscardFragment.hpp',
      description: 'Covers `UGL::discard_fragment()` and unqualified `discard_fragment()` inside a fragment shader so the DSL builtin lowers to backend-native fragment discard instructions instead of leaking as a fake function call.',
      validates: [
        'Fragment shaders using the discard builtin generate successfully for both MSL and HLSL/SPIR-V.',
        'HLSL lowers the DSL call to the `discard` statement.',
        'MSL lowers the DSL call to `discard_fragment()` without retaining the `UGL::` qualifier.'
      ],
      watchouts: [
        'If this regresses, DXC can fail on an unresolved `discard_fragment()` symbol or Metal can see a qualified `UGL::discard_fragment()` call.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Discard fragment fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t fragmentShaderArtifact_SpirvWords[] = {', 'Fragment discard fixture should still embed compiled SPIR-V.');
        await t.expectFileContains('spv/RenderDiscardFragmentPass__fragment.spvasm', 'OpKill', 'SPIR-V fragment shader should lower discard_fragment() to OpKill.');
        await t.expectFileContains('msl/RenderDiscardFragmentPass__fragment.msl', 'discard_fragment();', 'MSL fragment source should lower discard_fragment() to the native Metal discard call.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::discard_fragment', 'Generated shader sources must not leak the DSL-qualified discard builtin.');
      }
    }),
    createFixtureCase({
      id: 'render-clip-fragment',
      title: 'Regression: fragment clip builtin lowers to backend-native shader code',
      group: 'regressions',
      labels: ['regression', 'render', 'fragment', 'clip', 'hlsl', 'msl'],
      fixtureDir: 'render-clip-fragment',
      sourceFile: 'RenderClipFragment.hpp',
      description: 'Covers qualified scalar `UGL::clip()` and unqualified vector `clip()` inside a normal fragment shader.',
      validates: [
        'Fragment shaders using clip generate successfully for both MSL and HLSL/SPIR-V.',
        'HLSL lowers the DSL call to the native `clip` intrinsic.',
        'MSL lowers the DSL call to the prelude `UGLC_clip` helper.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Clip fragment fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t fragmentShaderArtifact_SpirvWords[] = {', 'Fragment clip fixture should still embed compiled SPIR-V.');
        await t.expectFileContains('spv/RenderClipFragmentPass__fragment.spvasm', 'OpKill', 'SPIR-V fragment shader should lower clip() to conditional OpKill.');
        await t.expectFileContains('msl/RenderClipFragmentPass__fragment.msl', 'UGLC_clip(', 'MSL fragment source should lower clip() to the prelude helper.');
        await t.expectFileContains('generate_result.hpp', 'discard_fragment();', 'MSL clip helper should discard fragments when the clip test fails.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::clip', 'Generated shader sources must not leak the DSL-qualified clip builtin.');
      }
    }),
    createFixtureCase({
      id: 'do-stmt-macro-regression',
      title: 'Regression: do-while macro statements lower through shared AST statement translation',
      group: 'regressions',
      labels: ['regression', 'statements', 'macros', 'host'],
      fixtureDir: 'do-stmt-macro-regression',
      sourceFile: 'DoStmtMacroRegression.hpp',
      description: 'Covers host-side helper code that expands a common `do { ... } while (0)` macro inside a render class constructor path so BaseASTVisitor keeps lowering `clang::DoStmt` instead of failing with an unsupported-statement diagnostic.',
      validates: [
        'UGLC generates successfully when a host helper method contains a `do { ... } while (0)` macro expansion.',
        'The generated host header preserves a concrete `do` / `while (0)` statement sequence instead of bailing out during AST lowering.'
      ],
      watchouts: [
        'This is the exact statement shape produced by logging and assertion macros in larger downstream render fixtures.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'DoStmt regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'do', 'Generated host code should contain the lowered do-statement keyword.');
        await t.expectFileContains('generate_result.hpp', 'while (0)', 'Generated host code should preserve the macro-style do-while condition.');
        await t.expectFileNotContains('generate_result.hpp', 'does not support statement "DoStmt"', 'DoStmt lowering should no longer fall back to the unsupported-statement placeholder.');
      }
    }),
    createFixtureCase({
      id: 'template-helper-operator-regression',
      title: 'Regression: shader helper templates can keep dependent operator lookups unresolved until instantiation',
      group: 'regressions',
      labels: ['regression', 'templates', 'shader', 'operators', 'ast'],
      fixtureDir: 'template-helper-operator-regression',
      sourceFile: 'TemplateHelperOperatorRegression.hpp',
      description: 'Covers a namespace-scoped helper template that performs vector arithmetic on a dependent `T`, matching the AST shape used by downstream tessellation helpers such as `Tess::berp`.',
      validates: [
        'UGLC still generates successfully when shader code references a helper function template whose body contains dependent operator lookup expressions.',
        'The generated output keeps the helper template definition instead of failing on `UnresolvedLookupExpr` during reference collection or shader emission.'
      ],
      watchouts: [
        'Without this regression, helper templates that work in downstream integrations can start failing after unrelated visitor or diagnostics refactors.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Template helper regression fixture should generate successfully.');
        await t.expectFileContains('msl/TemplateHelperOperatorRegressionPass__vertex.msl', 'TemplateHelperOperatorRegressionHelpers__berp__TUGL_float4', 'MSL should specialize and emit the namespace-scoped helper template.');
        await t.expectFileContains('msl/TemplateHelperOperatorRegressionPass__vertex.msl', 'u.x * (b - a)', 'Generated helper body should preserve the first dependent arithmetic grouping.');
        await t.expectFileContains('msl/TemplateHelperOperatorRegressionPass__vertex.msl', 'u.y * (c - a)', 'Generated helper body should preserve the second dependent arithmetic grouping.');
        await t.expectArtifactExists('spv/TemplateHelperOperatorRegressionPass__vertex.spvasm', 'Vertex stage should emit validated SPIR-V for the template helper.');
      }
    }),
    createFixtureCase({
      id: 'temporary-string-label-regression',
      title: 'Regression: temporary host string chains inside parentheses still lower through c_str() calls',
      group: 'regressions',
      labels: ['regression', 'host', 'temporary', 'string', 'ast'],
      fixtureDir: 'temporary-string-label-regression',
      sourceFile: 'TemporaryStringLabelRegression.hpp',
      description: 'Covers host-side temporary string concatenation wrapped in parentheses before a trailing `.c_str()` member call, matching the AST shape used by downstream texture-view labels.',
      validates: [
        'UGLC still generates successfully when host code calls `.c_str()` on a parenthesized temporary string expression.',
        'The generated host output keeps the full concatenation chain instead of failing on `ParenExpr` / `CXXBindTemporaryExpr` wrappers.'
      ],
      watchouts: [
        'Without this regression, host utility code that formats labels through temporary EASTL strings can fail after expression-wrapper refactors.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Temporary string label regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'viewDescriptor.label = (', 'Generated host code should keep the parenthesized temporary string assignment.');
        await t.expectFileContains('generate_result.hpp', '"Hiz_"', 'Generated host code should preserve the string-prefix literal in the temporary chain.');
        await t.expectFileContains('generate_result.hpp', 'eastl::to_string(mipOffset)).c_str();', 'Generated host code should keep the temporary string concatenation feeding the trailing c_str() call.');
      }
    }),
    createFixtureCase({
      id: 'host-expression-precedence-regression',
      title: 'Regression: host C++ expression lowering preserves grouped infix operands',
      group: 'regressions',
      labels: ['regression', 'host', 'expressions', 'precedence', 'operators'],
      fixtureDir: 'host-expression-precedence-regression',
      sourceFile: 'HostExpressionPrecedenceRegression.hpp',
      description: 'Covers host-side constructor expressions such as `(heightSamples.size() - 1u) * 0.05f`, where dropping the grouping changes C++ operator precedence and silently changes runtime values.',
      validates: [
        'UGLC keeps user-authored grouping around lower-precedence infix operands when the parent expression has higher precedence.',
        'Host C++ overloaded binary operator lowering uses the same grouped operand policy as builtin binary operators.',
        'The generated host header does not rewrite `(a - b) * c` into `a - b * c`.'
      ],
      watchouts: [
        'This is a semantic regression guard: the generated C++ can still compile after losing parentheses, so ordinary build-only checks do not catch it.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated host precedence regression header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Host expression precedence fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', '(heightSamples.size() - 1u) * 0.05f', 'Generated host code should preserve grouping for the height-sample spacing expression.');
        await t.expectFileNotContains('generate_result.hpp', 'heightSamples.size() - 1u * 0.05f', 'Generated host code must not let multiplication bind to the subtraction RHS.');
        await t.expectFileContains('generate_result.hpp', '(base - offset) * 0.50f', 'Generated host code should preserve grouping for overloaded binary operators as well.');
        await t.expectFileNotContains('generate_result.hpp', 'base - offset * 0.50f', 'Overloaded operator lowering must not drop grouping before multiplication.');
      }
    }),
    createFixtureCase({
      id: 'render-blend-state-regression',
      title: 'Regression: render BlendState lowers from UGL pipeline types to GVM::RHI pipeline types',
      group: 'regressions',
      labels: ['regression', 'render', 'pipeline', 'blend-state', 'host-compile'],
      fixtureDir: 'render-blend-state-regression',
      sourceFile: 'RenderBlendStateRegression.hpp',
      description: 'Covers the render-class constructor path that configures blend state through the DSL-facing `UGL::BlendState` family before calling `IRenderClass::setBlendState(...)`.',
      validates: [
        'UGLC rewrites `UGL::BlendState`, `BlendComponent`, `BlendFactor`, and `BlendOperation` to their `GVM::RHI` equivalents in generated host code.',
        'Generated render headers remain host-compilable when a constructor calls `setBlendState(...)` with a local DSL blend-state variable.',
        'Existing `CullMode` translation stays consistent alongside the new blend-state lowering.'
      ],
      watchouts: [
        'Without this regression, generated render headers can still compile for passes that never touch blend state while silently breaking any downstream pass that configures alpha blending.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated blend-state render header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Blend-state regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'GVM::RHI::BlendState blendState = {', 'Generated host code should rewrite the local BlendState variable to GVM::RHI.');
        await t.expectFileContains('generate_result.hpp', 'blendState.color.operation = GVM::RHI::BlendOperation::Add;', 'Generated host code should rewrite BlendOperation enum references.');
        await t.expectFileContains('generate_result.hpp', 'blendState.color.srcFactor = GVM::RHI::BlendFactor::SrcAlpha;', 'Generated host code should rewrite BlendFactor enum references.');
        await t.expectFileContains('generate_result.hpp', 'blendState.alpha.dstFactor = GVM::RHI::BlendFactor::OneMinusSrcAlpha;', 'Generated host code should keep alpha blend factors on GVM::RHI types too.');
        await t.expectFileContains('generate_result.hpp', 'setBlendState(0u, blendState);', 'Generated host code should still call the runtime blend-state mutator.');
        await t.expectFileContains('generate_result.hpp', 'setCullMode(GVM::RHI::CullMode::Back);', 'CullMode translation should continue to target GVM::RHI in the same constructor.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::BlendState blendState', 'Generated host code should no longer leak DSL BlendState types into runtime-facing constructors.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::BlendOperation::', 'Generated host code should no longer leak DSL BlendOperation enums.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::BlendFactor::', 'Generated host code should no longer leak DSL BlendFactor enums.');
      }
    }),
    createFixtureCase({
      id: 'render-depth-compare-function-regression',
      title: 'Regression: render depth compare function is explicit pipeline state',
      group: 'regressions',
      labels: ['regression', 'render', 'depth', 'pipeline', 'compare-function', 'host-compile'],
      fixtureDir: 'render-depth-compare-function-regression',
      sourceFile: 'RenderDepthCompareFunctionRegression.hpp',
      description: 'Covers the breaking-change path where depth write patterns only control shader depth-output semantics and the pipeline compare function is set explicitly through IRenderClass::setDepthCompareFunction(...).',
      validates: [
        'UGLC rewrites DSL CompareFunction values to GVM::RHI when lowering setDepthCompareFunction(...).',
        'DepthStencilAttachmentWritePattern::Less still lowers to the shader depth-output semantic.',
        'Generated depth state does not infer pipeline compare from the depth write pattern.'
      ],
      watchouts: [
        'Without this regression, render passes can accidentally depend on the removed pattern-to-compare coupling.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated explicit depth-compare render header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Depth compare function fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'setDepthCompareFunction(GVM::RHI::CompareFunction::LessEqual);', 'Generated host code should lower the explicit compare mutator call to GVM::RHI.');
        await t.expectFileContains('spv/RenderDepthCompareFunctionPass__fragment.spvasm', 'DepthLess', 'Depth write pattern should still control the SPIR-V depth execution mode.');
        await t.expectFileContains('msl/RenderDepthCompareFunctionPass__fragment.msl', 'float depth [[depth(less)]];', 'Depth write pattern should still control the MSL depth output attribute.');
        await t.expectFileNotContains('generate_result.hpp', '.depthCompare = GVM::RHI::CompareFunction::Less', 'Generated depth state must not infer compare from DepthStencilAttachmentWritePattern::Less.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::CompareFunction::', 'Generated host code should not leak DSL CompareFunction enums.');
      }
    }),
    createFixtureCase({
      id: 'render-depth-write-enabled-regression',
      title: 'Regression: render depth write enabled is explicit pipeline state',
      group: 'regressions',
      labels: ['regression', 'render', 'depth', 'pipeline', 'depth-write', 'host-compile'],
      fixtureDir: 'render-depth-write-enabled-regression',
      sourceFile: 'RenderDepthWriteEnabledRegression.hpp',
      description: 'Covers the render-class constructor path that disables pipeline depth writes through IRenderClass::setDepthWriteEnabled(...).',
      validates: [
        'Generated render constructors preserve the explicit setDepthWriteEnabled(false) call.',
        'The explicit depth-write mutator runs after default depth state initialization and before render pipeline creation.',
        'DepthStencilAttachmentWritePattern::Less still lowers to shader depth-output semantics.'
      ],
      watchouts: [
        'Without this regression, generated pipelines can keep the default depth write state even when a render pass explicitly disables depth writes.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated explicit depth-write render header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Depth write enabled fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'setDepthCompareFunction(GVM::RHI::CompareFunction::LessEqual);', 'Generated host code should still lower the explicit compare mutator call to GVM::RHI.');
        await t.expectFileContains('generate_result.hpp', 'setDepthWriteEnabled(false);', 'Generated host code should preserve the explicit depth-write mutator call.');
        await t.expectFileContainsInOrder(
          'generate_result.hpp',
          [
            'this->pipelineDescriptor.depthStencil = depthStencilState',
            'setDepthWriteEnabled(false);',
            'this->pipeline = this->mDevice->createRenderPipeline(this->pipelineDescriptor)'
          ],
          'Depth write mutator should override generated depth state before pipeline creation.'
        );
        await t.expectFileContains('spv/RenderDepthWriteEnabledPass__fragment.spvasm', 'DepthLess', 'Depth write pattern should still control the SPIR-V depth execution mode.');
        await t.expectFileContains('msl/RenderDepthWriteEnabledPass__fragment.msl', 'float depth [[depth(less)]];', 'Depth write pattern should still control the MSL depth output attribute.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::CompareFunction::', 'Generated host code should not leak DSL CompareFunction enums.');
      }
    }),
    createFixtureCase({
      id: 'sampler-descriptor-compare-regression',
      title: 'Regression: SamplerDescriptor and CompareFunction lower to GVM::RHI for createSampler',
      group: 'regressions',
      labels: ['regression', 'host', 'sampler', 'descriptor', 'compare-function', 'host-compile'],
      fixtureDir: 'sampler-descriptor-compare-regression',
      sourceFile: 'SamplerDescriptorCompareRegression.hpp',
      description: 'Covers the host-side device path where callers build a DSL `SamplerDescriptor`, assign `CompareFunction`, and pass it into `Device::createSampler(...)`.',
      validates: [
        'UGLC rewrites `UGL::SamplerDescriptor` and `UGL::CompareFunction` to `GVM::RHI` in generated host code.',
        'Both local-descriptor variables and direct designated-init `createSampler({...})` calls stay host-compilable.',
        'Existing address/filter enum lowering keeps working in the same sampler construction flow.'
      ],
      watchouts: [
        'Without this regression, sampler creation can look fine for descriptors that never touch compare mode, while shadow/depth sampling paths fail only when host code finally sets `compare`.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated sampler-descriptor host header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Sampler descriptor regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'GVM::RHI::SamplerDescriptor descriptor = {', 'Generated host code should rewrite the local SamplerDescriptor variable to GVM::RHI.');
        await t.expectFileContains('generate_result.hpp', 'descriptor.compare = GVM::RHI::CompareFunction::LessEqual;', 'Generated host code should rewrite CompareFunction assignments on local sampler descriptors.');
        await t.expectFileContains('generate_result.hpp', 'samplerFromDescriptor = device->createSampler(descriptor);', 'Generated host code should still pass the translated descriptor into createSampler.');
        await t.expectFileContains('generate_result.hpp', '.compare = GVM::RHI::CompareFunction::GreaterEqual', 'Generated host code should also rewrite CompareFunction inside designated sampler initializers.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::SamplerDescriptor', 'Generated host code should no longer leak DSL SamplerDescriptor types into runtime-facing calls.');
        await t.expectFileNotContains('generate_result.hpp', 'UGL::CompareFunction::', 'Generated host code should no longer leak DSL CompareFunction enums.');
      }
    }),
    createFixtureCase({
      id: 'host-sampler-record-preserves-body',
      title: 'Regression: host records with Sampler fields keep their method bodies',
      group: 'regressions',
      labels: ['regression', 'host', 'sampler', 'uobject', 'resource-classification', 'host-compile'],
      fixtureDir: 'host-sampler-record-preserves-body',
      sourceFile: 'HostSamplerRecordPreservesBody.hpp',
      description: 'Covers ordinary host objects that cache UGL::Sampler handles while also creating bind groups from those samplers.',
      validates: [
        'UGL::Sampler fields lower to GVM::RHI::Sampler in generated host records.',
        'Host record constructors and getters are preserved instead of being replaced by shader-only empty shells.',
        'Shader-resource behavior shell detection does not treat sampler-only host records as shader-only behavior records.'
      ],
      watchouts: [
        'Without this regression, render-node style host objects that store a sampler can return null bind groups after code generation.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated host sampler record header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Host sampler record fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'GVM::RHI::Sampler cachedSampler;', 'Generated host class should keep the sampler field as a host RHI sampler.');
        await t.expectFileContains('generate_result.hpp', 'cachedSampler = device->createSampler({', 'Generated host constructor should preserve sampler creation.');
        await t.expectFileContains('generate_result.hpp', 'cachedBindGroup = device->createBindGroup<HostSamplerRecordPreservesBodyBindGroup>(cachedSampler);', 'Generated host constructor should preserve bind-group creation from the sampler.');
        await t.expectFileContains('generate_result.hpp', 'return cachedBindGroup;', 'Generated host getter should return the stored bind group instead of a default value.');
        await t.expectFileNotContains('generate_result.hpp', 'return {};', 'Sampler-only host records should not be emitted as empty shader-resource behavior shells.');
      }
    }),
    createFixtureCase({
      id: 'host-throw-regression',
      title: 'Regression: host methods can preserve throw expressions',
      group: 'regressions',
      labels: ['regression', 'host', 'exceptions', 'ast'],
      fixtureDir: 'host-throw-regression',
      sourceFile: 'HostThrowRegression.hpp',
      description: 'Covers a host-side guard branch that uses a bare `throw;`, matching the control-flow shape that previously failed inside a downstream renderer integration.',
      validates: [
        'UGLC still generates successfully when host code contains a throw expression.',
        'The generated host output preserves the throw statement instead of failing on `CXXThrowExpr`.'
      ],
      watchouts: [
        'Shader visitors still reject throw expressions explicitly; this regression only protects host-side lowering.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Host throw regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'throw;', 'Generated host code should preserve the throw statement.');
        await t.expectFileContains('generate_result.hpp', '#include "UGL.h"', 'Generated host output should preserve the shared UGL umbrella include instead of flattening it.');
        await t.expectFileNotContains('generate_result.hpp', '#include <glm/glm.hpp>', 'Generated host output must not inline the GLM-backed fallback branch from external UGL headers.');
        await t.expectFileNotContains('generate_result.hpp', 'HLSL.h - C++ HLSL Emulation Header with GLM Integration', 'Generated host output must not flatten third-party GLM implementation text into the merged header.');
      }
    }),
    createFixtureCase({
      id: 'cpp-swizzle-constructor-no-vec-cast',
      title: 'Regression: CPP swizzle vector constructors do not emit vec_cast',
      group: 'regressions',
      labels: ['regression', 'cpp', 'host', 'swizzle', 'constructor'],
      fixtureDir: 'cpp-swizzle-constructor-no-vec-cast',
      sourceFile: 'CppSwizzleConstructorNoVecCast.hpp',
      description: 'Covers CPP host lowering for vector constructors whose single argument is a swizzle expression, so the backend emits materialized vector constructors instead of leaking an implementation-only vec_cast helper.',
      validates: [
        'Same-scalar swizzle constructors lower as materialized vector constructors.',
        'Cross-scalar swizzle constructors lower as materialized vector constructors.',
        'Two-component and unsigned-integer swizzle constructors lower as materialized vector constructors.',
        'Generated host C++ never references `UGL::vec_cast`.'
      ],
      watchouts: [
        '`UGL::vec_cast` is not a DSL symbol and must not be required by generated host output.'
      ],
      hostCompileSteps: [{
        id: 'host-compile-swizzle-and-half',
        title: 'Compile host half math and side-effecting repeated swizzles',
        compilerArgs: ['-DDISABLE_UGL', '-DGLM_ENABLE_EXPERIMENTAL'],
        sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
        expectedExitCode: 0
      }],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Swizzle constructor fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'GVM::Core::Math::convertShaderSwizzle<float3>(floatValue.xyz)', 'Same-type swizzle constructor should materialize its swizzle once.');
        await t.expectFileContains('generate_result.hpp', 'GVM::Core::Math::convertShaderSwizzle<float3>(intValue.xyz)', 'Cross-scalar swizzle constructor should materialize its swizzle once.');
        await t.expectFileContains('generate_result.hpp', 'GVM::Core::Math::convertShaderSwizzle<float2>(floatValue.xz)', 'Two-component swizzle constructor should materialize its swizzle once.');
        await t.expectFileContains('generate_result.hpp', 'GVM::Core::Math::convertShaderSwizzle<float2>(index.xy)', 'Unsigned 2D swizzle constructor should materialize its swizzle once.');
        await t.expectFileContains('generate_result.hpp', 'GVM::Core::Math::convertShaderSwizzle<float3>(resolution.xyz)', 'Unsigned 3D swizzle constructor should materialize its swizzle once.');
        await t.expectFileContains('generate_result.hpp', 'float3(intValue.xyz - otherIntValue.xyz)', 'Binary swizzle constructor should stay as one vector expression.');
        await t.expectFileNotContains('generate_result.hpp', 'float3(intValue.xyz - otherIntValue.x, intValue.xyz - otherIntValue.y', 'Binary swizzle constructor must not be misexpanded by string matching.');
        await t.expectFileContains('generate_result.hpp', '>(values[cursor++].xyx)', 'A repeated swizzle must evaluate its source index once.');
        await t.expectFileNotContains('generate_result.hpp', 'values[cursor++].x, values[cursor++].y', 'Host lowering must not duplicate an incrementing index.');
        await t.expectFileNotContains('generate_result.hpp', 'vec_cast', 'Generated CPP output must not expose vec_cast.');
      }
    }),
    createFixtureCase({
      id: 'cpp-structured-buffer-helper-host-delete',
      title: 'Regression: CPP host deletes shader-only structured-buffer helpers',
      group: 'regressions',
      labels: ['regression', 'cpp', 'host', 'structured-buffer', 'shader-only'],
      fixtureDir: 'cpp-structured-buffer-helper-host-delete',
      sourceFile: 'CppStructuredBufferHelperHostDelete.hpp',
      description: 'Covers namespace helpers that index StructuredBuffer/RWStructuredBuffer resources so CPP host lowering emits deleted declarations instead of invalid GVM::RHI::Buffer subscript bodies.',
      validates: [
        'Free helpers that subscript RWStructuredBuffer resources are deleted on the host side.',
        'The generated host header does not contain a GVM::RHI::Buffer helper body with resource subscript access.',
        'Shader source generation still keeps the structured-buffer helper body for HLSL/MSL.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Structured-buffer helper fixture should generate successfully.');
        const content = await t.readArtifact('generate_result.hpp');
        const readDeleted = content.includes('bool readShaderOnlyStatusFlag(GVM::RHI::BufferRange renderEntityStatus, uint index) = delete;');
        t.recordCheck('Read helper should be deleted in host C++.', readDeleted, readDeleted ? 'Found deleted read helper declaration.' : 'Missing deleted read helper declaration.');
        const writeDeleted = content.includes('void setShaderOnlyStatusFlag(GVM::RHI::BufferRange renderEntityStatus, uint index, bool value) = delete;');
        t.recordCheck('Write helper should be deleted in host C++.', writeDeleted, writeDeleted ? 'Found deleted write helper declaration.' : 'Missing deleted write helper declaration.');
        const hasBadReadBody = /bool readShaderOnlyStatusFlag\(GVM::RHI::BufferRange renderEntityStatus, uint index\)\s*\{[\s\S]*?renderEntityStatus\[index\]/u.test(content);
        t.recordCheck('Host read helper must not emit a buffer subscript body.', !hasBadReadBody, hasBadReadBody ? 'Found invalid host buffer subscript body.' : 'No invalid host read helper body found.');
        const hasBadWriteBody = /void setShaderOnlyStatusFlag\(GVM::RHI::BufferRange renderEntityStatus, uint index, bool value\)\s*\{[\s\S]*?renderEntityStatus\[index\]/u.test(content);
        t.recordCheck('Host write helper must not emit a buffer subscript body.', !hasBadWriteBody, hasBadWriteBody ? 'Found invalid host buffer subscript body.' : 'No invalid host write helper body found.');
        await t.expectFileContains('msl/CppStructuredBufferHelperHostDeletePass.msl', 'StructuredBufferHostDelete__setShaderOnlyStatusFlag', 'Shader MSL should still emit the structured-buffer write helper.');
        await t.expectFileContains('spv/CppStructuredBufferHelperHostDeletePass.spvasm', 'OpBitwiseOr', 'Shader SPIR-V should preserve the structured-buffer bitwise-or write.');
      }
    }),
    createFixtureCase({
      id: 'namespace-visit-anonymous-child',
      title: 'Regression: named namespaces with anonymous children still traverse their DSL declarations',
      group: 'regressions',
      labels: ['regression', 'namespace', 'visitor', 'traversal'],
      fixtureDir: 'namespace-visit-anonymous-child',
      sourceFile: 'NamespaceVisitAnonymousChild.hpp',
      description: 'Covers the AST visitor path where a named namespace also owns an anonymous child namespace. This keeps namespace traversal from depending on a confusing boolean shortcut in `VisitNamespaceDecl()`.',
      validates: [
        'UGLC still visits DSL declarations that live in a named namespace even when that namespace also contains an anonymous namespace.',
        'The render-class rewrite path remains active for namespace-scoped DSL classes.'
      ],
      watchouts: [
        'Without this regression, future namespace refactors can silently stop visiting valid DSL classes when anonymous helper namespaces are present in the same scope.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Namespace traversal fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'class NamespaceVisitPass : public GVM::Core::IRenderClass', 'Namespace-scoped render classes should still be rewritten by UGLC.');
        await t.expectFileContains('generate_result.hpp', 'namespace NamespaceVisitCase', 'The surrounding named namespace should remain present in generated output.');
        await t.expectFileContains('generate_result.hpp', 'RenderPipeline', 'The render pipeline generation path should still execute for the namespace-scoped class.');
      }
    }),
    createFixtureCase({
      id: 'compute-basic-success',
      title: 'Compute smoke: workgroup and compute visibility generation',
      group: 'smoke',
      labels: ['smoke', 'compute', 'bindgroup', 'workgroup'],
      fixtureDir: 'compute-basic',
      sourceFile: 'ComputeBasic.hpp',
      description: 'Runs a minimal compute class with one storage buffer bind group and explicit local workgroup size so we keep a fast signal on the compute pipeline path.',
      validates: [
        'Bind-group visibility for compute-only usage resolves to `ShaderStage::Compute`.',
        'Generated compute descriptor keeps the declared local workgroup size.',
        'The main compute class generation path still emits the expected artifacts.'
      ],
      watchouts: [
        'This catches regressions where compute classes silently fall back to fragment visibility or lose workgroup metadata.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Generated compute header should exist.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact computeShaderArtifact', 'Compute fixtures should emit a structured compute shader artifact bundle.');
        await t.expectFileContains('generate_result.hpp', 'createShaderModule(UGLC::Generated::MakeShaderModuleDescriptor("ComputeBasicPassComputeShader", computeShaderArtifact))', 'Compute create() code should use the shared shader-module descriptor helper.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t computeShaderArtifact_SpirvWords[] = {', 'Compute fixtures should embed the compiled SPIR-V words into the generated header.');
        await t.expectFileContains('generate_result.hpp', '0x07230203', 'Embedded SPIR-V should retain the SPIR-V magic number in the generated header.');
        await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'DescriptorSet 0', 'Compute SPIR-V should emit DescriptorSet 0 for storage buffers.');
        await t.expectFileContains('spv/ComputeBasicPass.spvasm', 'Binding 0', 'Compute SPIR-V should emit Binding 0 for storage buffers.');
        await t.expectFileContains('msl/ComputeBasicPass.msl', 'kernel void computeMain', 'Compute MSL should emit computeMain.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].visibility = GVM::RHI::ShaderStage::Compute', 'Compute bind-group visibility should remain compute-only.');
        await t.expectFileContains('generate_result.hpp', 'computeDesp.workgroupX = 8', 'Workgroup X dimension should match the DSL attribute.');
        await t.expectFileContains('generate_result.hpp', 'computeDesp.workgroupY = 1', 'Workgroup Y dimension should match the DSL attribute.');
        await t.expectFileContains('generate_result.hpp', 'computeDesp.workgroupZ = 1', 'Workgroup Z dimension should match the DSL attribute.');
      }
    }),
    createFixtureCase({
      id: 'shader-static-variant-diagnostics-render',
      title: 'Static shader variants: render diagnostics policy isolation',
      group: 'regressions',
      labels: ['regression', 'render', 'template', 'variant', 'diagnostics', 'atomic'],
      fixtureDir: 'shader-static-variant-diagnostics-render',
      sourceFile: 'ShaderStaticVariantDiagnosticsRender.hpp',
      description: 'Instantiates one render shader class template twice with a no-op diagnostics policy and an instrumented diagnostics policy so shared shader code can be reused without leaking diagnostic work into the normal variant.',
      validates: [
        'UGLC emits two erased ordinary render classes for the diagnostics policy specializations.',
        'No-op diagnostics methods share the instrumented policy call signatures but emit no diagnostic storage buffer or atomic work in the normal variant.',
        'Instrumented diagnostics methods store the variant bind group as a policy member and use that stored handle for counter writes.'
      ],
      verify: async (t) => {
        const generated = await t.expectArtifactExists('generate_result.hpp', 'Static diagnostics render variant fixture should generate successfully.');
        if (!generated) {
          return;
        }
        await t.expectFileNotContains('generate_result.hpp', 'template<>', 'Concrete diagnostics variants should be emitted as ordinary erased classes, not explicit specializations.');
        await t.expectFileContains('dsl_single_header.hpp', 'BindGroup<BindGroupType> diagnosticBindGroup;', 'Instrumented diagnostics policy should store the bind group selected by the variant.');
        await t.expectFileContains('dsl_single_header.hpp', 'diagnostics.markVertex(vertexID);', 'Shared shader code should call vertex diagnostics through the stored-bind-group policy object.');
        await t.expectFileContains('dsl_single_header.hpp', 'diagnostics.markFragment(inputValue.diagnosticIndex);', 'Shared shader code should call fragment diagnostics through the stored-bind-group policy object.');
        await t.expectFileContains('dsl_single_header.hpp', 'uint makeDiagnosticIndex(uint seed)', 'Diagnostics policies should expose a matching non-void member method.');
        await t.expectFileContains('dsl_single_header.hpp', 'diagnostics.makeDiagnosticIndex(vertexID)', 'Shared shader code should use the non-void diagnostics member call in an expression.');
        await t.expectFileNotContains('dsl_single_header.hpp', 'diagnostics.markVertex(bindGroup', 'Shared shader code should not pass bind groups to every diagnostics mark call.');

        const content = await t.readArtifact('generate_result.hpp');
        const noOpClassName = 'StaticVariantDiagnosticRenderPass__NoOpRenderDiagnostics_StaticVariantDiagnosticNoOpBindGroup__StaticVariantDiagnosticNoOpBindGroup';
        const instrumentedClassName = 'StaticVariantDiagnosticRenderPass__InstrumentedRenderDiagnostics_StaticVariantDiagnosticInstrumentedBindGroup__StaticVariantDiagnosticInstrumentedBindGroup';
        const noOpClassMarker = `class ${noOpClassName}`;
        const instrumentedClassMarker = `class ${instrumentedClassName}`;
        const noOpClassStart = content.indexOf(noOpClassMarker);
        const instrumentedClassStart = content.indexOf(instrumentedClassMarker);
        const noOpClassEnd = noOpClassStart < 0 ? -1 : content.indexOf('\nclass ', noOpClassStart + noOpClassMarker.length);
        const instrumentedClassEnd = instrumentedClassStart < 0 ? -1 : content.indexOf('\nclass ', instrumentedClassStart + instrumentedClassMarker.length);
        const noOpSection = noOpClassStart < 0 ? '' : content.slice(noOpClassStart, noOpClassEnd < 0 ? content.length : noOpClassEnd);
        const instrumentedSection = instrumentedClassStart < 0 ? '' : content.slice(instrumentedClassStart, instrumentedClassEnd < 0 ? content.length : instrumentedClassEnd);

        t.recordCheck('No-op diagnostics render variant class should be emitted.', noOpClassStart >= 0, noOpClassStart >= 0 ? `Found ${noOpClassName}.` : `Missing ${noOpClassName}.`);
        t.recordCheck('Instrumented diagnostics render variant class should be emitted.', instrumentedClassStart >= 0, instrumentedClassStart >= 0 ? `Found ${instrumentedClassName}.` : `Missing ${instrumentedClassName}.`);
        await t.expectFileContains('generate_result.hpp', `using NoOpDiagnosticRenderPass = ${noOpClassName};`, 'No-op diagnostics alias should point at the erased class.');
        await t.expectFileContains('generate_result.hpp', `using InstrumentedDiagnosticRenderPass = ${instrumentedClassName};`, 'Instrumented diagnostics alias should point at the erased class.');
        await t.expectFileContains('generate_result.hpp', `${noOpClassName}VertexShader`, 'No-op diagnostics vertex shader label should include the stable variant suffix.');
        await t.expectFileContains('generate_result.hpp', `${instrumentedClassName}VertexShader`, 'Instrumented diagnostics vertex shader label should include the stable variant suffix.');
        await t.expectFileContains('generate_result.hpp', `${instrumentedClassName}FragmentShader`, 'Instrumented diagnostics fragment shader label should include the stable variant suffix.');

        const noOpVertexMsl = await t.readArtifact('msl/StaticVariantDiagnosticRenderPass__TNoOpRenderDiagnostics_StaticVariantDiagnosticNoOpBindGroup_TStaticVariantDiagnosticNoOpBindGroup__vertex.msl');
        const noOpFragMsl = await t.readArtifact('msl/StaticVariantDiagnosticRenderPass__TNoOpRenderDiagnostics_StaticVariantDiagnosticNoOpBindGroup_TStaticVariantDiagnosticNoOpBindGroup__fragment.msl');
        const instVertexMsl = await t.readArtifact('msl/StaticVariantDiagnosticRenderPass__TInstrumentedRenderDiagnostics_StaticVariantDiagnosticInstrumentedBindGroup_TStaticVariantDiagnosticInstrumentedBindGroup__vertex.msl');
        const instFragMsl = await t.readArtifact('msl/StaticVariantDiagnosticRenderPass__TInstrumentedRenderDiagnostics_StaticVariantDiagnosticInstrumentedBindGroup_TStaticVariantDiagnosticInstrumentedBindGroup__fragment.msl');
        const noOpVertexSpv = await t.readArtifact('spv/StaticVariantDiagnosticRenderPass__TNoOpRenderDiagnostics_StaticVariantDiagnosticNoOpBindGroup_TStaticVariantDiagnosticNoOpBindGroup__vertex.spvasm');
        const instVertexSpv = await t.readArtifact('spv/StaticVariantDiagnosticRenderPass__TInstrumentedRenderDiagnostics_StaticVariantDiagnosticInstrumentedBindGroup_TStaticVariantDiagnosticInstrumentedBindGroup__vertex.spvasm');
        const instFragSpv = await t.readArtifact('spv/StaticVariantDiagnosticRenderPass__TInstrumentedRenderDiagnostics_StaticVariantDiagnosticInstrumentedBindGroup_TStaticVariantDiagnosticInstrumentedBindGroup__fragment.spvasm');

        const noOpHasDiagnosticStorage = noOpSection.includes('layoutEntry[2]') || noOpVertexMsl.includes('counters [[id(2)]]') || noOpFragMsl.includes('counters [[id(2)]]') || noOpVertexSpv.includes('OpAtomicIAdd');
        t.recordCheck('No-op diagnostics variant should not emit counter resources or atomic work.', !noOpHasDiagnosticStorage, noOpHasDiagnosticStorage ? 'Found diagnostic storage or atomic text in the no-op variant.' : 'No diagnostic storage or atomic work found in the no-op variant.');
        t.recordCheck('Instrumented diagnostics variant should emit the counter storage buffer.', instVertexMsl.includes('device uint* counters [[id(2)]];') && instFragMsl.includes('device uint* counters [[id(2)]];'), 'Expected counter storage buffer binding in instrumented variant MSL.');
        t.recordCheck('Instrumented diagnostics vertex/fragment MSL should preserve behavior init and mark methods.', instVertexMsl.includes('InstrumentedRenderDiagnostics__TStaticVariantDiagnosticInstrumentedBindGroup_init__ThisR_') && instVertexMsl.includes('markVertex__ThisR_') && instFragMsl.includes('markFragment__ThisR_'), 'Expected specialized behavior init/mark methods in instrumented MSL.');
        t.recordCheck('Instrumented diagnostics behavior should support non-void member methods.', instVertexMsl.includes('makeDiagnosticIndex__ThisR_') && instVertexMsl.includes('(bindGroup_counters[5] + seed)'), 'Expected non-void behavior method body to return a value read through the stored BindGroup handle.');
        t.recordCheck('Instrumented diagnostics variant should lower counter atomics in MSL and SPIR-V.', instVertexMsl.includes('atomicAdd(') && instFragMsl.includes('atomicAdd(') && instVertexSpv.includes('OpAtomicIAdd') && instFragSpv.includes('OpAtomicIAdd'), 'Expected atomic counter updates in instrumented MSL and SPIR-V.');
        t.recordCheck('Instrumented diagnostics bind-group layout should include the counter binding.', content.includes('layoutEntry[2].binding = 2'), 'Expected binding 2 layout entry for the diagnostics counter buffer.');
        await t.expectFileNotContains('generate_result.hpp', 'diagnostics.markVertex(bindGroup', 'Generated shader body should not preserve the old diagnostics call shape that passes bind groups to every mark call.');
        await t.expectFileNotContains('generate_result.hpp', 'DiagnosticPolicy::mark', 'Diagnostics policy calls should not be emitted as static method calls.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-bindgroup-handle-same-type-multi',
      title: 'Regression: HLSL BindGroup handle structs distinguish same-type slots',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'bindgroup', 'helpers', 'behavior', 'multi-bindgroup'],
      fixtureDir: 'hlsl-bindgroup-handle-same-type-multi',
      sourceFile: 'HLSLBindGroupHandleSameTypeMulti.hpp',
      description: 'Covers helper behavior objects that store BindGroup handles when two shader slots use the same concrete BindGroup type.',
      validates: [
        'HLSL emits one local BindGroup handle struct for the shared BindGroup layout.',
        'Shader entry code materializes two distinct local handle variables from two flat descriptor spaces.',
        'Behavior init calls pass the selected handle object instead of resolving resources by BindGroup type.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Same-type BindGroup handle fixture should generate successfully.');
        await t.expectFileContains('msl/HLSLBindGroupHandleSameTypeMultiPass.msl', 'sourceBindGroup [[buffer(0)]]', 'MSL should bind sourceBindGroup at buffer(0).');
        await t.expectFileContains('msl/HLSLBindGroupHandleSameTypeMultiPass.msl', 'destinationBindGroup [[buffer(1)]]', 'MSL should bind destinationBindGroup at buffer(1).');
        await t.expectFileContains('spv/HLSLBindGroupHandleSameTypeMultiPass.spvasm', 'DescriptorSet 0', 'SPIR-V should bind the source slot on DescriptorSet 0.');
        await t.expectFileContains('spv/HLSLBindGroupHandleSameTypeMultiPass.spvasm', 'DescriptorSet 1', 'SPIR-V should bind the destination slot on DescriptorSet 1.');
        await t.expectFileNotContains('generate_result.hpp', 'matches more than one shader bind group', 'Same-type BindGroup slots must not hit the old type-based ambiguity diagnostic.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-bindgroup-handle-uniform-buffer',
      title: 'Regression: HLSL BindGroup handle structs preserve UniformBuffer access',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'bindgroup', 'helpers', 'behavior', 'uniform-buffer'],
      fixtureDir: 'hlsl-bindgroup-handle-uniform-buffer',
      sourceFile: 'HLSLBindGroupHandleUniformBuffer.hpp',
      description: 'Covers helper behavior objects that store BindGroup handles containing UniformBuffer resources.',
      validates: [
        'HLSL emits the uniform wrapper type before the BindGroup handle struct.',
        'The handle struct stores the uniform resource as ConstantBuffer<Wrapper>.',
        'Behavior methods can call UniformBuffer::read() through a stored BindGroup handle.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Uniform-buffer BindGroup handle fixture should generate successfully.');
        await t.expectFileContains('msl/HLSLBindGroupHandleUniformBufferPass.msl', 'struct BindGroupHandleUniformParams', 'MSL should emit the uniform params struct.');
        await t.expectFileContains('msl/HLSLBindGroupHandleUniformBufferPass.msl', 'constant BindGroupHandleUniformParams* params [[id(0)]];', 'MSL argument buffer should bind the uniform buffer.');
        await t.expectFileContains('msl/HLSLBindGroupHandleUniformBufferPass.msl', 'readUniformValue', 'MSL should specialize and emit the behavior readUniformValue method.');
        await t.expectFileContains('spv/HLSLBindGroupHandleUniformBufferPass.spvasm', 'Uniform', 'SPIR-V should bind the uniform buffer in Uniform storage class.');
        await t.expectFileContains('spv/HLSLBindGroupHandleUniformBufferPass.spvasm', 'StorageBuffer', 'SPIR-V should bind the output storage buffer.');
      }
    }),
    createFixtureCase({
      id: 'shader-resource-handle-behavior-fields',
      title: 'Regression: shader-resource behavior records store direct resource handles',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'msl', 'resource', 'behavior', 'texture', 'sampler', 'structured-buffer'],
      fixtureDir: 'shader-resource-handle-behavior-fields',
      sourceFile: 'ShaderResourceHandleBehaviorFields.hpp',
      description: 'Covers shader-only behavior records that store direct Texture2D, Sampler, and RWStructuredBuffer handles as fields.',
      validates: [
        'HLSL and MSL generation allow direct shader resource fields in behavior records.',
        'The behavior struct and non-static member methods are preserved in generated shader code.',
        'Stored direct texture, sampler, and writable buffer handles remain usable from behavior methods.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Direct resource-handle behavior fixture should generate successfully.');
        await t.expectFileContains('dsl_single_header.hpp', 'Texture2D<TextureFormat::RGBA16Float> texture;', 'Fixture source should store a direct Texture2D handle field.');
        await t.expectFileContains('dsl_single_header.hpp', 'RWStructuredBuffer<float4> outputValues;', 'Fixture source should store a direct writable buffer handle field.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', 'texture2d<half> sceneTexture [[id(0)]];', 'MSL bind group should expose the sampled texture.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', 'sampler sceneSampler [[id(1)]];', 'MSL bind group should expose the sampler.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', 'device float4* outputValues [[id(2)]];', 'MSL bind group should expose the writable buffer.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', 'DirectResourceHandleBehavior_sampleColor__ThisR_', 'MSL should specialize the direct-resource behavior sampleColor method.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', 'DirectResourceHandleBehavior_writeValue__ThisR_', 'MSL should specialize the direct-resource behavior writeValue method.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', 'bindGroup_sceneTexture.sample(bindGroup_sceneSampler, uv, level(0.0f))', 'Texture intrinsic should lower through the bound texture and sampler.');
        await t.expectFileContains('msl/ShaderResourceHandleBehaviorFieldsPass.msl', '(bindGroup_outputValues[index] = value);', 'Behavior write method should access the bound writable buffer.');
        await t.expectFileContains('spv/ShaderResourceHandleBehaviorFieldsPass.spvasm', 'OpImageSampleExplicitLod', 'SPIR-V should emit explicit-LOD sampling for the compute behavior method.');
        await t.expectFileContains('spv/ShaderResourceHandleBehaviorFieldsPass.spvasm', 'Binding 2', 'SPIR-V should bind the writable output storage buffer.');
        await t.expectFileNotContains('generate_result.hpp', 'GVM::RHI::Texture texture;', 'CPU shell should not store shader-only direct texture fields.');
        await t.expectFileNotContains('generate_result.hpp', 'GVM::RHI::Sampler sampler0;', 'CPU shell should not store shader-only direct sampler fields.');
        await t.expectFileNotContains('generate_result.hpp', 'must return void in the current DSL subset', 'Direct resource behavior methods must not be limited to void returns.');
      }
    }),
    createFixtureCase({
      id: 'shader-class-nttp-direct-specialization',
      title: 'Shader class NTTP direct specialization substitution',
      group: 'regressions',
      labels: ['regression', 'compute', 'template', 'variant', 'nttp', 'hlsl', 'msl'],
      fixtureDir: 'shader-class-nttp-direct-specialization',
      sourceFile: 'ShaderClassNttpDirectSpecialization.hpp',
      description: 'Instantiates compute shader class templates directly in ComputeClass<T> and createComputeClass<T>(), without aliases, and verifies non-type template parameter references are erased to constants.',
      validates: [
        'Direct ComputeClass<PassT<1u, 2u>> usage materializes a concrete shader class variant.',
        'Namespace-scoped constant template arguments are substituted before backend qualified-name lowering.',
        'Direct template shader specializations collect record dependencies from UniformBuffer<T>, helper signatures, and entry locals before HLSL helper prototypes.',
        'HLSL and MSL generated shader sources do not leak primary-template parameter names such as PassT::A or PassT::B.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Direct shader class NTTP specialization fixture should generate successfully.');
        await t.expectFileContains('dsl_single_header.hpp', 'ComputeClass<DirectNttpPassT<1u, 2u>> literalPass;', 'Fixture should use a direct literal template specialization in ComputeClass<T>.');
        await t.expectFileContains('dsl_single_header.hpp', 'createComputeClass<DirectNttpPassT<1u, 2u>>', 'Fixture should create the literal specialization directly without a using alias.');
        await t.expectFileContains('dsl_single_header.hpp', 'NamespacedNttpPassT<ShaderClassNttpDirectSpecializationValues::NamespaceA, ShaderClassNttpDirectSpecializationValues::NamespaceB>', 'Fixture should use namespace constants as direct template arguments.');
        await t.expectFileContains('dsl_single_header.hpp', 'ComputeClass<DirectNttpConfigPassT<1u>> configPass;', 'Fixture should use a direct config-record template specialization in ComputeClass<T>.');
        await t.expectFileContains('dsl_single_header.hpp', 'createComputeClass<DirectNttpConfigPassT<1u>>', 'Fixture should create the config-record specialization directly without a using alias.');

        const generated = await t.readArtifact('generate_result.hpp');
        const literalMsl = await t.readArtifact('msl/DirectNttpPassT__I1_I2.msl');
        const namespacedMsl = await t.readArtifact('msl/ShaderClassNttpDirectSpecializationValues_NamespacedNttpPassT__I3_I4.msl');
        const configMsl = await t.readArtifact('msl/DirectNttpConfigPassT__I1.msl');
        t.recordCheck('Generated shader sources should contain the literal specialization value for A.', literalMsl.includes('uint x = 1u;'), 'Expected `uint x = 1u;` in literal specialization MSL.');
        t.recordCheck('Generated shader sources should contain the literal specialization value for B.', literalMsl.includes('uint y = 2u;'), 'Expected `uint y = 2u;` in literal specialization MSL.');
        t.recordCheck('Generated shader sources should contain the namespace specialization value for A.', namespacedMsl.includes('uint x = 3u;'), 'Expected `uint x = 3u;` in namespaced specialization MSL.');
        t.recordCheck('Generated shader sources should contain the namespace specialization value for B.', namespacedMsl.includes('uint y = 4u;'), 'Expected `uint y = 4u;` in namespaced specialization MSL.');
        t.recordCheck('Generated shader sources should define the config record used by a direct shader specialization.', configMsl.includes('struct ShaderClassNttpDirectSpecializationRecords__DirectNttpConfig'), 'Expected `struct ShaderClassNttpDirectSpecializationRecords__DirectNttpConfig` in config MSL.');
        t.recordCheck('Generated shader sources should emit the config helper signature before its call.',
          configMsl.indexOf('struct ShaderClassNttpDirectSpecializationRecords__DirectNttpConfig') >= 0 &&
          configMsl.indexOf('uint ShaderClassNttpDirectSpecializationRecords__readConfig(ShaderClassNttpDirectSpecializationRecords__DirectNttpConfig config);') >= 0 &&
          configMsl.indexOf('struct ShaderClassNttpDirectSpecializationRecords__DirectNttpConfig') < configMsl.indexOf('uint ShaderClassNttpDirectSpecializationRecords__readConfig(ShaderClassNttpDirectSpecializationRecords__DirectNttpConfig config);'),
          'Expected config record before the `readConfig(...)` prototype.');
        t.recordCheck('Generated shader sources should contain the direct config specialization value for Mode.', configMsl.includes('ShaderClassNttpDirectSpecializationRecords__readConfig(config) + 1u'), 'Expected config specialization to add concrete mode value `1u`.');
        await t.expectArtifactExists('spv/DirectNttpPassT__I1_I2.spvasm', 'Literal specialization should emit validated SPIR-V.');
        await t.expectArtifactExists('spv/ShaderClassNttpDirectSpecializationValues_NamespacedNttpPassT__I3_I4.spvasm', 'Namespaced specialization should emit validated SPIR-V.');
        await t.expectArtifactExists('spv/DirectNttpConfigPassT__I1.spvasm', 'Config specialization should emit validated SPIR-V.');
        t.recordCheck('Generated source should not reference literal primary-template NTTP names.', !generated.includes('DirectNttpPassT::A') && !generated.includes('DirectNttpPassT::B'), 'Unexpected direct template parameter name in generated shader source.');
        t.recordCheck('Generated source should not reference namespaced primary-template NTTP names.', !generated.includes('NamespacedNttpPassT::A') && !generated.includes('NamespacedNttpPassT::B'), 'Unexpected namespaced template parameter name in generated shader source.');
        t.recordCheck('Generated source should not reference config primary-template NTTP names.', !generated.includes('DirectNttpConfigPassT::Mode'), 'Unexpected config template parameter name in generated shader source.');
      }
    }),
    createFixtureCase({
      id: 'shader-static-variant-render-set',
      title: 'Static shader variants: RenderSet template specialization materialization',
      group: 'regressions',
      labels: ['regression', 'render-set', 'template', 'variant'],
      fixtureDir: 'shader-static-variant-render-set',
      sourceFile: 'ShaderStaticVariantRenderSet.hpp',
      description: 'Instantiates a RenderSet template twice with different vertex component element types and texture component counts.',
      validates: [
        'RenderSet template primaries are not emitted as generic runtime layouts.',
        'Concrete RenderSet specializations preserve element type and texture count in createInfo.',
        'Generated RenderSet labels remain distinct across specializations.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Static RenderSet variant fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'struct StaticVariantRenderSet;', 'The RenderSet template primary should be rewritten as a forward declaration.');
        await t.expectFileContains('generate_result.hpp', 'struct StaticVariantRenderSet__float4__4', 'Mesh RenderSet specialization should be emitted as an ordinary erased struct.');
        await t.expectFileContains('generate_result.hpp', 'struct StaticVariantRenderSet__float3__8', 'Billboard RenderSet specialization should be emitted as an ordinary erased struct.');
        await t.expectFileContains('generate_result.hpp', 'using StaticVariantMeshSet = StaticVariantRenderSet__float4__4;', 'Mesh RenderSet alias should point at the erased ordinary struct.');
        await t.expectFileContains('generate_result.hpp', 'using StaticVariantBillboardSet = StaticVariantRenderSet__float3__8;', 'Billboard RenderSet alias should point at the erased ordinary struct.');
        await t.expectFileContains('generate_result.hpp', 'createInfo.renderSetName = "StaticVariantRenderSet__float4__4"', 'Mesh RenderSet createInfo should use a stable variant label.');
        await t.expectFileContains('generate_result.hpp', 'createInfo.renderSetName = "StaticVariantRenderSet__float3__8"', 'Billboard RenderSet createInfo should use a stable variant label.');
        await t.expectFileContains('generate_result.hpp', 'sizeof(float4)', 'Mesh vertex component should keep the float4 element type.');
        await t.expectFileContains('generate_result.hpp', 'sizeof(float3)', 'Billboard vertex component should keep the float3 element type.');
        await t.expectFileContains('generate_result.hpp', '.maxResourceCount = 4', 'Mesh texture component count should remain 4.');
        await t.expectFileContains('generate_result.hpp', '.maxResourceCount = 8', 'Billboard texture component count should remain 8.');
      }
    }),
    createFixtureCase({
      id: 'dsl-reserved-vertex-host-only',
      title: 'Regression: host-only vertex local name is outside shader DSL reserved-name validation',
      group: 'regressions',
      labels: ['regression', 'compute', 'dsl', 'reserved-identifier', 'host'],
      fixtureDir: 'dsl-reserved-vertex-host-only',
      sourceFile: 'DSLReservedVertexHostOnly.hpp',
      description: 'Confirms the DSL reserved-name validator scans shader artifact declarations instead of host-only helper bodies.',
      validates: [
        'Host-only helper bodies may keep ordinary C++ local names.',
        'Shader artifact validation still allows a valid compute pass in the same fixture.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Host-only reserved-name control fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'makeHostOnlyVertexValue', 'The host-only helper should remain in generated host output.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact computeShaderArtifact', 'The valid compute shader artifact should still be emitted.');
      }
    }),
    createFixtureCase({
      id: 'texture3d-rwtexture3d-lowering',
      title: 'Feature: Texture3D and RWTexture3D lower across HLSL, MSL, and host layout',
      group: 'regressions',
      labels: ['feature', 'compute', 'texture', 'texture3d', 'storage-texture', 'hlsl', 'msl'],
      fixtureDir: 'texture3d-rwtexture3d-lowering',
      sourceFile: 'Texture3DRWTexture3DLowering.hpp',
      description: 'Covers sampled 3D texture and read-write 3D storage texture DSL calls so UGLC keeps the shader and host texture-view dimensions aligned.',
      validates: [
        'HLSL emits Texture3D and RWTexture3D declarations with explicit Vulkan image_format metadata for storage textures.',
        'MSL emits texture3d declarations and maps read, write, sample, sampleLevel, and sampleGrad calls to Metal 3D texture APIs.',
        'Host bind-group layout entries preserve TextureViewDimension::e3D for sampled and storage 3D textures.'
      ],
      watchouts: [
        'This fixture intentionally avoids Texture3DArray, 3D gather, and 3D render attachments because those are outside the current TODO boundary.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Texture3D/RWTexture3D fixture should generate successfully.');
        await t.expectFileContains('spv/Texture3DRWTexture3DPass.spvasm', 'OpTypeImage %float 3D 2 0 0 1 Unknown', 'SPIR-V sampled 3D textures should emit a 3D sampled image type.');
        await t.expectFileContains('spv/Texture3DRWTexture3DPass.spvasm', 'OpTypeImage %float 3D 2 0 0 2 Rgba8', 'SPIR-V storage 3D textures should emit a 3D storage image type with Rgba8 format.');
        await t.expectFileContains('spv/Texture3DRWTexture3DPass.spvasm', 'OpImageWrite', 'SPIR-V RWTexture3D write should emit OpImageWrite.');
        await t.expectFileContains('generate_result.hpp', 'texture3d<float', 'MSL sampled 3D textures should lower to texture3d.');
        await t.expectFileContains('generate_result.hpp', 'texture3d<half, access::read_write>', 'MSL RWTexture3D should lower to texture3d with read_write access.');
        await t.expectFileContains('generate_result.hpp', '.read(uint3(coord)', 'MSL Texture3D read lowering should use read(uint3(...)).');
        await t.expectFileContains('generate_result.hpp', '.write(', 'MSL RWTexture3D write lowering should use Metal write().');
        await t.expectFileContains('generate_result.hpp', '.sample(', 'MSL Texture3D sampling should use Metal sample().');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].texture.viewDimension = GVM::RHI::TextureViewDimension::e3D', 'Host sampled texture layout should use e3D.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[1].storageTexture.viewDimension = GVM::RHI::TextureViewDimension::e3D', 'Host storage texture layout should use e3D.');
      }
    }),
    createFixtureCase({
      id: 'astc4x4-unorm-texture-format',
      title: 'Feature: ASTC4x4Unorm sampled textures lower across HLSL, MSL, and host code',
      group: 'regressions',
      labels: ['feature', 'compute', 'texture', 'texture3d', 'astc', 'hlsl', 'msl'],
      fixtureDir: 'astc4x4-unorm-texture-format',
      sourceFile: 'Astc4x4UnormTextureFormat.hpp',
      description: 'Covers ASTC4x4Unorm as a first-class sampled texture format for Texture2D, Texture2DArray, Texture3D, and host Texture creation.',
      validates: [
        'HLSL sampled ASTC textures lower to float4 image interfaces.',
        'MSL sampled ASTC textures lower to half scalar texture declarations.',
        'Host createTexture preserves ASTC4x4Unorm format and e3D texture dimension.'
      ],
      watchouts: [
        'ASTC4x4Unorm is intentionally sampled-only; storage and attachment diagnostics are covered by separate negative fixtures.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'ASTC4x4Unorm fixture should generate successfully.');
        await t.expectFileContains('spv/Astc4x4UnormTextureFormatPass.spvasm', 'OpTypeImage %float 2D 2 0 0 1 Unknown', 'SPIR-V ASTC Texture2D should declare a sampled 2D float image.');
        await t.expectFileContains('spv/Astc4x4UnormTextureFormatPass.spvasm', 'OpTypeImage %float 2D 2 1 0 1 Unknown', 'SPIR-V ASTC Texture2DArray should declare a sampled 2D array float image.');
        await t.expectFileContains('spv/Astc4x4UnormTextureFormatPass.spvasm', 'OpTypeImage %float 3D 2 0 0 1 Unknown', 'SPIR-V ASTC Texture3D should declare a sampled 3D float image.');
        await t.expectFileContains('generate_result.hpp', 'texture2d<half> texture2D', 'MSL ASTC Texture2D should lower to texture2d<half>.');
        await t.expectFileContains('generate_result.hpp', 'texture2d_array<half> textureArray', 'MSL ASTC Texture2DArray should lower to texture2d_array<half>.');
        await t.expectFileContains('generate_result.hpp', 'texture3d<half> texture3D', 'MSL ASTC Texture3D should lower to texture3d<half>.');
        await t.expectFileContains('generate_result.hpp', '.format = GVM::RHI::TextureFormat::ASTC4x4Unorm', 'Host texture creation should preserve ASTC4x4Unorm.');
        await t.expectFileContains('generate_result.hpp', '.dimension = GVM::RHI::TextureDimension::e3D', 'Host texture creation should preserve e3D dimension.');
        await t.expectFileContains('generate_result.hpp', '.size = {.width = (uint32_t)128, .height = (uint32_t)128, .depth = (uint32_t)64}', 'Host ASTC 3D texture creation should preserve 128x128x64 extent.');
        await t.expectFileContains('generate_result.hpp', '.mipLevelCount = 8', 'Host ASTC 3D texture creation should preserve explicit mip count.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-texture-helper-parameter-sample-level',
      title: 'Regression: HLSL standalone texture helper parameters lower sampleLevel before behavior records',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'texture', 'sampler', 'helpers', 'sample-level'],
      fixtureDir: 'hlsl-texture-helper-parameter-sample-level',
      sourceFile: 'HLSLTextureHelperParameterSampleLevel.hpp',
      description: 'Covers shader helpers that take Texture2D and Sampler directly so texture intrinsics are lowered before shader-resource behavior handling.',
      validates: [
        'HLSL helper signatures can contain standalone Texture2D/Sampler parameters.',
        'Texture2D::sampleLevel lowers to HLSL SampleLevel inside a helper body.',
        'An unused valid texture helper can remain in the fixture without tripping shader-resource behavior validation.'
      ],
      watchouts: [
        'This keeps shader-resource behavior handling from intercepting UGL texture intrinsic methods.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Standalone texture helper fixture should generate successfully.');
        await t.expectFileContains('dsl_single_header.hpp', 'inline float4 unusedSampleColor(Texture2D<TextureFormat::RGBA16Float> texture, Sampler sampler, float2 uv)', 'The fixture should keep an unused standalone texture helper in source form.');
        await t.expectFileContains('msl/HLSLTextureHelperParameterSampleLevelPass.msl', 'sampleColor', 'MSL should specialize and emit the standalone texture helper.');
        await t.expectFileContains('spv/HLSLTextureHelperParameterSampleLevelPass.spvasm', 'OpImageSampleExplicitLod', 'SPIR-V should lower sampleLevel to OpImageSampleExplicitLod.');
        await t.expectFileNotContains('generate_result.hpp', 'texture->sampleLevel', 'Generated shader artifacts must not keep raw DSL texture arrow calls.');
        await t.expectFileNotContains('generate_result.hpp', 'must return void in the current DSL subset', 'Texture intrinsic calls must not be reported as old behavior-method return violations.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-texture-helper-parameter-intrinsics',
      title: 'Regression: HLSL standalone sampled texture helper parameters lower texture intrinsics',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'texture', 'sampler', 'helpers', 'sample', 'sample-grad', 'gather'],
      fixtureDir: 'hlsl-texture-helper-parameter-intrinsics',
      sourceFile: 'HLSLTextureHelperParameterIntrinsics.hpp',
      description: 'Covers shader helpers that take Texture2D, Texture2DArray, Texture3D, and Sampler directly so HLSL intrinsic lowering works for standalone sampled texture parameters.',
      validates: [
        'HLSL helper signatures can contain standalone Texture2D, Texture2DArray, Texture3D, and Sampler parameters.',
        'Texture2D helper parameters lower sample, sampleGrad, and gatherRed to native HLSL calls.',
        'Texture2DArray helper parameters lower sample and gatherGreen with float3(uv, layer) array coordinates.',
        'Texture3D helper parameters lower sample and sampleGrad to native HLSL calls.'
      ],
      watchouts: [
        'Texture3D gather remains unsupported by design and is not part of this fixture.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Standalone sampled texture intrinsic helper fixture should generate successfully.');
        await t.expectFileContains('msl/HLSLTextureHelperParameterIntrinsicsPass.msl', 'sampleTexture2D', 'MSL should emit the specialized Texture2D helper.');
        await t.expectFileContains('msl/HLSLTextureHelperParameterIntrinsicsPass.msl', 'sampleTexture2DArray', 'MSL should emit the specialized Texture2DArray helper.');
        await t.expectFileContains('msl/HLSLTextureHelperParameterIntrinsicsPass.msl', 'sampleTexture3D', 'MSL should emit the specialized Texture3D helper.');
        await t.expectFileContains('spv/HLSLTextureHelperParameterIntrinsicsPass.spvasm', 'OpImageSampleExplicitLod', 'Compute SPIR-V should emit explicit-LOD sampling for sample/sampleGrad.');
        await t.expectFileContains('spv/HLSLTextureHelperParameterIntrinsicsPass.spvasm', 'OpImageGather', 'SPIR-V should emit OpImageGather for gatherRed/gatherGreen.');
        await t.expectFileNotContains('generate_result.hpp', 'texture->sample', 'Generated shader artifacts must not keep raw DSL texture arrow sample calls.');
        await t.expectFileNotContains('generate_result.hpp', 'texture->sampleGrad', 'Generated shader artifacts must not keep raw DSL texture arrow sampleGrad calls.');
        await t.expectFileNotContains('generate_result.hpp', 'texture->gather', 'Generated shader artifacts must not keep raw DSL texture arrow gather calls.');
        await t.expectFileNotContains('generate_result.hpp', 'must return void in the current DSL subset', 'Texture intrinsic calls must not be reported as old behavior-method return violations.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-matrix-subscript-metal-semantics',
      title: 'Regression: HLSL matrix subscripts preserve Metal/DSL column semantics',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'matrix', 'vulkan', 'metal-semantics'],
      fixtureDir: 'hlsl-matrix-subscript-metal-semantics',
      sourceFile: 'MatrixSubscriptMetalSemantics.hpp',
      description: 'Covers UGL matrix operator[] lowering for HLSL so direct projection-matrix element reads such as `proj[3][2]` keep the same column-vector semantics used by Metal and the DSL.',
      validates: [
        'Generated HLSL transposes matrix values before applying the first matrix subscript.',
        'Nested element reads like `projection[3][2]` no longer silently become HLSL row-major reads.',
        'Nested element writes lower to the transposed HLSL storage coordinate instead of assigning through a temporary transpose result.',
        'Whole-column reads like `projection[3]` stay valid for DXC/SPIR-V generation.'
      ],
      watchouts: [
        'If this regresses, infinite reversed-Z helpers can read `proj[2][3]` and `proj[3][2]` swapped on Vulkan while ordinary matrix multiplication still appears correct.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Matrix subscript semantics fixture should generate successfully.');
        await t.expectFileContains('msl/MatrixSubscriptMetalSemanticsPass.msl', 'projection[3][2]', 'MSL should preserve native column-major matrix subscript indexing.');
        await t.expectFileContains('msl/MatrixSubscriptMetalSemanticsPass.msl', 'projection[2][3]', 'MSL should preserve native column-major matrix subscript indexing.');
        await t.expectFileContains('spv/MatrixSubscriptMetalSemanticsPass.raw.spvasm', 'OpTypeMatrix', 'SPIR-V should lower float4x4 with native SPIR-V matrix column indexing.');
        await t.expectFileContains('spv/MatrixSubscriptMetalSemanticsPass.raw.spvasm', 'OpAccessChain', 'SPIR-V should emit matrix element access chains cleanly.');
      }
    }),
    createFixtureCase({
      id: 'implicit-this-shader-helper-regression',
      title: 'Diagnostic: compute shader class rejects member helpers with implicit this',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'helpers', 'this', 'shader-class', 'validation'],
      fixtureDir: 'implicit-this-shader-helper-regression',
      sourceFile: 'ImplicitThisShaderHelperRegression.hpp',
      description: 'Confirms compute shader classes reject ordinary member helpers before implicit-this lowering can hide unsupported shader-class scope.',
      validates: [
        'IComputeClass allows constructor and compute only.',
        'The diagnostic names the first illegal member helper instead of continuing into backend lowering.'
      ],
      watchouts: [
        'This fixture used to validate member helper lowering; it now guards the stricter shader-class boundary.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject member helper methods on ComputeClass.');
        await t.expectStepOutputContains('uglc', 'ImplicitThisShaderHelperRegression.hpp', 'Diagnostic output should identify the invalid member helper source.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-helper-parameter',
      title: 'Regression: shader helpers can take BindGroup parameters and forward them across HLSL/MSL',
      group: 'regressions',
      labels: ['regression', 'bindgroup', 'helpers', 'hlsl', 'msl'],
      fixtureDir: 'bindgroup-helper-parameter',
      sourceFile: 'BindGroupHelperParameter.hpp',
      description: 'Covers namespace-scoped shader helpers that take `BindGroup<T>` directly so Metal can keep one argument-buffer pointer while HLSL passes one local handle struct backed by flat descriptor globals.',
      validates: [
        'MSL helper signatures accept `BindGroup<T>` as a `const constant T*` argument-buffer pointer.',
        'HLSL helper signatures lower `BindGroup<T>` parameters to one generated handle struct.',
        'Helper-to-helper and entry-to-helper calls preserve one bind-group handle argument on the HLSL path.'
      ],
      watchouts: [
        'Without this regression, helper signatures can look correct while call sites or nested helper forwarding silently drift from the HLSL handle ABI.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Bind-group helper-parameter fixture should generate successfully.');
        await t.expectFileContains('msl/BindGroupHelperParameterPass.msl', 'BindGroupHelperParameterHelpers__SampleRed', 'MSL should specialize and emit the BindGroup helper SampleRed.');
        await t.expectFileContains('msl/BindGroupHelperParameterPass.msl', 'BindGroupHelperParameterHelpers__StoreValue', 'MSL should specialize and emit the BindGroup helper StoreValue.');
        await t.expectFileContains('msl/BindGroupHelperParameterPass.msl', 'BindGroupHelperParameterHelpers__SampleAndStore', 'MSL should specialize and emit the forwarding BindGroup helper SampleAndStore.');
        await t.expectFileContains('spv/BindGroupHelperParameterPass.spvasm', 'OpImageSampleExplicitLod', 'Compute SPIR-V should lower implicit texture sampling inside BindGroup helpers to explicit LOD 0.');
        await t.expectFileContains('spv/BindGroupHelperParameterPass.spvasm', 'Binding 2', 'SPIR-V should preserve the writable storage buffer binding.');
      }
    }),
    createFixtureCase({
      id: 'namespace-reachable-helper-only',
      title: 'Regression: shader artifacts emit only reachable namespace helpers',
      group: 'regressions',
      labels: ['regression', 'namespace', 'reachability', 'hlsl', 'msl'],
      fixtureDir: 'namespace-reachable-helper-only',
      sourceFile: 'NamespaceReachableHelperOnly.hpp',
      description: 'Covers a namespace that contains both a reachable shader helper and an unreachable host-only poison helper, so HLSL/MSL only emit the entry-reachable declaration set.',
      validates: [
        'A reachable namespace helper remains emitted and callable from shader entry code.',
        'Unreachable namespace helpers and host-only records in the same namespace do not enter shader backend source.',
        'The generated shader artifact does not fail just because the namespace contains unused host-only resource declarations.'
      ],
      watchouts: [
        'This protects the WVM-style failure where referencing one namespace helper pulled an entire shader library namespace into the current pass.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Reachable namespace-helper fixture should generate successfully.');
        const mslSource = await t.readArtifact('msl/NamespaceReachableHelperOnlyPass.msl');
        const spvSource = await t.readArtifact('spv/NamespaceReachableHelperOnlyPass.spvasm');
        t.recordCheck('MSL shader source should be extractable for namespace reachability checks.', mslSource.length > 0, 'Extracted MSL shader source.');
        t.recordCheck('MSL should emit and call the reachable namespace helper.', mslSource.includes('NamespaceReachableHelperOnlyHelpers__reachableValue(uint value)') && mslSource.includes('NamespaceReachableHelperOnlyHelpers__reachableValue(threadID.x)'), 'Expected reachable helper definition and call in MSL source.');
        t.recordCheck('MSL should not emit the unreachable poison helper.', !mslSource.includes('unusedHostOnlyPoison'), 'Unexpected unreachable poison helper in MSL source.');
        t.recordCheck('MSL should not emit the unreachable host-only record.', !mslSource.includes('UnusedHostOnlyPack'), 'Unexpected host-only record in MSL source.');
        t.recordCheck('SPIR-V should emit cleanly without unreachable host-only declarations.', spvSource.length > 0 && !spvSource.includes('unusedHostOnlyPoison') && !spvSource.includes('UnusedHostOnlyPack'), 'Expected validated SPIR-V without unreachable symbols.');
      }
    }),
    createFixtureCase({
      id: 'namespace-global-helper-dependency',
      title: 'Regression: namespace helpers can depend on later global helper definitions',
      group: 'regressions',
      labels: ['regression', 'namespace', 'helper', 'prototype', 'hlsl', 'msl'],
      fixtureDir: 'namespace-global-helper-dependency',
      sourceFile: 'NamespaceGlobalHelperDependency.hpp',
      description: 'Covers a namespace helper that calls a global helper whose definition appears later in the source file, forcing HLSL/MSL to emit stable helper prototypes before definitions.',
      validates: [
        'Global helper prototypes are emitted before helper definitions.',
        'Namespace helper definitions stay wrapped in their lexical namespace.',
        'A namespaced helper can call a reachable global helper without depending on source-definition order.'
      ],
      watchouts: [
        'Without a prototype pass, this pattern can compile as C++ but fail in generated HLSL/MSL due to undeclared helper calls.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Namespace/global helper dependency fixture should generate successfully.');
        const mslSource = await t.readArtifact('msl/NamespaceGlobalHelperDependencyPass.msl');
        const mslPrototype = mslSource.indexOf('float3 namespaceGlobalScale(NamespaceGlobalHelperDependencyData data, float scale);');
        const mslNamespaceHelper = mslSource.indexOf('float3 NamespaceGlobalHelperDependencyHelpers__buildScaledValue(float baseValue)');
        const mslHelperCall = mslSource.indexOf('return namespaceGlobalScale(data, 2.0f);');
        t.recordCheck('MSL should emit a global helper prototype before the namespace helper call.', mslPrototype >= 0 && mslNamespaceHelper >= 0 && mslHelperCall >= 0 && mslPrototype < mslHelperCall, 'Expected MSL prototype before namespace helper call.');
        t.recordCheck('Entry code should call the namespace helper.', mslSource.includes('NamespaceGlobalHelperDependencyHelpers__buildScaledValue(float(threadID.x))'), 'Expected entry call to buildScaledValue.');
        await t.expectArtifactExists('spv/NamespaceGlobalHelperDependencyPass.spvasm', 'SPIR-V should be emitted for the namespace/global helper dependency fixture.');
      }
    }),
    createFixtureCase({
      id: 'record-method-global-helper-ordering',
      title: 'Regression: record methods can call global helpers emitted as prototypes',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'msl', 'record', 'helper', 'prototype', 'namespace'],
      fixtureDir: 'record-method-global-helper-ordering',
      sourceFile: 'RecordMethodGlobalHelperOrdering.hpp',
      description: 'Covers a namespace record whose method calls a reachable global helper and a namespace constant, matching WVM Clipmap and Lighting record methods in generated shader code.',
      validates: [
        'HLSL and MSL emit selected record forward declarations before helper prototypes.',
        'HLSL and MSL emit global helper prototypes before full record method bodies that call those helpers.',
        'HLSL and MSL keep namespace constants visible before record method bodies that reference them.',
        'The generated shader still compiles through both MSL and HLSL backend validation.'
      ],
      watchouts: [
        'Without the forward-declaration/prototype phase, shader backends can reject a record method body with an undeclared global helper even though the DSL source is valid C++.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Record-method helper ordering fixture should generate successfully.');
        const mslSource = await t.readArtifact('msl/RecordMethodGlobalHelperOrderingPass.msl');
        const mslPayloadDef = mslSource.indexOf('struct RecordMethodGlobalHelperOrderingPayload');
        const mslPrototype = mslSource.indexOf('float3 recordMethodGlobalScale(RecordMethodGlobalHelperOrderingPayload payload, float scale);');
        const mslHelperCall = mslSource.indexOf('return recordMethodGlobalScale(payload, 2.0f);');
        t.recordCheck('MSL should declare payload records before helper prototypes.', mslPayloadDef >= 0 && mslPrototype >= 0 && mslPayloadDef < mslPrototype, 'Expected MSL payload definition before the global helper prototype.');
        t.recordCheck('MSL should emit the global helper prototype before the record method call.', mslPrototype >= 0 && mslHelperCall >= 0 && mslPrototype < mslHelperCall, 'Expected MSL global helper prototype before the record method call.');
        t.recordCheck('Entry code should invoke the lowered record method.', mslSource.includes('RecordMethodGlobalHelperOrderingTypes__Accumulator_evaluate(threadID.x)'), 'Expected entry call to Accumulator::evaluate.');
        await t.expectFileContains('spv/RecordMethodGlobalHelperOrderingPass.spvasm', '%float_2 = OpConstant %float 2', 'SPIR-V should fold and emit the namespace constant used by the record method.');
      }
    }),
    createFixtureCase({
      id: 'record-field-default-namespace-constant',
      title: 'Regression: record field defaults collect namespace constants',
      group: 'regressions',
      labels: ['regression', 'record', 'namespace', 'constant', 'reachability', 'hlsl', 'msl'],
      fixtureDir: 'record-field-default-namespace-constant',
      sourceFile: 'RecordFieldDefaultNamespaceConstant.hpp',
      description: 'Covers a shader record whose field default initializer references a namespace-scoped constant, matching WVM SpdHiZParams reduceMode defaults.',
      validates: [
        'Field default initializers are scanned during record dependency collection.',
        'Namespace constants referenced only from record field defaults are emitted into HLSL and MSL shader artifacts.',
        'The generated Metal shader does not fail with an undeclared namespace constant at runtime compile.'
      ],
      watchouts: [
        'Without field-initializer reachability, a record definition can reference a namespace constant that was never emitted into the shader source.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Record field default namespace constant fixture should generate successfully.');
        await t.expectFileContains('msl/RecordFieldDefaultNamespaceConstantPass.msl', '(__UGL__constructedValue.mode = 7u);', 'MSL record default constructor should initialize mode with the resolved namespace constant 7u.');
        await t.expectFileContains('spv/RecordFieldDefaultNamespaceConstantPass.spvasm', '%uint_7 = OpConstant %uint 7', 'SPIR-V should emit the resolved namespace constant 7 used by the record field default.');
      }
    }),
    createFixtureCase({
      id: 'init-list-helper-dependency',
      title: 'Regression: initializer-list helper calls are entry-reachable',
      group: 'regressions',
      labels: ['regression', 'reachability', 'initializer-list', 'helper', 'hlsl', 'msl'],
      fixtureDir: 'init-list-helper-dependency',
      sourceFile: 'InitListHelperDependency.hpp',
      description: 'Covers helper calls nested inside array initializer lists so ShaderReferenceVisitor traverses `InitListExpr` and collects those callees before backend codegen.',
      validates: [
        'Helper calls inside initializer-list elements are treated as shader-entry reachable.',
        'HLSL and MSL emit the helper definitions used by initializer-list expressions.',
        'The generated shader backend source does not fail with undeclared helper calls from array initializers.'
      ],
      watchouts: [
        'This mirrors WVM tessellation helpers that build arrays with calls like `getClipSpacePos(...)` inside initializer lists.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Initializer-list helper dependency fixture should generate successfully.');
        const mslSource = await t.readArtifact('msl/InitListHelperDependencyPass.msl');
        const spvSource = await t.readArtifact('spv/InitListHelperDependencyPass.spvasm');
        t.recordCheck('MSL should emit the clip helper used inside the initializer list.', mslSource.includes('initListMakeClip'), 'Expected initListMakeClip in MSL source.');
        t.recordCheck('MSL should emit the screen helper used inside the nested initializer list.', mslSource.includes('initListMakeScreen'), 'Expected initListMakeScreen in MSL source.');
        t.recordCheck('SPIR-V should be generated for the initializer-list helper dependency fixture.', spvSource.length > 0, 'Expected non-empty validated SPIR-V disassembly.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-resource-element-method-record-ordering',
      title: 'Regression: HLSL resource element method records are ordered before resource declarations',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'resource', 'structured-buffer', 'record-methods', 'ordering'],
      fixtureDir: 'hlsl-resource-element-method-record-ordering',
      sourceFile: 'HLSLResourceElementMethodRecordOrdering.hpp',
      description: 'Covers a `StructuredBuffer<T>` element record that has methods and helper dependencies, forcing HLSL to emit scalar helper prototypes, the element record, resource declarations, and record-typed helper signatures in a valid order.',
      validates: [
        'Resource element records with method bodies are defined before HLSL handle structs and resource declarations use them.',
        'Scalar helper prototypes needed by resource element record methods are emitted before those method bodies.',
        'Helpers whose signatures mention the resource element record are not emitted before the record exists.'
      ],
      watchouts: [
        'This mirrors WVM structured-buffer element records such as tessellation key data.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Resource element method-record ordering fixture should generate successfully.');
        await t.expectFileContains('msl/HLSLResourceElementMethodRecordOrderingPass.msl', 'struct HLSLResourceElementMethodRecordOrderingTypes__KeyData', 'MSL should emit the resource element record definition.');
        await t.expectFileContains('msl/HLSLResourceElementMethodRecordOrderingPass.msl', 'incrementKey', 'MSL should emit the helper referenced by the record method.');
        await t.expectFileContains('msl/HLSLResourceElementMethodRecordOrderingPass.msl', 'processKey', 'MSL should emit the record-typed helper.');
        await t.expectArtifactExists('spv/HLSLResourceElementMethodRecordOrderingPass.spvasm', 'Resource element method-record ordering fixture should emit validated SPIR-V.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-namespace-source-order',
      title: 'Regression: HLSL namespace helpers are prototyped before record methods',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'namespace', 'ordering'],
      fixtureDir: 'hlsl-namespace-source-order',
      sourceFile: 'NamespaceSourceOrder.hpp',
      description: 'Covers namespace-scoped helpers declared before a record with methods that call them, so HLSL emits a visible helper prototype before the flattened record method body.',
      validates: [
        'Namespace free functions remain inside the original namespace.',
        'A namespace helper prototype is emitted before a namespace record method body that calls it.',
        'Record methods use namespace-qualified helper calls that DXC resolves inside struct method bodies.'
      ],
      watchouts: [
        'This guards the exact pattern used by Clipmap helpers where a struct method calls a same-namespace free function declared earlier in the DSL.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Namespace source-order fixture should generate successfully.');
        await t.expectFileContains('msl/HlslNamespaceSourceOrderPass.msl', 'HlslNamespaceSourceOrder__AddOne', 'MSL should emit the namespace helper prototype and definition before callers.');
        await t.expectFileContains('msl/HlslNamespaceSourceOrderPass.msl', 'HlslNamespaceSourceOrder__Accumulator', 'MSL should emit the namespace record definition.');
        await t.expectArtifactExists('spv/HlslNamespaceSourceOrderPass.spvasm', 'Namespace source-order fixture should emit validated SPIR-V.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-helper-parameter-multi',
      title: 'Regression: multiple BindGroup helper parameters keep expansion order stable',
      group: 'regressions',
      labels: ['regression', 'bindgroup', 'helpers', 'abi', 'hlsl', 'msl'],
      fixtureDir: 'bindgroup-helper-parameter-multi',
      sourceFile: 'BindGroupHelperParameterMulti.hpp',
      description: 'Covers helper functions that take more than one `BindGroup<T>` parameter with a scalar in between, so HLSL keeps one handle struct per bind group while Metal keeps the original pointer-shaped helper ABI.',
      validates: [
        'MSL helper signatures preserve both bind-group pointer parameters around the scalar parameter.',
        'HLSL helper signatures preserve both bind-group handle parameters around the scalar parameter.',
        'Nested helper calls and entry calls keep the same multi-bind-group handle order.'
      ],
      watchouts: [
        'Without this regression, a backend can still compile but silently drift helper ABI ordering once more than one bind group handle participates in the same call.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Multi bind-group helper-parameter fixture should generate successfully.');
        await t.expectFileContains('msl/BindGroupHelperParameterMultiPass.msl', 'BindGroupHelperParameterMultiHelpers__ComputeValue', 'MSL should specialize and emit ComputeValue with both bind groups.');
        await t.expectFileContains('msl/BindGroupHelperParameterMultiPass.msl', 'BindGroupHelperParameterMultiHelpers__WriteValue', 'MSL should specialize and emit WriteValue with both bind groups.');
        await t.expectFileContains('spv/BindGroupHelperParameterMultiPass.spvasm', 'DescriptorSet 0', 'SPIR-V should bind the first bind group on DescriptorSet 0.');
        await t.expectFileContains('spv/BindGroupHelperParameterMultiPass.spvasm', 'DescriptorSet 1', 'SPIR-V should bind the second bind group on DescriptorSet 1.');
        await t.expectFileContains('spv/BindGroupHelperParameterMultiPass.spvasm', 'OpImageSampleExplicitLod', 'Compute SPIR-V should sample from the first bind group with explicit LOD 0.');
      }
    }),
    createFixtureCase({
      id: 'structured-buffer-readonly',
      title: 'Regression: read-only StructuredBuffer binds as t-register storage with read-only host access',
      group: 'regressions',
      labels: ['regression', 'compute', 'structured-buffer', 'readonly'],
      fixtureDir: 'structured-buffer-readonly',
      sourceFile: 'StructuredBufferReadOnly.hpp',
      description: 'Covers the new read-only StructuredBuffer path so the compiler emits a read-only storage-buffer binding model instead of silently treating every structured buffer as RW.',
      validates: [
        'Read-only `StructuredBuffer<T>` bind-group fields lower to HLSL `StructuredBuffer<T>` declarations on `t` registers.',
        'Generated host bind-group layout marks read-only structured buffers with `StorageBufferAccess::ReadOnly`.',
        'The compute codegen path still succeeds for shaders that only read from a structured buffer.'
      ],
      watchouts: [
        'This is the key regression guard for the StructuredBuffer/RWStructuredBuffer split. Without it, future refactors can accidentally collapse the two back into read-write bindings.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Read-only StructuredBuffer fixture should generate successfully.');
        await t.expectFileContains('msl/StructuredBufferReadOnlyPass.msl', 'const device uint* values [[id(0)]];', 'MSL should bind read-only StructuredBuffer as const device pointer.');
        await t.expectFileContains('spv/StructuredBufferReadOnlyPass.spvasm', 'DescriptorSet 0', 'Read-only StructuredBuffer SPIR-V should emit DescriptorSet 0.');
        await t.expectFileContains('spv/StructuredBufferReadOnlyPass.spvasm', 'Binding 0', 'Read-only StructuredBuffer SPIR-V should emit Binding 0.');
        await t.expectFileContains('spv/StructuredBufferReadOnlyPass.spvasm', 'NonWritable', 'Read-only StructuredBuffer SPIR-V should decorate the storage buffer NonWritable.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].buffer.access = GVM::RHI::StorageBufferAccess::ReadOnly', 'Host bind-group layout should preserve read-only storage-buffer access.');
      }
    }),
    createFixtureCase({
      id: 'structured-buffer-atomic-load-readonly',
      title: 'Regression: read-only StructuredBuffer atomicLoad keeps const Metal overloads',
      group: 'regressions',
      labels: ['regression', 'compute', 'structured-buffer', 'atomic', 'msl'],
      fixtureDir: 'structured-buffer-atomic-load-readonly',
      sourceFile: 'StructuredBufferAtomicLoadReadOnly.hpp',
      description: 'Covers the Metal path where a read-only StructuredBuffer plain uint field is only accessed through atomicLoad, so UGLC infers the atomic layout and the embedded MSL prelude keeps const-qualified device/threadgroup atomicLoad overloads.',
      validates: [
        'Read-only `StructuredBuffer<T>` with atomicLoad on plain fields still generates successfully.',
        'Generated HLSL keeps the bind-group resource on a read-only `t` register.',
        'Generated MSL prelude exposes const-qualified `device` and `threadgroup` atomicLoad overloads.'
      ],
      watchouts: [
        'Without this, a prelude refactor can silently make `atomicLoad` require mutable atomics again and break valid read-only StructuredBuffer shaders in Metal.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Read-only StructuredBuffer atomic-load fixture should generate successfully.');
        await t.expectFileContains('msl/StructuredBufferAtomicLoadReadOnlyPass.msl', 'const device StructuredBufferAtomicLoadInputCounter* inputCounter [[id(0)]];', 'MSL should bind read-only atomic StructuredBuffer as const device pointer.');
        await t.expectFileContains('msl/StructuredBufferAtomicLoadReadOnlyPass.msl', 'atomicLoad((*(const device atomic_uint*)&(tessBindGroup->inputCounter[0].keyCounter)))', 'MSL should lower atomicLoad on a read-only StructuredBuffer field.');
        await t.expectFileContains('spv/StructuredBufferAtomicLoadReadOnlyPass.spvasm', 'NonWritable', 'SPIR-V should decorate the read-only StructuredBuffer NonWritable.');
        await t.expectFileContains('spv/StructuredBufferAtomicLoadReadOnlyPass.spvasm', 'OpAtomicLoad', 'SPIR-V should emit OpAtomicLoad for atomicLoad.');
        await t.expectFileContains('generate_result.hpp', 'inline T atomicLoad(const device atomic<T>& a)', 'MSL prelude should accept const device atomics for atomicLoad.');
        await t.expectFileContains('generate_result.hpp', 'inline T atomicLoad(const threadgroup atomic<T>& a)', 'MSL prelude should accept const threadgroup atomics for atomicLoad.');
      }
    }),
    createFixtureCase({
      id: 'atomic-auto-layout',
      title: 'Regression: atomic use infers Metal atomic layout from plain DSL types',
      group: 'regressions',
      labels: ['regression', 'compute', 'structured-buffer', 'atomic', 'msl', 'hlsl'],
      fixtureDir: 'atomic-auto-layout',
      sourceFile: 'AtomicAutoLayout.hpp',
      description: 'Covers the HLSL-style DSL path where shader code calls atomic builtins on ordinary uint lvalues and UGLC infers which Metal resources require atomic<T> layout.',
      validates: [
        'Plain `uint` structured-buffer elements can be passed to atomic builtins without writing `Atomic<uint>` in DSL declarations.',
        'MSL lowers only atomic targets to `atomic<unsigned int>` while leaving ordinary fields plain.',
        'HLSL remains natural and does not expose Metal atomic layout requirements.'
      ],
      watchouts: [
        'This protects the DSL from reintroducing user-visible Atomic<T> resource declarations just to satisfy Metal layout spelling.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Atomic auto-layout fixture should generate successfully.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'device uint* counters [[id(0)]];', 'MSL keeps plain uint ABI layout on RWStructuredBuffer bindings.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'device uint* masks [[id(3)]];', 'MSL keeps plain uint ABI layout on masks RWStructuredBuffer binding.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'atomicAdd((*(device atomic_uint*)&(bindGroup->counters[threadID.x])), 1u)', 'MSL lowers atomicAdd on scalar buffer elements through an atomic_uint address view.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'atomicAnd((*(device atomic_uint*)&(bindGroup->masks[threadID.x])), 4294967280u)', 'MSL lowers atomicAnd on scalar buffer elements through an atomic_uint address view.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'atomicAdd((*(device atomic_uint*)&(bindGroup->records[0].keyCounter)), counterBase)', 'MSL lowers atomicAdd on struct fields through an atomic_uint address view.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'atomicAnd((*(device atomic_uint*)&(bindGroup->records[0].maskCounter)), maskBase)', 'MSL lowers atomicAnd on struct fields through an atomic_uint address view.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'uint ordinaryCounter;', 'MSL should leave non-atomic struct fields plain.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'atomicOr((*(threadgroup atomic_uint*)&(scratch[0])),', 'MSL lowers atomicOr on groupshared arrays through a threadgroup atomic_uint view.');
        await t.expectFileContains('msl/AtomicAutoLayoutPass.msl', 'atomicAnd((*(threadgroup atomic_uint*)&(andScratch[0])),', 'MSL lowers atomicAnd on groupshared arrays through a threadgroup atomic_uint view.');
        await t.expectFileContains('generate_result.hpp', 'atomic_fetch_and_explicit(&a, (T)b, memory_order_relaxed)', 'MSL prelude should expose atomicAnd through Metal atomic fetch-and.');
        await t.expectFileContains('spv/AtomicAutoLayoutPass.spvasm', 'OpAtomicAnd', 'SPIR-V should emit OpAtomicAnd for atomicAnd calls.');
        await t.expectFileContains('spv/AtomicAutoLayoutPass.spvasm', 'OpAtomicIAdd', 'SPIR-V should emit OpAtomicIAdd for atomicAdd calls.');
        await t.expectFileNotContains('generate_result.hpp', 'Atomic<unsigned int>', 'Generated shader code should not require a user-visible Atomic<T> wrapper for the auto-layout fixture.');
      }
    }),
    createFixtureCase({
      id: 'atomic-ordinary-access',
      title: 'Regression: ordinary accesses to inferred Metal atomics stay non-atomic',
      group: 'regressions',
      labels: ['regression', 'compute', 'atomic', 'msl', 'hlsl'],
      fixtureDir: 'atomic-ordinary-access',
      sourceFile: 'AtomicOrdinaryAccess.hpp',
      description: 'Covers DSL code that uses explicit atomic builtins and ordinary reads/writes on the same uint storage so MSL bridges plain access through relaxed load/store without changing HLSL semantics.',
      validates: [
        'MSL still infers atomic storage for scalar buffers, structured fields, and groupshared arrays used by atomic builtins.',
        'Ordinary MSL reads and writes to inferred atomic storage lower through atomicLoad/atomicStore instead of fetch-add operations.',
        'HLSL keeps ordinary compound assignment as a plain read-modify-write and only lowers explicit atomicAdd calls to InterlockedAdd.'
      ],
      watchouts: [
        'Without this regression, Metal-only atomic layout can either fail to compile on ordinary access or accidentally make HLSL-plain operations atomic.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Atomic ordinary-access fixture should generate successfully.');
        const mslSource = await t.readArtifact('msl/AtomicOrdinaryAccessPass.msl');
        const spvSource = await t.readArtifact('spv/AtomicOrdinaryAccessPass.spvasm');
        const mslAtomicAddCalls = (mslSource.match(/atomicAdd\(\(\*\(/g) ?? []).length;
        const spvAtomicIAddCount = (spvSource.match(/OpAtomicIAdd\b/g) ?? []).length;

        t.recordCheck('MSL shader source should be extractable for atomic ordinary-access checks.', mslSource.length > 0, 'Extracted MSL shader source.');
        t.recordCheck('MSL keeps plain uint buffer/struct/threadgroup ABI declarations.', mslSource.includes('device uint* counters [[id(0)]];') && mslSource.includes('uint counter;') && mslSource.includes('threadgroup uint scratch[1];'), 'Expected plain uint storage declarations in emitted MSL.');
        t.recordCheck('MSL keeps ordinary accesses non-atomic while atomic calls use atomic_uint address casts.', mslSource.includes('(bindGroup->counters[threadID.x] += 1u);') && mslSource.includes('(scratch[0] = (scratch[0] + 1u));') && mslSource.includes('atomicLoad((*(const threadgroup atomic_uint*)&(scratch[0])))'), 'Expected non-atomic ordinary accesses alongside explicit atomic_uint casts in emitted MSL.');
        t.recordCheck('MSL should only keep the two explicit atomicAdd calls.', mslAtomicAddCalls === 2, `Expected 2 explicit atomicAdd calls in MSL, found ${mslAtomicAddCalls}.`);
        t.recordCheck('SPIR-V should only emit two OpAtomicIAdd instructions for explicit atomicAdd calls.', spvAtomicIAddCount === 2, `Expected 2 OpAtomicIAdd instructions in SPIR-V, found ${spvAtomicIAddCount}.`);
      }
    }),
    createFixtureCase({
      id: 'msl-atomic-structured-buffer-helper-parameter',
      title: 'Regression: MSL atomic structured-buffer helper parameters keep atomic pointer types',
      group: 'regressions',
      labels: ['regression', 'compute', 'structured-buffer', 'atomic', 'helpers', 'msl'],
      fixtureDir: 'msl-atomic-structured-buffer-helper-parameter',
      sourceFile: 'MSLAtomicStructuredBufferHelperParameter.hpp',
      description: 'Covers namespace helpers that take RWStructuredBuffer<uint> parameters and use those parameters as atomic targets, matching downstream visibility-buffer append helpers.',
      validates: [
        'MSL helper signatures lower atomic RWStructuredBuffer<uint> parameters to device atomic<unsigned int>*.',
        'MSL argument-buffer fields passed into those helpers are also inferred as atomic pointers.',
        'Non-atomic RWStructuredBuffer<uint> resources remain plain device unsigned int*.',
        'HLSL stays on the natural RWStructuredBuffer<unsigned int> ABI.'
      ],
      watchouts: [
        'Without this, Metal helper signatures accept device unsigned int* and then fail when atomicAdd/atomicMax require device atomic<unsigned int>&.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'MSL atomic helper-parameter fixture should generate successfully.');
        await t.expectFileContains('msl/MSLAtomicStructuredBufferHelperParameterPass.msl', 'device uint* payloads [[id(0)]];', 'MSL should leave non-atomic RWStructuredBuffer resources plain.');
        await t.expectFileContains('msl/MSLAtomicStructuredBufferHelperParameterPass.msl', 'MSLAtomicStructuredBufferHelperParameterHelpers__allocateIndex__R_', 'MSL should specialize the RWStructuredBuffer helper.');
        await t.expectFileContains('msl/MSLAtomicStructuredBufferHelperParameterPass.msl', 'atomicAdd((*(device atomic_uint*)&(bindGroup_counter[0])), 1u)', 'MSL helper should lower atomicAdd through an atomic_uint view.');
        await t.expectFileContains('msl/MSLAtomicStructuredBufferHelperParameterPass.msl', 'atomicMax((*(device atomic_uint*)&(bindGroup_overflow[0])), 1u)', 'MSL helper should lower atomicMax through an atomic_uint view.');
        await t.expectFileContains('spv/MSLAtomicStructuredBufferHelperParameterPass.spvasm', 'OpAtomicIAdd', 'SPIR-V should emit OpAtomicIAdd for counter allocation.');
        await t.expectFileContains('spv/MSLAtomicStructuredBufferHelperParameterPass.spvasm', 'OpAtomicUMax', 'SPIR-V should emit OpAtomicUMax for overflow tracking.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-binding31',
      title: 'Regression: bind-group resources support explicit [[Binding31]]',
      group: 'regressions',
      labels: ['regression', 'bindgroup', 'binding', 'abi'],
      fixtureDir: 'bindgroup-binding31',
      sourceFile: 'BindGroupBinding31.hpp',
      description: 'Locks in the widened bind-group resource binding ABI so higher resource indices do not silently fall back to local macro hacks in downstream DSL codebases.',
      validates: [
        'UGLC accepts bind-group resources annotated with `[[Binding31]]`.',
        'Generated host layout entries keep the explicit binding index.',
        'Generated shader source keeps the same explicit resource id.'
      ],
      watchouts: [
        'This is specifically the compatibility line needed before projects migrate away from ad-hoc local `Binding8+` macro definitions.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Binding31 fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].binding = 31', 'Bind-group layout entries should preserve [[Binding31]].');
        await t.expectFileContains('generate_result.hpp', 'bindgroupEntry[0].binding = 31', 'Bind-group resource entries should preserve [[Binding31]].');
        await t.expectFileContains('generate_result.hpp', 'values [[id(31)]]', 'Generated shader bind-group parameters should use the explicit [[Binding31]] id.');
      }
    }),
    createFixtureCase({
      id: 'resource-usage-reset',
      title: 'Regression: resource usage scratch state resets between translated resources',
      group: 'regressions',
      labels: ['regression', 'resources', 'buffer', 'texture', 'usage'],
      fixtureDir: 'resource-usage-reset',
      sourceFile: 'ResourceUsageReset.hpp',
      description: 'Covers the host-side resource descriptor translation paths with multiple buffers and textures that intentionally use different usage masks. This protects against stale scratch usage state bleeding from one translated resource declaration into the next.',
      validates: [
        'Each translated buffer keeps only its own declared usage flags.',
        'Each translated texture keeps only its own declared usage flags.',
        'Buffer and texture descriptor generation remain stable for a minimal AbstractRenderer fixture.'
      ],
      watchouts: [
        'Without this regression, later resource declarations can silently inherit usage bits from earlier ones and create invalid RHI descriptors.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated resource-usage-reset host header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Resource usage reset fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', '.label="VertexBuffer", .usage = GVM::RHI::BufferUsage::Vertex|GVM::RHI::BufferUsage::CopyDst, .size =', 'The first buffer should keep its declared vertex/copy-dst usage mask.');
        await t.expectFileContains('generate_result.hpp', '.label="UniformBuffer", .usage = GVM::RHI::BufferUsage::Uniform, .size =', 'A later buffer should not inherit usage bits from an earlier buffer.');
        await t.expectFileContains('generate_result.hpp', '.label="SampledTexture", .usage = GVM::RHI::TextureUsage::TextureBinding|GVM::RHI::TextureUsage::CopyDst, .dimension =', 'The first texture should keep its declared sampled/copy-dst usage mask.');
        await t.expectFileContains('generate_result.hpp', '.label="StorageTexture", .usage = GVM::RHI::TextureUsage::StorageBinding, .dimension =', 'A later texture should not inherit sampled usage bits from an earlier texture.');
      }
    }),
    createFixtureCase({
      id: 'timestamp-profiler-node',
      title: 'Regression: timestamp profiler scopes lower through queue pass nodes',
      group: 'regressions',
      labels: ['regression', 'timestamp', 'rhi', 'queue', 'compute', 'node'],
      fixtureDir: 'timestamp-profiler-node',
      sourceFile: 'TimestampProfilerNode.hpp',
      description: 'Covers the host-side DSL path for creating a GPU timestamp profiler, assigning a pass scope to a compute queue node, resolving it explicitly, and keeping the generated host header buildable.',
      validates: [
        'UGLC preserves the typed timestamp profiler field as the GVM RHI helper.',
        'DeviceProxy timestamp-profiler creation is reachable from DSL host code.',
        'Queue pass overloads preserve the explicit timestamp scope and resolve call.'
      ],
      watchouts: [
        'This protects the no-default-overhead policy: timestamp code only appears when the DSL source explicitly creates and passes a profiler scope.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated timestamp profiler host header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Timestamp profiler node fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'GVM::RHI::GpuTimestampFrameProfiler frameProfiler', 'Timestamp profiler fields should lower to the RHI helper type.');
        await t.expectFileContains('generate_result.hpp', 'frameProfiler = device->createTimestampFrameProfiler(2u, "TimestampNodeProfiler")', 'DeviceProxy should create and initialize the timestamp profiler explicitly.');
        await t.expectFileContains('generate_result.hpp', 'GVM::RHI::GpuTimestampFrameProfiler::Scope scope = frameProfiler.writePass("TimestampProfilerCompute")', 'Generated host code should allocate a pass-level timestamp scope.');
        await t.expectFileContains('generate_result.hpp', 'queue->computePass("TimestampProfilerCompute", scope, timestampPass->run(64u, 1u, 1u))', 'Queue compute pass should receive the timestamp scope as an explicit argument.');
        await t.expectFileContains('generate_result.hpp', 'queue->resolveTimestampProfiler(frameProfiler)', 'Timestamp resolve should stay explicit after the measured pass.');
      }
    }),
    createFixtureCase({
      id: 'render-overload-entry-selection',
      title: 'Regression: render entry selection remains stable with namespace helpers',
      group: 'regressions',
      labels: ['regression', 'render', 'overload', 'entry-selection'],
      fixtureDir: 'render-overload-entry-selection',
      sourceFile: 'RenderOverloadEntrySelection.hpp',
      description: 'Protects the overload-aware lookup path for render classes while keeping helper logic outside the shader class.',
      validates: [
        'The annotated constructor overload is still selected for pipeline setup.',
        'The real vertex/fragment entry overloads still drive `vertexMain` and `fragmentMain`.',
        'Namespace helper calls remain the legal way to share shader logic.'
      ],
      watchouts: [
        'Shader-class helper overloads are now rejected, so this fixture must not reintroduce same-class helpers.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Render overload selection fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'this->constructorMarker = 17u', 'The annotated constructor overload should remain the pipeline setup body.');
        await t.expectFileNotContains('generate_result.hpp', 'void create(uint wrongValue)', 'Ordinary create overload helpers should not be part of shader classes.');
        await t.expectFileContains('msl/RenderOverloadEntrySelectionPass__vertex.msl', 'uint vid [[vertex_id]]', 'MSL should select the real vertex entry overload.');
        await t.expectFileContains('msl/RenderOverloadEntrySelectionPass__vertex.msl', 'RenderOverloadVertexInput inputValue [[stage_in]]', 'MSL vertex entry should receive stage_in vertex input.');
        await t.expectFileContains('msl/RenderOverloadEntrySelectionPass__fragment.msl', 'RenderOverloadVertexOutput inputValue [[stage_in]]', 'MSL should select the real fragment entry overload.');
        await t.expectFileContains('msl/RenderOverloadEntrySelectionPass__vertex.msl', 'RenderOverloadEntrySelectionHelpers__buildVertexOutput(inputValue)', 'The selected vertex entry should call the namespace helper.');
        await t.expectFileContains('msl/RenderOverloadEntrySelectionPass__fragment.msl', 'RenderOverloadEntrySelectionHelpers__buildFrameBuffer__R_bindGroup(inputValue.uv', 'The selected fragment entry should call the namespace helper.');
        await t.expectFileContains('spv/RenderOverloadEntrySelectionPass__fragment.spvasm', 'OpImageSampleImplicitLod', 'SPIR-V fragment stage should sample from the bind group.');
        await t.expectFileNotContains('generate_result.hpp', '__REVERSED_VERTEX__OUTPUT__', 'MSL vertex entries emit native +Y-up clip-space positions directly without synthetic Y negation.');
      }
    }),
    createFixtureCase({
      id: 'compute-overload-entry-selection',
      title: 'Regression: compute entry selection remains stable with namespace helpers',
      group: 'regressions',
      labels: ['regression', 'compute', 'overload', 'entry-selection'],
      fixtureDir: 'compute-overload-entry-selection',
      sourceFile: 'ComputeOverloadEntrySelection.hpp',
      description: 'Protects the overload-aware lookup path for compute classes while keeping helper logic outside the shader class.',
      validates: [
        'The dispatch-thread overload still drives `computeMain`.',
        'Namespace helper calls remain the legal way to share compute shader logic.',
        'Workgroup metadata remains unchanged while overload disambiguation is active.'
      ],
      watchouts: [
        'Shader-class helper overloads are now rejected, so this fixture must not reintroduce same-class helpers.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Compute overload selection fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'computeDesp.workgroupX = 4', 'The selected compute entry should preserve its declared workgroup size.');
        await t.expectFileContains('msl/ComputeOverloadEntrySelectionPass.msl', 'uint3 threadID [[thread_position_in_grid]]', 'MSL should select the dispatch-thread compute overload.');
        await t.expectFileContains('msl/ComputeOverloadEntrySelectionPass.msl', 'ComputeOverloadEntrySelectionHelpers__writeValue', 'The dispatch-thread entry should call the namespace helper.');
        await t.expectFileContains('spv/ComputeOverloadEntrySelectionPass.spvasm', 'LocalSize 4 1 1', 'SPIR-V should preserve workgroup size 4x1x1.');
      }
    }),
    createFixtureCase({
      id: 'render-constructor-order',
      title: 'Regression: render constructor overrides run after descriptor setup and before pipeline creation',
      group: 'regressions',
      labels: ['regression', 'render', 'constructor', 'pipeline', 'ordering'],
      fixtureDir: 'render-constructor-order',
      sourceFile: 'RenderConstructorOrder.hpp',
      description: 'Protects the ordering contract for render-class constructor bodies. User-authored constructor code should see the fully generated pipeline descriptor, and any overrides must happen before the render pipeline object is created.',
      validates: [
        'Render constructor bodies run after the compiler-generated fragment state and descriptor setup.',
        'User-authored descriptor overrides appear before `createRenderPipeline(...)`.',
        'The generated render path still succeeds for a constructor that overrides the pipeline label.'
      ],
      watchouts: [
        'If this ordering regresses, user descriptor edits can be silently overwritten by later generated assignments.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Render constructor ordering fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'this->constructorMarker = 11u', 'Render constructor body should remain present in generated code.');
        await expectSnippetsInOrder(
          t,
          'generate_result.hpp',
          [
            'this->pipelineDescriptor.fragment = fragmentState',
            'this->constructorMarker = 11u',
            'this->pipeline = this->mDevice->createRenderPipeline(this->pipelineDescriptor)'
          ],
          'Render constructor body should run after descriptor setup and before render pipeline creation.'
        );
      }
    }),
    createFixtureCase({
      id: 'compute-constructor-order',
      title: 'Regression: compute constructor overrides run after descriptor setup and before pipeline creation',
      group: 'regressions',
      labels: ['regression', 'compute', 'constructor', 'pipeline', 'ordering'],
      fixtureDir: 'compute-constructor-order',
      sourceFile: 'ComputeConstructorOrder.hpp',
      description: 'Protects the ordering contract for compute-class constructor bodies. User-authored constructor code should see the fully generated compute descriptor and still run before the compute pipeline object is created.',
      validates: [
        'Compute constructor bodies run after the compiler-generated compute stage descriptor is assigned.',
        'User-authored descriptor overrides appear before `createComputePipeline(...)`.',
        'The generated compute path still succeeds for a constructor that overrides the pipeline label.'
      ],
      watchouts: [
        'If this ordering regresses, user compute-pipeline edits can be silently overwritten by later generated assignments.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Compute constructor ordering fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'this->constructorMarker = 19u', 'Compute constructor body should remain present in generated code.');
        await expectSnippetsInOrder(
          t,
          'generate_result.hpp',
          [
            'this->pipelineDescriptor.compute = computeDesp',
            'this->constructorMarker = 19u',
            'this->pipeline = this->mDevice->createComputePipeline(this->pipelineDescriptor)'
          ],
          'Compute constructor body should run after descriptor setup and before compute pipeline creation.'
        );
      }
    }),
    createFixtureCase({
      id: 'bindgroup-sampled-texture-types',
      title: 'Regression: sampled texture bind-group sample types follow DSL element types',
      group: 'regressions',
      labels: ['regression', 'bindgroup', 'texture', 'sample-type'],
      fixtureDir: 'bindgroup-sampled-texture-types',
      sourceFile: 'SampledTextureTypes.hpp',
      description: 'Covers the fragile bind-group path where sampled textures used to be emitted as `TextureSampleType::Float` unconditionally. The fixture mixes float, uint, sint, and depth sampled textures so we lock in the type-driven mapping.',
      validates: [
        'Sampled float textures still emit `TextureSampleType::Float`.',
        'Integer sampled textures emit `TextureSampleType::Uint` and `TextureSampleType::Sint` instead of silently falling back to float.',
        'Depth texture wrappers emit `TextureSampleType::Depth` while preserving the correct texture view dimension.'
      ],
      watchouts: [
        'This change touches a historically brittle area of bind-group generation, so the assertions intentionally target the exact generated layout entries.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Sampled texture sample-type fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].texture.sampleType = GVM::RHI::TextureSampleType::Float', 'Float sampled textures should remain float sample types.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[1].texture.sampleType = GVM::RHI::TextureSampleType::Uint', 'Unsigned integer sampled textures should emit Uint sample types.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[2].texture.sampleType = GVM::RHI::TextureSampleType::Sint', 'Signed integer sampled texture arrays should emit Sint sample types.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[2].texture.viewDimension = GVM::RHI::TextureViewDimension::e2DArray', 'Sampled texture arrays should preserve their array view dimension.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[3].texture.sampleType = GVM::RHI::TextureSampleType::Depth', 'Depth texture wrappers should emit Depth sample types.');
        await t.expectFileContains('generate_result.hpp', 'layoutEntry[0].visibility = GVM::RHI::ShaderStage::Vertex | GVM::RHI::ShaderStage::Fragment | GVM::RHI::ShaderStage::Compute', 'Unused bind groups should fall back to the non-tessellation all-stage visibility expression.');
      }
    }),
    createFixtureCase({
      id: 'render-set-basic',
      title: 'Regression: RenderSet component wiring stays explicit and stable',
      group: 'regressions',
      labels: ['regression', 'render-set', 'components', 'validation'],
      fixtureDir: 'render-set-basic',
      sourceFile: 'RenderSetBasic.hpp',
      description: 'Covers the RenderSet code path with one texture component plus explicit vertex/index buffer annotations so we keep a positive signal on component classification and handle assignment.',
      validates: [
        'RenderSet generation still succeeds for the supported `BufferComponent` and `TextureComponent` DSL surface.',
        'Vertex and index component names continue to come from the explicitly annotated fields.',
        'Generated component handle assignment stays aligned with the inferred component kinds.'
      ],
      watchouts: [
        'The RenderSet path has accumulated historical hard-coded assumptions, so this case protects the supported path while diagnostics are tightened.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'RenderSet fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'createInfo.vertexComponentName = "vertices"', 'Vertex component name should come from the [[RenderSetVertexBuffer]] field.');
        await t.expectFileContains('generate_result.hpp', 'createInfo.indexComponentName = "indices"', 'Index component name should come from the [[RenderSetIndexBuffer]] field.');
        await t.expectFileContains(
          'generate_result.hpp',
          'GVM::Core::RenderComponentCreateInfo{.type = GVM::Core::RenderComponentType::BufferComponent, .dataElementStorageSize = sizeof(float3), .maxResourceCount = 1, .componentName = "vertices"}',
          'Generated designated initializers should follow the RenderComponentCreateInfo declaration order.'
        );
        await t.expectFileNotContains(
          'generate_result.hpp',
          'GVM::Core::RenderComponentCreateInfo{.componentName = "vertices"',
          'Generated RenderComponentCreateInfo initializers should not begin with the last-declared field.'
        );
        await t.expectFileContains('generate_result.hpp', 'RenderComponentType::BufferComponent', 'Buffer components should still be emitted as buffer component create infos.');
        await t.expectFileContains('generate_result.hpp', 'RenderComponentType::TextureComponent', 'Texture components should still be emitted as texture component create infos.');
        await t.expectFileContains('generate_result.hpp', '.maxResourceCount = 4', 'Texture component host create info should preserve the declared MaxResourceCount instead of silently collapsing to the per-entity slot stride.');
        await t.expectFileContains('generate_result.hpp', 'this->vertices = getBufferComponentByName("vertices")', 'Annotated vertex buffer fields should still bind as buffer components.');
        await t.expectFileContains('generate_result.hpp', 'this->albedo = getTextureComponentByName("albedo")', 'Texture components should still bind through the texture-component lookup path.');
      }
    }),
    createFixtureCase({
      id: 'render-entity-builtin-multiple-render-sets',
      title: 'Diagnostic: RenderEntity builtins require exactly one RenderSet binding',
      group: 'diagnostics',
      labels: ['diagnostic', 'render-set', 'render-entity', 'builtin', 'validation'],
      fixtureDir: 'render-entity-builtin-multiple-render-sets',
      sourceFile: 'RenderEntityBuiltinMultipleRenderSets.hpp',
      description: 'Confirms RenderEntityID/RenderEntityInstanceID builtins fail when a render class binds more than one RenderSet because InstanceID cannot be decoded unambiguously.',
      validates: [
        'The diagnostic is emitted before HLSL/MSL codegen picks an arbitrary RenderSet.',
        'The message explains the exactly-one-RenderSet requirement.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'RenderEntity builtins require exactly one UGL::RenderSet<T> binding', 'Diagnostic output should explain the unique RenderSet requirement.');
        await t.expectStepOutputContains('uglc', "InstanceID must be decoded through that RenderSet's RenderEntityCMDParams", 'Diagnostic output should explain why multiple RenderSets are ambiguous.');
      }
    }),
    createFixtureCase({
      id: 'render-set-large-texture-pool',
      title: 'Regression: RenderSet bindless texture pools keep fixed per-entity slot stride',
      group: 'regressions',
      labels: ['regression', 'render-set', 'texture', 'resource-pool', 'abi', 'hlsl', 'msl'],
      fixtureDir: 'render-set-large-texture-pool',
      sourceFile: 'RenderSetLargeTexturePool.hpp',
      description: 'Confirms `TextureComponent<T, MaxResourceCount>` keeps treating `MaxResourceCount` as global descriptor-pool capacity while shader-side entity lookups still use the fixed 8-slot RenderSet ABI stride.',
      validates: [
        'Large texture pools such as 256 descriptors generate successfully.',
        'Host-side descriptor-array capacity still follows `MaxResourceCount` exactly while Vulkan HLSL lowers the pool as a bindless Texture2D array.',
        'Texture reads use the fixed 8-slot component-list stride while both shader backends keep the shared safety helper path.'
      ],
      watchouts: [
        'This is the semantic split downstream integrations depend on: one component can own many textures globally while each entity still exposes eight material texture slots.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Large RenderSet texture-pool fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', '.maxResourceCount = 256', 'Host create info should preserve the declared large texture-pool capacity.');
        await t.expectFileContains('msl/RenderSetLargeTexturePoolPass__vertex.msl', 'device UGLSampleHalfTextureArrayWraper* albedo [[id(2)]];', 'MSL should bind the large RenderSet texture pool as a bindless wrapper array.');
        await t.expectFileContains('msl/RenderSetLargeTexturePoolPass__vertex.msl', '((renderEntityID * 8u) + min(renderEntityInstanceID, 7u))', 'MSL should keep the fixed 8-slot per-entity stride.');
        await t.expectFileContains('msl/RenderSetLargeTexturePoolPass__vertex.msl', '? __ugl_desc_idx : 256u)].texture;', 'MSL large-pool texture getters should keep the fallback sentinel slot at pool capacity.');
        await t.expectFileContains('spv/RenderSetLargeTexturePoolPass__vertex.spvasm', 'OpCapability RuntimeDescriptorArray', 'SPIR-V should enable RuntimeDescriptorArray for large RenderSet texture pools.');
        await t.expectFileContains('spv/RenderSetLargeTexturePoolPass__vertex.spvasm', 'OpCapability SampledImageArrayNonUniformIndexing', 'SPIR-V should enable non-uniform indexing for entity-indexed RenderSet texture pools.');
        await t.expectFileContains('spv/RenderSetLargeTexturePoolPass__vertex.spvasm', 'Binding 2', 'SPIR-V should bind the texture descriptor array at binding 2.');
        await t.expectFileContains('spv/RenderSetLargeTexturePoolPass__vertex.spvasm', 'Binding 3', 'Resources declared after the texture descriptor array should continue to binding 3.');
        await t.expectFileNotContains('msl/RenderSetLargeTexturePoolPass__vertex.msl', 'texture2d_array', 'Large RenderSet texture pools should not lower to Texture2DArray.');
      }
    }),
    createFixtureCase({
      id: 'render-set-buffer-clamp-regression',
      title: 'Regression: RenderSet buffer helpers clamp against RenderSetAccessBoundData',
      group: 'regressions',
      labels: ['regression', 'render-set', 'buffer', 'hlsl', 'msl', 'clamp', 'dxc'],
      fixtureDir: 'render-set-buffer-clamp-regression',
      sourceFile: 'RenderSetBufferClampRegression.hpp',
      description: 'Exercises the hardened HLSL and MSL RenderSet buffer-component helpers with a complex struct payload plus generic, vertex, and index component reads so both shader backends lock down the current RenderSetAccessBoundData-based anti-OOB behavior.',
      validates: [
        '`getRaw(index)` and `get(entity, subIndex)` clamp against per-component `RenderSetAccessBoundData` instead of descriptor `GetDimensions()` queries.',
        '`checkValid(entity)` and `get(entity, subIndex)` derive their entity and base safety from the component-list entry plus the published component bounds.',
        'Large `subIndex` inputs clamp against the remaining physical tail of the actual data buffer.',
        'Complex struct element types still keep concrete typed helper signatures in both Vulkan HLSL and Metal MSL.'
      ],
      watchouts: [
        'This is the crash-containment line for the macOS Vulkan/MoltenVK investigation: if these helpers regress back to raw indexing or hidden `GetDimensions()` logic drifts from the published bound-data ABI, the old GPU hang class can quietly come back.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile the generated RenderSet clamp regression header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'RenderSet clamp regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact computeShaderArtifact', 'The compute shader artifact bundle should still be emitted for the RenderSet clamp regression fixture.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t computeShaderArtifact_SpirvWords[] = {', 'Compiled SPIR-V should still be embedded for the RenderSet clamp regression fixture.');
        await t.expectFileContains('generate_result.hpp', '0x07230203', 'The embedded SPIR-V blob should retain the SPIR-V magic number.');
        await t.expectFileContains('msl/RenderSetBufferClampRegressionPass.msl', 'renderSet->payloads[min(hugeSubIndex, (max(((const device uint*)&(renderSet->AccessBounds[1u]))[1], 1u) - 1u))]', 'getRaw should clamp against the published AccessBounds resource count.');
        await t.expectFileContains('msl/RenderSetBufferClampRegressionPass.msl', '(__ugl_raw_base != 4294967295u)', 'Component validity and base guards should reject the invalid sentinel index.');
        await t.expectFileContains('msl/RenderSetBufferClampRegressionPass.msl', 'renderSet->payloads[(__ugl_safe_base + min(hugeSubIndex,', 'get(entity, subIndex) should clamp subIndex against the remaining physical tail.');
        await t.expectFileContains('msl/RenderSetBufferClampRegressionPass.msl', 'renderSet->vertices[(__ugl_safe_base__2 + min(__ugl_sub_idx,', 'Vertex component reads should also clamp against AccessBounds.');
        await t.expectFileContains('spv/RenderSetBufferClampRegressionPass.spvasm', 'OpULessThan', 'SPIR-V should emit unsigned bounds comparisons against AccessBounds.');
        await t.expectFileContains('spv/RenderSetBufferClampRegressionPass.spvasm', 'OpSelect', 'SPIR-V should clamp indices via OpSelect guards against AccessBounds.');
        await t.expectFileContains('spv/RenderSetBufferClampRegressionPass.spvasm', '4294967295', 'SPIR-V should check the invalid sentinel index 0xFFFFFFFF.');
        await t.expectFileNotContains('generate_result.hpp', '.GetDimensions(', 'Clamp helpers should no longer issue descriptor GetDimensions queries.');
      }
    }),
    createFixtureCase({
      id: 'render-set-helper-parameter-regression',
      title: 'Regression: HLSL RenderSet helper parameters rebind to global resources',
      group: 'regressions',
      labels: ['regression', 'render-set', 'helper-parameters', 'hlsl', 'msl', 'host-compile'],
      fixtureDir: 'render-set-helper-parameter-regression',
      sourceFile: 'RenderSetHelperParameterRegression.hpp',
      description: 'Covers namespace helpers that take RenderSet<T> [[IN]] parameters, forward them through nested helper calls, access RenderSet shader data packs, and coexist with host create methods that only bind RenderSet handles.',
      validates: [
        'HLSL emits global-resource helper variants and omits RenderSet parameters from generated helper signatures.',
        'Nested helper forwarding maps the forwarded RenderSet parameter back to the same global RenderSet alias.',
        'MSL keeps the real const RenderSet data-pack pointer parameter model.',
        'CPP host deletion is driven by RenderSet shader data-pack access, not by RenderSet parameters alone.'
      ],
      watchouts: [
        'RenderSet texture pools cannot use the BindGroup-style local handle struct route on Vulkan HLSL because DXC emits invalid SPIR-V when a struct stores opaque Texture2D descriptor arrays.',
        'HLSL intentionally supports only direct RenderSet variables, shader-class RenderSet fields, and already-mapped RenderSet helper parameters as arguments.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile generated RenderSet helper-parameter header',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        },
        {
          id: 'host-compile-call-deleted-renderset-helper',
          title: 'Reject host calls to deleted RenderSet helper declarations',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { eastl::intrusive_ptr<RenderSetHelperParameterRegressionSet> rs; auto value = RenderSetHelperParameterRegressionHelpers::loadPayload(rs, 0u); return (int)value.tag; }\n',
          expectedExitCode: 1
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'RenderSet helper-parameter regression fixture should generate successfully.');
        await t.expectFileContains('msl/RenderSetHelperParameterRegressionPass__vertex.msl', 'RenderSetHelperParameterRegressionHelpers__loadPayload__R_renderSet', 'UGLIR should specialize the payload helper for the bound RenderSet.');
        await t.expectFileContains('msl/RenderSetHelperParameterRegressionPass__vertex.msl', 'RenderSetHelperParameterRegressionHelpers__forwardPayload__R_renderSet', 'UGLIR should specialize nested RenderSet forwarding.');
        await t.expectFileContains('msl/RenderSetHelperParameterRegressionPass__vertex.msl', 'RenderSetHelperParameterRegressionHelpers__loadIndexCount__R_renderSet', 'UGLIR should specialize the DrawInfo RenderSet helper.');
        await t.expectFileContains('msl/RenderSetHelperParameterRegressionPass__vertex.msl', 'RenderSetHelperParameterRegressionHelpers__loadAlbedo__R_renderSet', 'UGLIR should specialize the texture RenderSet helper.');
        await t.expectFileContains('msl/RenderSetHelperParameterRegressionPass__vertex.msl', 'return renderSet_DrawInfo[min(entity,', 'Rebound DrawInfo helper should read clamped RenderEntity metadata.');
        await t.expectFileContains('msl/RenderSetHelperParameterRegressionPass__vertex.msl', 'texture2d<half> albedoTexture = renderSet_albedo[', 'Rebound texture helper should resolve through the RenderSet texture pool.');
        await t.expectFileContains('spv/RenderSetHelperParameterRegressionPass__vertex.spvasm', 'OpCapability SampledImageArrayNonUniformIndexing', 'SPIR-V should emit non-uniform descriptor indexing for RenderSet texture helper.');
        await t.expectFileContains('generate_result.hpp', 'Host declaration is deleted because the original DSL body depends on shader-only operations.', 'Host C++ should delete helpers only when their bodies perform shader-only data access.');
        await t.expectFileContains('generate_result.hpp', 'loadPayload(eastl::intrusive_ptr<RenderSetHelperParameterRegressionSet> rs, uint entity) = delete;', 'Host C++ should not emit the original RenderSet payload helper body.');
        await t.expectFileContains('generate_result.hpp', 'loadIndexCount(eastl::intrusive_ptr<RenderSetHelperParameterRegressionSet> rs, uint entity) = delete;', 'Host C++ should not emit RenderSetDataPack entity helper bodies that the host RenderSet object does not implement.');
        await t.expectFileContains('generate_result.hpp', 'loadAlbedo(eastl::intrusive_ptr<RenderSetHelperParameterRegressionSet> rs, uint entity, uint slot) = delete;', 'Host C++ should not emit the original RenderSet texture helper body.');
        await t.expectFileNotContains('generate_result.hpp', 'public: void create(eastl::intrusive_ptr<RenderSetHelperParameterRegressionSet> renderSet [[Slot0]]) = delete;', 'Host create methods that only bind RenderSet handles should stay callable.');
        await t.expectStepOutputContains('host-compile-call-deleted-renderset-helper', 'deleted function', 'Host-side misuse should fail at compile time when a RenderSet helper is called.');
        await t.expectFileNotContains('generate_result.hpp', 'return rs->payloads->get(entity, 0u);', 'Host C++ should not leak shader-side RenderSet component get() calls.');
      }
    }),
    createFixtureCase({
      id: 'rwtexture2darray-write-lowering',
      title: 'Regression: RWTexture2DArray write lowering keeps value, coordinate, and layer order stable',
      group: 'regressions',
      labels: ['regression', 'texture', 'array', 'write', 'storage', 'msl', 'hlsl'],
      fixtureDir: 'rwtexture2darray-write-lowering',
      sourceFile: 'RWTexture2DArrayWriteLowering.hpp',
      description: 'Covers writable texture-array member calls so HLSL keeps the `uint3(coord, layer)` store form and Metal emits the native `write(value, coord, layer)` call.',
      validates: [
        'HLSL array write lowering still combines the 2D coordinate and layer into a uint3 storage index.',
        'MSL array write lowering emits Metal texture-array writes as value, coordinate, then layer.',
        'The old Metal argument order that treated the layer as the written value is rejected.'
      ],
      watchouts: [
        'This protects the Metal bug class that corrupted hierarchical-Z (HZB) array layers by lowering `write(coord, layer, value)` as `write(layer, coord, value)`.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'RWTexture2DArray write fixture should generate successfully.');
        await t.expectFileContains('msl/RWTexture2DArrayWritePass.msl', 'bindGroup->targetArray.write(half(0.75), uint2(3u, 5u), 2u);', 'MSL RWTexture2DArray write lowering should emit value, coordinate, then layer.');
        await t.expectFileContains('msl/RWTexture2DArrayWritePass.msl', 'bindGroup->targetArray.write(half(0.25), threadID.xy, threadID.z);', 'MSL RWTexture2DArray dynamic write should emit value, coordinate, then layer.');
        await t.expectFileNotContains('msl/RWTexture2DArrayWritePass.msl', 'bindGroup->targetArray.write(2u, uint2(3u, 5u),', 'MSL RWTexture2DArray write lowering should not emit the old layer, coordinate, value order.');
        await t.expectFileContains('spv/RWTexture2DArrayWritePass.spvasm', 'OpImageWrite', 'SPIR-V RWTexture2DArray write lowering should emit OpImageWrite.');
      }
    }),
    createFixtureCase({
      id: 'host-resource-record-filter',
      title: 'Regression: host-only resource records stay out of shader backends',
      group: 'regressions',
      labels: ['regression', 'host', 'shader', 'filtering', 'hlsl', 'msl'],
      fixtureDir: 'host-resource-record-filter',
      sourceFile: 'HostResourceRecordFilter.hpp',
      description: 'Covers a host helper struct that owns `UGL::Buffer`, `UGL::Texture`, `UGL::TextureView`, and `eastl::array<TextureView, N>` state alongside a valid compute shader, so shader codegen keeps host-only resource records out of emitted HLSL/MSL while preserving them in generated host code.',
      validates: [
        'UGLC still succeeds when a translation unit mixes host-only resource helper records with shader entry classes.',
        'Host-only structs that own `UGL::Buffer`, `UGL::TextureView`, and texture-view arrays no longer leak into HLSL/MSL source emission.',
        'The generated host header still preserves the helper record and its `UGL::Device` create method.'
      ],
      watchouts: [
        'This protects the regression where broadening `checkCXXRecord()` accidentally let host helpers poison shader compilation with `TextureView` and other CPU-side handles.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Host resource filtering fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'HostOnlyBufferPack', 'Generated host output should still preserve the host-only helper record.');
        await t.expectFileContains('generate_result.hpp', 'create(GVM::Core::DeviceProxy device)', 'Generated host output should keep the host helper create method in the rewritten host ABI form.');
        await t.expectFileContains('generate_result.hpp', 'GVM::RHI::TextureView textureView;', 'Generated host output should keep the single host texture view field.');
        await t.expectFileContains('generate_result.hpp', 'eastl::array<GVM::RHI::TextureView, 2> textureViews;', 'Generated host output should keep the host texture view array field.');
        await t.expectFileContains('generate_result.hpp', 'const UGLC::Generated::ShaderArtifact computeShaderArtifact', 'Shader generation should still complete for the valid compute class in the same translation unit.');
        await t.expectFileNotContains('generate_result.hpp', 'TextureView<TextureFormat::RGBA8Unorm', 'Shader backend sources should not contain raw DSL TextureView declarations.');
      }
    }),
    createFixtureCase({
      id: 'host-only-record-in-unused-namespace',
      title: 'Regression: unused namespace host-only records do not poison shader artifacts',
      group: 'regressions',
      labels: ['regression', 'host', 'namespace', 'reachability', 'hlsl', 'msl'],
      fixtureDir: 'host-only-record-in-unused-namespace',
      sourceFile: 'HostOnlyRecordInUnusedNamespace.hpp',
      description: 'Covers an unused namespace that owns host-only `TextureView` fields and arrays while a separate compute pass remains valid, matching WVM-style shader library pollution.',
      validates: [
        'The generated host header may keep the host-only namespace record.',
        'HLSL/MSL shader sources do not emit unused host-only namespace records.',
        'Backend shader generation succeeds without requiring the user to delete unrelated host-only DSL declarations.'
      ],
      watchouts: [
        'This guards the artifact-boundary bug where namespace traversal treated a namespace as a package and emitted unrelated host-only declarations into shader source.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Unused namespace host-only fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'HostOnlyRecordInUnusedNamespaceHelpers', 'Generated host output should still preserve the namespace that owns the host-only record.');
        await t.expectFileContains('generate_result.hpp', 'eastl::array<GVM::RHI::TextureView, 2> textureViews;', 'Generated host output should keep the host-only texture-view array.');
        const mslSource = await t.readArtifact('msl/HostOnlyRecordInUnusedNamespacePass.msl');
        const spvSource = await t.readArtifact('spv/HostOnlyRecordInUnusedNamespacePass.spvasm');
        t.recordCheck('MSL shader source should be extractable for host-only namespace checks.', mslSource.length > 0, 'Extracted MSL shader source.');
        t.recordCheck('MSL should not emit unused host-only namespace records.', !mslSource.includes('UnusedHostOnlyRecord') && !mslSource.includes('TextureView'), 'Unexpected host-only namespace record in MSL source.');
        t.recordCheck('SPIR-V should not emit unused host-only namespace records.', !spvSource.includes('UnusedHostOnlyRecord') && !spvSource.includes('TextureView'), 'Unexpected host-only namespace record in SPIR-V.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-uniform-abi-guard',
      title: 'Regression: host headers no longer emit fake uniform-buffer ABI guards',
      group: 'regressions',
      labels: ['regression', 'bindgroup', 'uniform-buffer', 'abi'],
      fixtureDir: 'bindgroup-uniform-abi-guard',
      sourceFile: 'UniformAbiGuard.hpp',
      description: 'Locks in the new policy: layout mismatches are diagnosed during shader backend generation, so generated host headers no longer inject incomplete `static_assert` guesses for uniform buffers or storage buffers.',
      validates: [
        'Generated host headers no longer emit the old uniform-buffer size-based `static_assert`.',
        'Storage buffers and scalar element types also remain free of the earlier pseudo-ABI assertions.',
        'Valid bind groups still generate successfully without any fallback ABI guesswork in host code.'
      ],
      watchouts: [
        'A future regression here would reintroduce host-side checks that still cannot prove backend layout compatibility member-by-member.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Uniform ABI guard fixture should generate successfully.');
        await t.expectFileNotContains('generate_result.hpp', 'UniformBuffer element type UniformAbiGuardParams', 'Host code should no longer emit the old uniform-buffer size-based ABI guard.');
        await t.expectFileNotContains('generate_result.hpp', 'static_assert(sizeof(UniformAbiGuardParams)', 'Generated host headers should not contain the removed uniform-buffer size assertion.');
        await t.expectFileNotContains('generate_result.hpp', 'alignof(', 'Generated ABI guards should no longer claim safety through the earlier alignof-based expression.');
        await t.expectFileNotContains('generate_result.hpp', 'static_assert(sizeof(unsigned int)', 'Scalar storage-buffer element types should not emit the earlier pseudo-safety assertion.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-helper-parameter-uniform',
      title: 'Regression: BindGroup helper parameters keep a stable HLSL uniform wrapper type',
      group: 'regressions',
      labels: ['regression', 'bindgroup', 'helpers', 'uniform-buffer', 'hlsl'],
      fixtureDir: 'bindgroup-helper-parameter-uniform',
      sourceFile: 'BindGroupHelperParameterUniform.hpp',
      description: 'Covers helper functions that take a bind group with a `UniformBuffer<T>` field so the HLSL path can reuse one canonical wrapper type name across global resource declarations, helper signatures, and nested helper forwarding.',
      validates: [
        'Generated HLSL declares a stable canonical wrapper type for the bind-group uniform field.',
        'Helper signatures reference one generated bind-group handle type that owns that wrapper field.',
        'Nested helper calls forward the same bind-group handle consistently.'
      ],
      watchouts: [
        'If this regresses, uniform-buffer helpers can still parse as DSL but fail later because signatures, declarations, and `.value` access no longer agree on one wrapper type.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Uniform bind-group helper-parameter fixture should generate successfully.');
        await t.expectFileContains('msl/BindGroupHelperParameterUniformPass.msl', 'struct BindGroupHelperParameterUniformTypes__Params', 'MSL should emit the uniform struct definition.');
        await t.expectFileContains('msl/BindGroupHelperParameterUniformPass.msl', 'BindGroupHelperParameterUniformTypes__ExtractPackedZ', 'MSL should emit the namespace helper taking the uniform struct.');
        await t.expectFileContains('msl/BindGroupHelperParameterUniformPass.msl', 'BindGroupHelperParameterUniformHelpers__LoadPackedX', 'MSL should specialize and emit LoadPackedX.');
        await t.expectFileContains('msl/BindGroupHelperParameterUniformPass.msl', 'BindGroupHelperParameterUniformTopLevel', 'MSL should specialize and emit the top-level uniform helper.');
        await t.expectFileContains('spv/BindGroupHelperParameterUniformPass.spvasm', 'Uniform', 'SPIR-V should bind the uniform buffer in Uniform storage class.');
        await t.expectFileContains('spv/BindGroupHelperParameterUniformPass.spvasm', 'StorageBuffer', 'SPIR-V should bind the output storage buffer.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-helper-parameter-member',
      title: 'Diagnostic: compute shader class rejects BindGroup member helpers',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'helpers', 'member-functions', 'shader-class', 'validation'],
      fixtureDir: 'bindgroup-helper-parameter-member',
      sourceFile: 'BindGroupHelperParameterMember.hpp',
      description: 'Confirms BindGroup helper logic must live outside IComputeClass instead of as an ordinary member method.',
      validates: [
        'IComputeClass allows constructor and compute only.',
        'Namespace helper coverage remains separate from shader-class member helper rejection.'
      ],
      watchouts: [
        'This fixture intentionally preserves the old unsupported shape so the compiler keeps rejecting it clearly.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject BindGroup member helper methods on ComputeClass.');
        await t.expectStepOutputContains('uglc', 'BindGroupHelperParameterMember.hpp', 'Diagnostic output should identify the invalid BindGroup member helper source.');
      }
    }),
    createFixtureCase({
      id: 'bindgroup-helper-parameter-member-uniform',
      title: 'Diagnostic: compute shader class rejects uniform BindGroup member helpers',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'helpers', 'member-functions', 'uniform-buffer', 'shader-class', 'validation'],
      fixtureDir: 'bindgroup-helper-parameter-member-uniform',
      sourceFile: 'BindGroupHelperParameterMemberUniform.hpp',
      description: 'Confirms uniform BindGroup helper logic must not be declared as an ordinary IComputeClass member method.',
      validates: [
        'IComputeClass allows constructor and compute only.',
        'The diagnostic trips before HLSL/MSL helper ABI generation.'
      ],
      watchouts: [
        'This fixture intentionally preserves the old unsupported shape so the compiler keeps rejecting it clearly.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject uniform BindGroup member helper methods on ComputeClass.');
        await t.expectStepOutputContains('uglc', 'BindGroupHelperParameterMemberUniform.hpp', 'Diagnostic output should identify the invalid uniform BindGroup member helper source.');
      }
    }),
    createFixtureCase({
      id: 'framebuffer-depth-last-success',
      title: 'Regression: depth-last framebuffer stays valid',
      group: 'regressions',
      labels: ['regression', 'render', 'depth', 'framebuffer'],
      fixtureDir: 'framebuffer-depth-last-success',
      sourceFile: 'DepthLastSuccess.hpp',
      description: 'Verifies the now-explicit framebuffer contract in its valid form: a depth attachment is allowed, but only when it is the last field.',
      validates: [
        'Valid depth-last framebuffers still generate successfully.',
        'Generated pipeline depth state keeps the requested depth format.',
        'Explicit depth write patterns lower only to shader depth-output semantics.'
      ],
      watchouts: [
        'This protects the positive path while the negative diagnostic path is enforced separately.',
        'Depth compare now requires an explicit setDepthCompareFunction(...) call and must not be inferred from the pattern.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Depth-last fixture should generate a render header.');
        await t.expectFileContains('generate_result.hpp', 'fragmentState.targets.resize(1)', 'Depth attachment should not inflate the color target count.');
        await t.expectFileContains('generate_result.hpp', 'depthStencilState = {.format = GVM::RHI::TextureFormat::Depth32Float', 'Depth pipeline state should preserve the declared depth format.');
        await t.expectFileContains('spv/DepthLastLessPass__fragment.spvasm', 'DepthLess', 'Less depth write pattern should emit SPIR-V DepthLess execution mode.');
        await t.expectFileContains('spv/DepthLastGreaterPass__fragment.spvasm', 'DepthGreater', 'Greater depth write pattern should emit SPIR-V DepthGreater execution mode.');
        await t.expectFileContains('msl/DepthLastLessPass__fragment.msl', 'float depth [[depth(less)]];', 'Less depth write pattern should lower to the MSL depth(less) attribute.');
        await t.expectFileContains('msl/DepthLastGreaterPass__fragment.msl', 'float depth [[depth(greater)]];', 'Greater depth write pattern should lower to the MSL depth(greater) attribute.');
        await t.expectFileNotContains('generate_result.hpp', '.depthCompare =', 'Depth write patterns must not generate implicit pipeline compare state.');
      }
    }),
    createFixtureCase({
      id: 'msl-namespace-regression',
      title: 'Regression: shader reference visitor keeps nested namespaces and template helpers',
      group: 'regressions',
      labels: ['regression', 'msl', 'namespace', 'shader-reference'],
      fixtureDir: 'msl-namespace-regression',
      sourceFile: 'NamespacedShader.hpp',
      description: 'Exercises nested namespace references and a templated helper used from shader code so we keep coverage on the ShaderReferenceVisitor fixes.',
      validates: [
        'Nested helper namespaces referenced by shader code are retained in generated shader text.',
        'Template helper references remain available after reference solving.',
        'Generated MSL does not fall back to the earlier broken namespace shorthand.'
      ],
      watchouts: [
        'If this breaks, generated shaders can miss helper symbols even though the DSL parses correctly.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Namespaced shader fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'namespace RefHelpers', 'Generated host header should keep the outer helper namespace.');
        await t.expectFileContains('generate_result.hpp', 'namespace Inner', 'Generated host header should keep the nested helper namespace.');
        await t.expectFileContains('msl/NamespacedPass__fragment.msl', 'struct RefHelpers__Inner__LocalPayload', 'MSL should preserve the nested namespace record identity.');
        await t.expectFileContains('msl/NamespacedPass__fragment.msl', 'RefHelpers__Inner__EncodeColor', 'MSL should emit the nested namespace helper.');
        await t.expectFileContains('msl/NamespacedPass__fragment.msl', 'RefHelpers__Inner__identityValue__TRefHelpers_Inner_LocalPayload', 'MSL should specialize and emit the template helper.');
        await t.expectArtifactExists('spv/NamespacedPass__fragment.spvasm', 'Fragment stage should emit validated SPIR-V.');
        await t.expectFileNotContains('generate_result.hpp', 'namespace RefHelpers::NamespacedPass', 'Generated shader text should not use the broken namespace shorthand that mixed class scope into namespace syntax.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-namespace-const-regression',
      title: 'Regression: HLSL keeps namespace-scope constant references qualified',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'namespace', 'constants'],
      fixtureDir: 'hlsl-namespace-const-regression',
      sourceFile: 'NamespaceConstRegression.hpp',
      description: 'Covers the HLSL name-lookup edge case where shader code references a namespace-scope constant without an explicit qualifier from inside the same namespace.',
      validates: [
        'Namespace-scope constant references remain valid after HLSL namespace preservation was enabled.',
        'Generated shader text uses the canonical qualified name when lowering namespace-owned constant references for HLSL.'
      ],
      watchouts: [
        'If this regresses, DXC fails with an undeclared identifier even though the DSL is valid C++ and the constant exists in the same namespace.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Namespace constant regression fixture should generate successfully.');
        await t.expectArtifactExists('msl/NamespaceConstPassNs_NamespaceConstPass__vertex.msl', 'Namespace constant vertex stage should emit valid MSL.');
        await t.expectArtifactExists('spv/NamespaceConstPassNs_NamespaceConstPass__vertex.spvasm', 'Namespace constant vertex stage should emit validated SPIR-V.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-global-const-array-static-regression',
      title: 'Regression: Vulkan HLSL keeps namespace const arrays in static storage',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'vulkan', 'namespace', 'constants', 'arrays', 'spirv'],
      fixtureDir: 'hlsl-global-const-array-static-regression',
      sourceFile: 'GlobalConstArrayStaticRegression.hpp',
      description: 'Covers the Vulkan/SPIR-V lowering bug where a namespace-scope `const` aggregate array used from shader code could lose internal-linkage semantics in generated HLSL, causing DXC to synthesize a hidden `$Globals` descriptor binding that the host pipeline layout never declared.',
      validates: [
        'Generated HLSL emits namespace-scope immutable aggregate arrays as `static const` instead of plain `const`.',
        'Shader code can keep indexing those tables directly from vertex entry code without introducing extra bind-group declarations in source emission.'
      ],
      watchouts: [
        'If this regresses, Vulkan validation reports that the entry point requires an unexpected binding even though the DSL only declares the visible bind groups.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Global const-array regression fixture should generate successfully.');
        await t.expectFileContains('msl/GlobalConstArrayStaticRegressionNs_GlobalConstArrayStaticPass__vertex.msl', 'TableEntry', 'MSL should preserve the global const-array element type.');
        await t.expectFileContains('spv/GlobalConstArrayStaticRegressionNs_GlobalConstArrayStaticPass__vertex.spvasm', 'OpConstantComposite', 'SPIR-V should emit the constant table array cleanly.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-workgroup-size-namespace-const-regression',
      title: 'Regression: HLSL numthreads folds namespace workgroup constants to literals',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'compute', 'namespace', 'workgroup-size'],
      fixtureDir: 'hlsl-workgroup-size-namespace-const-regression',
      sourceFile: 'WorkgroupSizeNamespaceConstRegression.hpp',
      description: 'Covers compute classes whose [[LocalWorkGroupSize(...)]] attribute references a namespace-scope constant so HLSL [numthreads(...)] emission lowers that constant to a legal integer literal instead of leaving a non-constant symbolic reference behind.',
      validates: [
        'HLSL numthreads emission folds namespace constants from LocalWorkGroupSize attributes into integer literals.',
        'Explicitly qualified namespace constants remain legal after lowering to DXC/SPIR-V.'
      ],
      watchouts: [
        'If this regresses, DXC reports that numthreads requires an integer constant or that the synthesized symbolic name is undeclared.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Workgroup-size namespace constant regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'computeDesp.workgroupX = 64', 'Host descriptor should fold namespace constant LocalWorkGroupSize to 64.');
        await t.expectFileContains('spv/WorkgroupSizeNamespaceConstRegression_WorkgroupSizeNamespaceConstPass.spvasm', 'LocalSize 64 1 1', 'SPIR-V should emit LocalSize 64 1 1 from folded namespace constants.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-aggregate-call-arg-regression',
      title: 'Regression: HLSL lowers aggregate call arguments through helper constructors',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'compute', 'aggregate', 'call-arguments'],
      fixtureDir: 'hlsl-aggregate-call-arg-regression',
      sourceFile: 'AggregateCallArgRegression.hpp',
      description: 'Covers compute shaders that pass a braced aggregate directly into a function call so HLSL lowering does not emit an illegal bare `{ ... }` expression.',
      validates: [
        'Aggregate call arguments are lowered into helper-function construction expressions that DXC accepts.',
        'Generated HLSL no longer leaves generalized initializer lists in function-call argument position.'
      ],
      watchouts: [
        'If this regresses, DXC reports `expected expression` on a synthesized call such as `push({ value, 1 })`.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Aggregate call-argument regression fixture should generate successfully.');
        await t.expectArtifactExists('msl/AggregateCallArgRegression_AggregateCallArgPass.msl', 'Aggregate call-argument regression should emit valid MSL.');
        await t.expectArtifactExists('spv/AggregateCallArgRegression_AggregateCallArgPass.spvasm', 'Aggregate call-argument regression should emit validated SPIR-V.');
        await t.expectFileContains('msl/AggregateCallArgRegression_AggregateCallArgPass.msl', 'AggregateCallArgRegression__StackFrame', 'MSL should preserve the aggregate struct type.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-const-conditional-aggregate-regression',
      title: 'Regression: HLSL const aggregate ternary lowers through mutable branch assignment',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'msl', 'conditional', 'aggregate', 'const'],
      fixtureDir: 'hlsl-const-conditional-aggregate-regression',
      sourceFile: 'HLSLConstConditionalAggregateRegression.hpp',
      description: 'Covers helper-local conditional initialization so scalar ternaries stay native while HLSL aggregate ternaries lower to DXC-compatible branch assignment without assigning to a const local.',
      validates: [
        'Scalar conditional initialization remains a direct HLSL ternary.',
        'Struct conditional initialization lowers to a mutable local plus if/else assignment for HLSL/SPIR-V.',
        'MSL keeps the original struct ternary because Metal accepts that form.'
      ],
      watchouts: [
        'Pinned DXC still rejects struct and array conditional operator results, so only scalar/vector/matrix ternaries are emitted directly in HLSL.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Const conditional aggregate regression fixture should generate successfully.');
        await t.expectArtifactExists('spv/HLSLConstConditionalAggregateRegressionPass__vertex.spvasm', 'Const conditional aggregate vertex stage should emit validated SPIR-V.');
        await t.expectFileContains('msl/HLSLConstConditionalAggregateRegressionPass__vertex.msl', 'HLSLConstConditionalAggregateRegressionVertexOutput chosen', 'MSL should emit the chosen aggregate local.');
        await t.expectFileContains('msl/HLSLConstConditionalAggregateRegressionPass__vertex.msl', 'scalarValue', 'MSL should preserve the scalar conditional expression.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-vulkan11-wave-regression',
      title: 'Regression: HLSL/SPIR-V compute wave builtins compile against Vulkan 1.1',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'spirv', 'compute', 'wave', 'vulkan11'],
      fixtureDir: 'hlsl-vulkan11-wave-regression',
      sourceFile: 'HlslVulkan11WaveRegression.hpp',
      description: 'Covers the DXC/SPIR-V path for compute shaders that use WaveGetLaneIndex, WaveGetLaneCount, and WaveReadLaneAt so UGLC keeps targeting a Vulkan environment new enough for subgroup operations.',
      validates: [
        'DXC receives a Vulkan 1.1 SPIR-V target environment for compute shaders that use wave operations.',
        'UGLC can still emit and compile HLSL wave builtins into SPIR-V instead of failing during offline compilation.'
      ],
      watchouts: [
        'If this regresses, DXC reports that Vulkan 1.1 is required for wave intrinsics and asks for -fspv-target-env='
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Vulkan 1.1 wave regression fixture should generate successfully.');
        await t.expectFileContains('spv/HlslVulkan11WavePass.spvasm', 'OpCapability GroupNonUniformShuffle', 'SPIR-V should declare GroupNonUniformShuffle capability for WaveReadLaneAt.');
        await t.expectFileContains('spv/HlslVulkan11WavePass.spvasm', 'SubgroupLocalInvocationId', 'SPIR-V should load SubgroupLocalInvocationId for WaveGetLaneIndex.');
        await t.expectFileContains('spv/HlslVulkan11WavePass.spvasm', 'SubgroupSize', 'SPIR-V should load SubgroupSize for WaveGetLaneCount.');
        await t.expectFileContains('spv/HlslVulkan11WavePass.spvasm', 'OpGroupNonUniformShuffle', 'SPIR-V should emit OpGroupNonUniformShuffle for WaveReadLaneAt.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-renderclass-nested-type-regression',
      title: 'Regression: HLSL preserves nested shader types from render classes',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'render', 'nested-types'],
      fixtureDir: 'hlsl-renderclass-nested-type-regression',
      sourceFile: 'RenderClassNestedTypeRegression.hpp',
      description: 'Covers render-class nested shader structs such as VertexOutput so HLSL can still resolve qualified type names after the render class itself is omitted from shader source emission.',
      validates: [
        'Nested render-class shader structs remain addressable through the original qualified type name.',
        'Generated entry signatures and local declarations stay consistent with the emitted HLSL type scope.'
      ],
      watchouts: [
        'If this regresses, DXC reports `no member named <RenderClass>` in the surrounding namespace for entry return types and local variables.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Render-class nested type regression fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'class ScopedPass', 'Generated host header should emit ScopedPass.');
        await t.expectFileContains('msl/RenderClassNestedType_ScopedPass__vertex.msl', 'VertexOutput', 'MSL vertex stage should emit the nested VertexOutput struct.');
        await t.expectArtifactExists('spv/RenderClassNestedType_ScopedPass__vertex.spvasm', 'Vertex stage should emit validated SPIR-V.');
        await t.expectArtifactExists('spv/RenderClassNestedType_ScopedPass__fragment.spvasm', 'Fragment stage should emit validated SPIR-V.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-groupshared-atomic-regression',
      title: 'Regression: HLSL groupshared atomics do not leak address-space qualifiers into local temporaries',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'compute', 'groupshared', 'atomic'],
      fixtureDir: 'hlsl-groupshared-atomic-regression',
      sourceFile: 'GroupSharedAtomicRegression.hpp',
      description: 'Covers compute shaders that call atomicStore/atomicOr on plain GroupShared<uint> values so HLSL lowering keeps the groupshared storage global while using a plain local scalar for ignored Interlocked output values.',
      validates: [
        'GroupShared atomics still compile through DXC after lowering to HLSL Interlocked operations.',
        'Ignored old-value temporaries are emitted as plain local scalars rather than illegal local groupshared variables.'
      ],
      watchouts: [
        'If this regresses, DXC reports that `groupshared` is not a valid modifier for a local variable on the synthesized atomic helper block.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Groupshared atomic regression fixture should generate successfully.');
        await t.expectFileContains('msl/GroupSharedAtomicRegressionPass.msl', 'threadgroup uint scalarCounter;', 'MSL should emit threadgroup storage for GroupShared scalar variables.');
        await t.expectFileContains('msl/GroupSharedAtomicRegressionPass.msl', '(*(threadgroup atomic_uint*)&(scalarCounter))', 'MSL should address GroupShared atomics via threadgroup atomic_uint views.');
        await t.expectFileContains('spv/GroupSharedAtomicRegressionPass.spvasm', 'Workgroup', 'SPIR-V should emit Workgroup storage class for GroupShared variables.');
        await t.expectFileContains('spv/GroupSharedAtomicRegressionPass.spvasm', 'OpAtomicStore', 'SPIR-V should lower atomicStore to OpAtomicStore.');
        await t.expectFileContains('spv/GroupSharedAtomicRegressionPass.spvasm', 'OpAtomicOr', 'SPIR-V should lower atomicOr to OpAtomicOr.');
        await t.expectFileContains('spv/GroupSharedAtomicRegressionPass.spvasm', 'OpAtomicAnd', 'SPIR-V should lower atomicAnd to OpAtomicAnd.');
      }
    }),
    createFixtureCase({
      id: 'hlsl-structured-buffer-atomic-or-swizzle',
      title: 'Regression: HLSL atomicOr on structured-buffer vector-field swizzles uses HLSL scalar temporaries',
      group: 'regressions',
      labels: ['regression', 'hlsl', 'compute', 'atomic', 'structured-buffer'],
      fixtureDir: 'hlsl-structured-buffer-atomic-or-swizzle',
      sourceFile: 'StructuredBufferAtomicOrSwizzle.hpp',
      description: 'Covers ignored and consumed atomicOr return values on RWStructuredBuffer struct fields, including a uint4 swizzle lvalue that resolves to a DSL-side uint_t.',
      validates: [
        'Ignored atomicOr return-value temporaries are emitted as HLSL uint instead of DSL uint_t.',
        'Consumed atomicOr return values on nearby swizzle lvalues use a valid HLSL scalar type.',
        'InterlockedOr still targets the original structured-buffer field swizzle lvalue.'
      ],
      watchouts: [
        'If this regresses, DXC reports `unknown type name uint_t` for the synthesized atomic temporary.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Structured-buffer atomic swizzle regression fixture should generate successfully.');
        await t.expectFileContains('msl/StructuredBufferAtomicOrSwizzlePass.msl', 'atomicOr(', 'MSL should emit atomicOr on the structured-buffer field.');
        await t.expectFileContains('spv/StructuredBufferAtomicOrSwizzlePass.spvasm', 'OpAtomicOr', 'SPIR-V should emit OpAtomicOr for atomicOr on the uint4 swizzle.');
        await t.expectFileNotContains('generate_result.hpp', 'uint_t __uglc_atomic_ignored', 'Ignored atomicOr result temporary must not use the DSL uint_t alias.');
        await t.expectFileNotContains('generate_result.hpp', 'uint_t __uglc_previous_atomic_result', 'Consumed atomicOr result temporary must not use the DSL uint_t alias.');
      }
    }),
    createFixtureCase({
      id: 'shader-barrier-builtins',
      title: 'Regression: shader memory barrier builtins lower on MSL and HLSL',
      group: 'regressions',
      labels: ['regression', 'compute', 'barrier', 'msl', 'hlsl', 'spirv'],
      fixtureDir: 'shader-barrier-builtins',
      sourceFile: 'ShaderBarrierBuiltins.hpp',
      description: 'Covers the UGL shader memory barrier intrinsics through both generated shader backends so explicit `UGL::` calls do not leak into backend source.',
      validates: [
        'DeviceMemoryBarrierWithGroupSync lowers to a Metal device-memory threadgroup barrier.',
        'The HLSL/SPIR-V path keeps the native HLSL barrier intrinsic spelling for DXC.',
        'The generated backend source does not retain the C++ `UGL::` qualifier.'
      ],
      watchouts: [
        'Without this regression, explicit UGL-qualified barrier calls can survive into MSL as invalid namespace-qualified function calls.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Shader barrier fixture should generate successfully.');
        const mslSource = await t.readArtifact('msl/ShaderBarrierBuiltinsPass.msl');
        const spvSource = await t.readArtifact('spv/ShaderBarrierBuiltinsPass.spvasm');

        t.recordCheck('MSL prelude should map DeviceMemoryBarrierWithGroupSync to a device+texture threadgroup barrier.', mslSource.includes('threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_texture);'), 'Expected device+texture threadgroup_barrier in MSL prelude.');
        t.recordCheck('MSL prelude should map AllMemoryBarrierWithGroupSync to device, threadgroup, and texture memory flags.', mslSource.includes('threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup | mem_flags::mem_texture);'), 'Expected combined Metal barrier flags in MSL prelude.');
        t.recordCheck('MSL prelude should map GroupMemoryBarrierWithGroupSync to a threadgroup-memory barrier.', mslSource.includes('threadgroup_barrier(mem_flags::mem_threadgroup);'), 'Expected threadgroup Metal barrier in MSL prelude.');
        t.recordCheck('MSL prelude should map DeviceMemoryBarrier to a device+texture memory fence.', mslSource.includes('atomic_thread_fence(mem_flags::mem_device | mem_flags::mem_texture, memory_order_seq_cst, thread_scope_device);'), 'Expected device Metal fence in MSL prelude.');
        t.recordCheck('MSL prelude should map GroupMemoryBarrier to a threadgroup memory fence.', mslSource.includes('atomic_thread_fence(mem_flags::mem_threadgroup, memory_order_seq_cst, thread_scope_threadgroup);'), 'Expected threadgroup Metal fence in MSL prelude.');
        t.recordCheck('MSL body should invoke the lowered barrier builtins without UGL:: qualifiers.', mslSource.includes('DeviceMemoryBarrierWithGroupSync();') && mslSource.includes('AllMemoryBarrierWithGroupSync();') && mslSource.includes('GroupMemoryBarrierWithGroupSync();') && !mslSource.includes('UGL::DeviceMemoryBarrierWithGroupSync'), 'Expected unqualified barrier calls in MSL body.');
        t.recordCheck('SPIR-V should lower workgroup-sync barriers to OpControlBarrier.', spvSource.includes('OpControlBarrier'), 'Expected OpControlBarrier in SPIR-V.');
        t.recordCheck('SPIR-V should lower memory-only barriers to OpMemoryBarrier.', spvSource.includes('OpMemoryBarrier'), 'Expected OpMemoryBarrier in SPIR-V.');
        await t.expectFileContains('generate_result.hpp', 'static constexpr uint32_t computeShaderArtifact_SpirvWords[] = {', 'Barrier fixture should embed compiled SPIR-V.');
      }
    }),
    createFixtureCase({
      id: 'msl-parameter-commas',
      title: 'Regression: MSL entry signature keeps commas without bind groups',
      group: 'regressions',
      labels: ['regression', 'msl', 'signature', 'parameters'],
      fixtureDir: 'msl-parameter-commas',
      sourceFile: 'ParameterCommaRegression.hpp',
      description: 'Covers the MSL entry generation edge case where there is no bind group but there are multiple non-bind-group parameters in the vertex entry.',
      validates: [
        'Generated vertex entry signature keeps comma separation when no bind-group parameters exist.',
        'Instance-id backup parameter remains visible in generated MSL.'
      ],
      watchouts: [
        'This is easy to regress because the separator logic depends on optional bind-group emission.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Comma regression fixture should generate successfully.');
        await t.expectFileContainsInOrder(
          'msl/ParameterCommaPass__vertex.msl',
          [
            'vertex ParamVertexOutput vertexMain(',
            'uint vid [[vertex_id]],',
            'ParamVertexInput inValue [[stage_in]],',
            'uint instanceId [[instance_id]]'
          ],
          'Vertex entry signature should keep commas between non-bind-group parameters.'
        );
      }
    }),
    createFixtureCase({
      id: 'wave-global-builtins',
      title: 'Regression: global wave builtins lower to collision-safe Metal simdgroup parameters',
      group: 'regressions',
      labels: ['regression', 'compute', 'wave', 'msl', 'builtins'],
      fixtureDir: 'wave-global-builtins',
      sourceFile: 'WaveGlobalBuiltins.hpp',
      description: 'Covers the new global `WaveGetLaneIndex()` / `WaveGetLaneCount()` path, including helper-function propagation and hidden-parameter collision avoidance when user code already declares the base reserved names.',
      validates: [
        'Compute entrypoints inject `thread_index_in_simdgroup` and `threads_per_simdgroup` as hidden Metal parameters.',
        'Referenced helper functions receive the same hidden parameters through their generated signatures and callsites.',
        'Hidden parameter names avoid collisions with user-declared locals that already use the preferred base names.'
      ],
      watchouts: [
        'This path is easy to break if call translation, function-signature generation, or hidden-name allocation drift apart.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Wave builtin fixture should generate successfully.');
        await t.expectFileContains('msl/WaveGlobalBuiltinsPass.msl', 'uint __uglc_hidden_wave_lane_index_0 [[thread_index_in_simdgroup]]', 'Compute entry should inject collision-safe Metal simdgroup lane-index parameter.');
        await t.expectFileContains('msl/WaveGlobalBuiltinsPass.msl', 'uint __uglc_hidden_wave_lane_count_0 [[threads_per_simdgroup]]', 'Compute entry should inject collision-safe Metal simdgroup lane-count parameter.');
        await t.expectFileContains('msl/WaveGlobalBuiltinsPass.msl', 'WaveHelpers__AccumulateWaveInfo(uint baseValue, uint __uglc_hidden_wave_lane_index_0, uint __uglc_hidden_wave_lane_count_0)', 'Helper functions should receive propagated hidden wave builtin parameters.');
        await t.expectFileContains('msl/WaveGlobalBuiltinsPass.msl', 'return ((baseValue + __uglc_hidden_wave_lane_index_0) + __uglc_hidden_wave_lane_count_0);', 'Wave builtin calls should lower directly to the hidden Metal builtin variables.');
        await t.expectFileContains('msl/WaveGlobalBuiltinsPass.msl', 'WaveHelpers__AccumulateWaveInfo(threadID.x, __uglc_hidden_wave_lane_index_0, __uglc_hidden_wave_lane_count_0)', 'Callsites should forward hidden wave builtin parameters through helper chains.');
        await t.expectFileContains('spv/WaveGlobalBuiltinsPass.spvasm', 'SubgroupLocalInvocationId', 'SPIR-V should load SubgroupLocalInvocationId for WaveGetLaneIndex.');
        await t.expectFileContains('spv/WaveGlobalBuiltinsPass.spvasm', 'SubgroupSize', 'SPIR-V should load SubgroupSize for WaveGetLaneCount.');
      }
    }),
    createFixtureCase({
      id: 'wave-read-lane-at',
      title: 'Regression: WaveReadLaneAt lowers to a real Metal simdgroup shuffle',
      group: 'regressions',
      labels: ['regression', 'compute', 'wave', 'shuffle', 'msl'],
      fixtureDir: 'wave-read-lane-at',
      sourceFile: 'WaveReadLaneAt.hpp',
      description: 'Verifies the Metal backend no longer lowers `WaveReadLaneAt` to a quad operation and instead emits a real simdgroup shuffle helper for compute shaders.',
      validates: [
        'The generated Metal helper for `WaveReadLaneAt` uses `simd_shuffle` instead of `quad_broadcast`.',
        'Compute shaders can still call helper functions that use `WaveReadLaneAt` without disturbing the main codegen path.'
      ],
      watchouts: [
        'This is the core correctness fix for subgroup-wide reads on Metal compute.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'WaveReadLaneAt fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'inline T WaveReadLaneAt(T x, uint index)', 'Generated MSL header should expose the updated WaveReadLaneAt helper signature.');
        await t.expectFileContains('generate_result.hpp', 'return simd_shuffle(x, ushort(index));', 'WaveReadLaneAt should lower to a real Metal simdgroup shuffle.');
        await t.expectFileContains('msl/WaveReadLaneAtPass.msl', 'WaveLaneAtHelpers__BroadcastLaneZero(threadID.x)', 'Helper calls using WaveReadLaneAt should remain visible in generated shader code.');
        await t.expectFileContains('spv/WaveReadLaneAtPass.spvasm', 'OpGroupNonUniformShuffle', 'SPIR-V should emit OpGroupNonUniformShuffle for WaveReadLaneAt.');
      }
    }),
    createFixtureCase({
      id: 'wave-collectives',
      title: 'Regression: radix-sort wave collectives lower to Metal simdgroup operations',
      group: 'regressions',
      labels: ['regression', 'compute', 'wave', 'ballot', 'prefix', 'match'],
      fixtureDir: 'wave-collectives',
      sourceFile: 'WaveCollectives.hpp',
      description: 'Covers the new radix-sort-oriented wave collective surface so ballot, match, prefix-count, prefix-sum, and first-lane broadcast all keep their intended Metal lowering and helper propagation behavior.',
      validates: [
        'Wave ballots lower through a deterministic uint4 mask packing helper.',
        'Wave prefix-count and prefix-sum lower to Metal simdgroup prefix intrinsics.',
        'WaveMatch propagates hidden lane index/count metadata through helper chains.'
      ],
      watchouts: [
        'This is the wave feature block most likely to be used in radix sort and other subgroup-heavy compute algorithms, so drift here would be expensive to debug downstream.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Wave collectives fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'inline uint4 UGLC_WaveActiveBallot(bool predicate, uint laneCount)', 'Generated MSL header should expose the packed wave ballot helper.');
        await t.expectFileContains('generate_result.hpp', 'return UGLC_WaveMaskFromRaw((ulong)static_cast<simd_vote::vote_t>(simd_ballot(predicate)), laneCount);', 'WaveActiveBallot should lower through simd_ballot and explicit mask packing.');
        await t.expectFileContains('generate_result.hpp', 'inline uint WaveActiveCountBits(bool predicate)', 'Generated MSL header should expose WaveActiveCountBits.');
        await t.expectFileContains('generate_result.hpp', 'return simd_sum(predicate ? 1u : 0u);', 'WaveActiveCountBits should lower to a simdgroup sum of predicate bits.');
        await t.expectFileContains('generate_result.hpp', 'inline uint WavePrefixCountBits(bool predicate)', 'Generated MSL header should expose WavePrefixCountBits.');
        await t.expectFileContains('generate_result.hpp', 'return simd_prefix_exclusive_sum(predicate ? 1u : 0u);', 'WavePrefixCountBits should lower to an exclusive simdgroup prefix sum.');
        await t.expectFileContains('generate_result.hpp', 'inline T WavePrefixSum(T x)', 'Generated MSL header should expose WavePrefixSum.');
        await t.expectFileContains('generate_result.hpp', 'inline T WaveReadLaneFirst(T x)', 'Generated MSL header should expose WaveReadLaneFirst.');
        await t.expectFileContains('generate_result.hpp', 'return simd_broadcast_first(x);', 'WaveReadLaneFirst should lower to a first-lane simd broadcast.');
        await t.expectFileContains('generate_result.hpp', 'inline uint4 UGLC_WaveMatch(T value, uint laneIndex, uint laneCount)', 'Generated MSL header should expose the WaveMatch fallback helper.');
        await t.expectFileContains('msl/WaveCollectivesPass.msl', 'UGLC_WaveActiveBallot(isEven, __uglc_hidden_wave_lane_count)', 'Wave ballot calls should consume the propagated hidden wave lane count.');
        await t.expectFileContains('msl/WaveCollectivesPass.msl', 'UGLC_WaveMatch((value & 3u), __uglc_hidden_wave_lane_index, __uglc_hidden_wave_lane_count)', 'WaveMatch should consume the propagated hidden lane index and lane count.');
        await t.expectFileContains('msl/WaveCollectivesPass.msl', 'WaveCollectiveHelpers__ComputeWaveSummary(threadID.x, __uglc_hidden_wave_lane_index, __uglc_hidden_wave_lane_count)', 'Helper callsites should forward the hidden wave collective metadata.');
        await t.expectFileContains('spv/WaveCollectivesPass.spvasm', 'OpGroupNonUniformBallot', 'SPIR-V should lower WaveActiveBallot/WaveMatch using OpGroupNonUniformBallot.');
        await t.expectFileContains('spv/WaveCollectivesPass.spvasm', 'OpGroupNonUniformIAdd', 'SPIR-V should lower WavePrefixSum using OpGroupNonUniformIAdd.');
        await t.expectFileContains('spv/WaveCollectivesPass.spvasm', 'OpGroupNonUniformBroadcastFirst', 'SPIR-V should lower WaveReadLaneFirst using OpGroupNonUniformBroadcastFirst.');
      }
    }),
    createFixtureCase({
      id: 'msl-rg8sint-framebuffer',
      title: 'Regression: RG8Sint framebuffer outputs preserve signed two-channel MSL type',
      group: 'regressions',
      labels: ['regression', 'msl', 'format', 'framebuffer'],
      fixtureDir: 'msl-rg8sint-framebuffer',
      sourceFile: 'RG8SintFrameBuffer.hpp',
      description: 'Exercises the MSL framebuffer return-type path with `TextureFormat::RG8Sint` so the generated fragment output struct keeps the declared signed two-channel attachment ABI.',
      validates: [
        'The generated MSL framebuffer struct emits `short2` for `RG8Sint` color attachments.',
        'The old scalar `int` fallback does not reappear in fragment output records.'
      ],
      watchouts: [
        'This path is separate from texture object lowering, so it needs its own regression coverage.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'RG8Sint framebuffer fixture should generate successfully.');
        await t.expectFileContains('msl/RG8SintRenderPass__fragment.msl', 'int2 color [[color(0)]];', 'RG8Sint framebuffer outputs should lower to a signed two-channel MSL type.');
        await t.expectFileNotContains('msl/RG8SintRenderPass__fragment.msl', 'int color [[color(0)]]', 'RG8Sint framebuffer outputs should not collapse to a scalar int.');
        await t.expectFileContains('spv/RG8SintRenderPass__fragment.spvasm', 'OpTypeVector %int 2', 'SPIR-V RG8Sint framebuffer outputs should use a two-channel signed integer vector.');
      }
    }),
    createFixtureCase({
      id: 'host-shader-only-stubs',
      title: 'Regression: host-visible shader-only paths lower to explicit fail-fast stubs',
      group: 'regressions',
      labels: ['regression', 'host', 'shader-only', 'wave', 'textures'],
      fixtureDir: 'host-shader-only-stubs',
      sourceFile: 'HostShaderOnlyStubs.hpp',
      description: 'Protects the generated host C++ side against silent fake implementations. Namespace helper functions that reference texture sampling, texture reads/writes, or wave intrinsics should stay visible in generated code, but route through explicit host-only fail-fast stubs instead of returning fabricated values or empty bodies.',
      validates: [
        'Shader-only texture and wave helper functions remain visible in the generated host surface, but lower to deleted declarations instead of fake CPU implementations.',
        'Wave/quad helper stubs in the generated single header stay includable and compile-time-only by using deleted declarations.',
        'The generated header can be included by host code without errors until a deleted shader-only API is actually called.'
      ],
      watchouts: [
        'This is a trust-boundary regression: users should never mistake generated host code for a real CPU implementation of GPU-only operations.'
      ],
      hostCompileSteps: [
        {
          id: 'host-compile-include-only',
          title: 'Compile generated header without calling deleted shader-only APIs',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return 0; }\n',
          expectedExitCode: 0
        },
        {
          id: 'host-compile-call-deleted',
          title: 'Compile host code that incorrectly calls a deleted shader-only helper',
          sourceText: '#include "__GENERATED_HEADER__"\nint main() { return (int)HostShaderOnlyHelpers::previewWave(1u); }\n',
          expectedExitCode: 1
        }
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Host shader-only stub fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'T WaveReadLaneAt(T value, unsigned int laneIndex) = delete;', 'Generated host wave helper stubs should use deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'T WaveReadLaneFirst(T value) = delete;', 'Generated host first-lane wave helpers should use deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'T WavePrefixSum(T value) = delete;', 'Generated host wave prefix helpers should use deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'struct UGLC_HostWaveMask', 'Generated host wave helper stubs should declare a local placeholder mask type.');
        await t.expectFileContains('generate_result.hpp', 'inline UGLC_HostWaveMask WaveActiveBallot(bool predicate) = delete;', 'Generated host wave ballot helpers should use deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'UGLC_HostWaveMask WaveMatch(T value) = delete;', 'Generated host wave match helpers should use deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'inline unsigned int WaveGetLaneCount() = delete;', 'Generated host wave builtin accessors should use deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'previewSample(eastl::intrusive_ptr<HostShaderOnlyBindGroup> bindGroup, float2 uv) = delete;', 'Host-visible texture sampling helpers should be emitted as deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'previewGather(eastl::intrusive_ptr<HostShaderOnlyBindGroup> bindGroup, float2 uv) = delete;', 'Host-visible texture gather helpers should be emitted as deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'previewRead(eastl::intrusive_ptr<HostShaderOnlyBindGroup> bindGroup, uint2 coord) = delete;', 'Host-visible texture read helpers should be emitted as deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'previewWrite(eastl::intrusive_ptr<HostShaderOnlyBindGroup> bindGroup, uint2 coord, float4 value) = delete;', 'Host-visible texture write helpers should be emitted as deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'previewDimensions(eastl::intrusive_ptr<HostShaderOnlyBindGroup> bindGroup) = delete;', 'Host-visible texture dimension helpers should be emitted as deleted declarations.');
        await t.expectFileContains('generate_result.hpp', 'previewWave(uint value) = delete;', 'Host-visible wave helpers should be emitted as deleted declarations.');
        await t.expectStepOutputContains('host-compile-call-deleted', 'deleted function', 'Host-side misuse should fail at compile time when a deleted helper is called.');
        await t.expectStepOutputContains('host-compile-call-deleted', 'previewWave', 'The compile-time failure should point at the deleted shader-only helper name.');
        await t.expectFileNotContains('generate_result.hpp', '[]<class __UGLC_Dummy = void>()', 'Generated host methods should no longer contain immediately-invoked compile-fail lambdas.');
        await t.expectFileNotContains('generate_result.hpp', 'float4<float4>', 'Host shader-only stub lowering should not synthesize invalid vector template types.');
        await t.expectFileNotContains('generate_result.hpp', '#include <stdexcept>', 'Generated host stub support should not pull in unnecessary exception headers.');
        await t.expectFileNotContains('generate_result.hpp', 'throw std::runtime_error', 'Host shader-only stubs should not rely on runtime exceptions.');
      }
    }),
    createFixtureCase({
      id: 'quad-builtins-render',
      title: 'Regression: explicit QuadRead* intrinsics lower to quad shuffles',
      group: 'regressions',
      labels: ['regression', 'render', 'quad', 'msl', 'intrinsics'],
      fixtureDir: 'quad-builtins-render',
      sourceFile: 'QuadBuiltinsRender.hpp',
      description: 'Adds direct coverage for the new explicit quad API so render shaders can opt into quad semantics without borrowing the wave naming surface.',
      validates: [
        'The Metal header exposes `QuadReadLaneAt`, `QuadReadAcrossX`, `QuadReadAcrossY`, and `QuadReadAcrossDiagonal`.',
        'The generated helper implementations use Metal quad intrinsics instead of simdgroup shuffles.'
      ],
      watchouts: [
        'This locks in the semantic split between subgroup wave operations and quad-local render helpers.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Quad builtin fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'inline T QuadReadLaneAt(T x, uint index)', 'Generated MSL header should include the explicit QuadReadLaneAt helper.');
        await t.expectFileContains('generate_result.hpp', 'return quad_shuffle(x, ushort(index));', 'QuadReadLaneAt should lower to a quad shuffle.');
        await t.expectFileContains('generate_result.hpp', 'return quad_shuffle_xor(x,1);', 'QuadReadAcrossX should lower to the expected quad xor shuffle.');
        await t.expectFileContains('generate_result.hpp', 'return quad_shuffle_xor(x,2);', 'QuadReadAcrossY should lower to the expected quad xor shuffle.');
        await t.expectFileContains('generate_result.hpp', 'return quad_shuffle_xor(x,3);', 'QuadReadAcrossDiagonal should lower to the expected quad xor shuffle.');
      }
    }),
    createFixtureCase({
      id: 'legacy-wave-across-render',
      title: 'Regression: legacy WaveReadAcross* stays compatible for render quad code',
      group: 'regressions',
      labels: ['regression', 'render', 'quad', 'compatibility', 'wave'],
      fixtureDir: 'legacy-wave-across-render',
      sourceFile: 'LegacyWaveAcrossRender.hpp',
      description: 'Protects existing render code that still uses the old `WaveReadAcross*` names for quad-local behavior while the DSL migrates to the explicit `QuadRead*` API.',
      validates: [
        'Legacy WaveReadAcrossX/Y/Diagonal calls continue to generate successfully for render shaders.',
        'The generated Metal helpers route the legacy names through the new quad helpers instead of pretending they are wave operations.'
      ],
      watchouts: [
        'Some downstream integrations still use these legacy names, so this compatibility path needs explicit regression coverage.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Legacy render quad fixture should generate successfully.');
        await t.expectFileContains('generate_result.hpp', 'return QuadReadAcrossX(x);', 'Legacy WaveReadAcrossX should route through the explicit quad helper.');
        await t.expectFileContains('generate_result.hpp', 'return QuadReadAcrossY(x);', 'Legacy WaveReadAcrossY should route through the explicit quad helper.');
        await t.expectFileContains('generate_result.hpp', 'return QuadReadAcrossDiagonal(x);', 'Legacy WaveReadAcrossDiagonal should route through the explicit quad helper.');
        await t.expectFileContains('msl/LegacyWaveAcrossRenderPass__fragment.msl', 'QuadReadAcrossDiagonal(QuadReadAcrossY(QuadReadAcrossX(inputValue.color)))', 'Render shader bodies should lower legacy quad-shaped WaveReadAcross helper chains to QuadReadAcross*.');
        await t.expectFileContains('spv/LegacyWaveAcrossRenderPass__fragment.spvasm', 'OpGroupNonUniformQuadSwap', 'SPIR-V should emit OpGroupNonUniformQuadSwap for legacy WaveReadAcross* calls.');
      }
    }),
    createFixtureCase({
      id: 'invalid-depth-middle',
      title: 'Diagnostic: depth attachment in the middle is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'depth', 'validation'],
      fixtureDir: 'invalid-depth-middle',
      sourceFile: 'InvalidDepthMiddle.hpp',
      description: 'Confirms the compiler now emits a clear error when a framebuffer places a depth attachment before later color attachments.',
      validates: [
        'The command exits with a non-zero status for invalid depth placement.',
        'The diagnostic message explains that depth must be the last framebuffer field.'
      ],
      watchouts: [
        'This protects the DSL contract documented in the guide and avoids silently generating invalid render-target wiring.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'requires depth attachment to be the last field', 'Diagnostic output should explain the depth-last requirement.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-read-write-same-field',
      title: 'Diagnostic: pixel-local same-phase read/write is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-read-write-same-field',
      sourceFile: 'InvalidPixelLocalReadWriteSameField.hpp',
      description: 'Confirms the compiler rejects a pixel-local entry that reads and writes the same attachment inside one phase.',
      validates: [
        'Pixel-local read/write hazards fail at UGLC codegen time.',
        'The diagnostic tells users to split the dependency with nextPixelLocalPass().'
      ],
      watchouts: [
        'This is the source-level guard for undefined same-phase pixel-local data dependencies.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'reads and writes the same color attachment in one phase', 'Diagnostic output should explain the pixel-local read/write hazard.');
        await t.expectStepOutputContains('uglc', 'nextPixelLocalPass()', 'Diagnostic output should suggest an explicit pixel-local phase boundary.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-missing-next-pass',
      title: 'Diagnostic: pixel-local cross-task read/write without boundary is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-missing-next-pass',
      sourceFile: 'InvalidPixelLocalMissingNextPass.hpp',
      description: 'Confirms the compiler rejects a pixel-local pass where one task reads attachments written by an earlier task without nextPixelLocalPass().',
      validates: [
        'Pixel-local renderPass phase access is checked across task boundaries during UGLC lowering.',
        'The diagnostic points at the missing nextPixelLocalPass() phase boundary.'
      ],
      watchouts: [
        'RHI still keeps a runtime guard, but this fixture protects the source-level compiler diagnostic.',
        'The invalid pixelLocalPass is stored in a local variable first, so validation must happen at pixelLocalPass construction time rather than only while translating queue->renderPass arguments.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'Pixel-local renderPass phase reads and writes the same color attachment across tasks', 'Diagnostic output should explain the cross-task pixel-local hazard.');
        await t.expectStepOutputContains('uglc', 'nextPixelLocalPass()', 'Diagnostic output should suggest an explicit pixel-local phase boundary.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-depth-read-metal',
      title: 'Diagnostic: native pixel-local depth reads are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'depth', 'portable'],
      fixtureDir: 'invalid-pixel-local-depth-read-metal',
      sourceFile: 'InvalidPixelLocalDepthReadMetal.hpp',
      description: 'Confirms PixelLocalDepthAttachment does not expose read(), preventing backend-specific native depth input code.',
      validates: [
        'Portable pixelLocal only exposes color/local-storage reads.',
        'Lighting depth must be authored as an explicit GBuffer PixelLocalColorAttachment.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', "no member named 'read'", 'Diagnostic output should reject native depth reads at the DSL type level.');
        await t.expectStepOutputContains('uglc', 'PixelLocalDepthAttachment', 'Diagnostic output should identify the depth pixel-local attachment type.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-depth-write',
      title: 'Diagnostic: pixel-only passes cannot write native depth',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'depth', 'portable'],
      fixtureDir: 'invalid-pixel-local-depth-write',
      sourceFile: 'InvalidPixelLocalDepthWrite.hpp',
      description: 'Confirms IPixelLocalRenderClass::pixel() cannot write PixelLocalDepthAttachment fields; native depth writes belong to raster fragment passes.',
      validates: [
        'Pixel-only passes remain color attachment operations.',
        'Portable native depth output is authored through IRenderClass::fragment().'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'IPixelLocalRenderClass::pixel() cannot write depth attachment', 'Diagnostic output should reject depth writes from pixel-only passes.');
        await t.expectStepOutputContains('uglc', 'IRenderClass::fragment()', 'Diagnostic output should point users to raster fragment depth writes.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-native-depth-write',
      title: 'Diagnostic: pixel-only passes cannot write ordinary depth attachments',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'depth', 'portable'],
      fixtureDir: 'invalid-pixel-local-native-depth-write',
      sourceFile: 'InvalidPixelLocalNativeDepthWrite.hpp',
      description: 'Confirms IPixelLocalRenderClass::pixel() rejects ordinary DepthStencilAttachment writes as well as PixelLocalDepthAttachment writes.',
      validates: [
        'Pixel-only passes cannot enable a native depth output path through ordinary depth attachments.',
        'Depth output remains a raster IRenderClass::fragment() responsibility.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'IPixelLocalRenderClass::pixel() cannot write depth attachment', 'Diagnostic output should reject ordinary depth writes from pixel-only passes.');
        await t.expectStepOutputContains('uglc', 'IRenderClass::fragment()', 'Diagnostic output should point users to raster fragment depth writes.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-copy-attachment',
      title: 'Diagnostic: pixel-local attachments cannot be copied out of input fields',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-copy-attachment',
      sourceFile: 'InvalidPixelLocalCopyAttachment.hpp',
      description: 'Confirms PixelLocalColorAttachment is not a value object users can copy before calling read().',
      validates: [
        'Pixel-local attachment source copies fail at the DSL type level.',
        'Users must call read() directly on a [[PixelLocalInput]] framebuffer field.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalColorAttachment', 'Diagnostic output should identify the copied pixel-local attachment type.');
        await t.expectStepOutputContains('uglc', 'deleted', 'Diagnostic output should explain that copying the attachment value is not allowed.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-move-attachment',
      title: 'Diagnostic: pixel-local attachments cannot be moved out of input fields',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-move-attachment',
      sourceFile: 'InvalidPixelLocalMoveAttachment.hpp',
      description: 'Confirms PixelLocalColorAttachment cannot be moved into a value object before calling read().',
      validates: [
        'Pixel-local attachment source moves fail at the DSL type level.',
        'Users must call read() directly on a [[PixelLocalInput]] framebuffer field.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalColorAttachment', 'Diagnostic output should identify the moved pixel-local attachment type.');
        await t.expectStepOutputContains('uglc', 'std::move', 'Diagnostic output should reject moving a pixel-local attachment value.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-write-only-read',
      title: 'Diagnostic: WriteOnly pixel-local attachments cannot be read',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-write-only-read',
      sourceFile: 'InvalidPixelLocalWriteOnlyRead.hpp',
      description: 'Confirms PixelLocalAccess::WriteOnly is enforced from the enum declaration rather than hardcoded numeric values.',
      validates: [
        'WriteOnly pixel-local attachment reads fail during UGLC lowering.',
        'The diagnostic names the incompatible access policy.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalAccess::WriteOnly but is read', 'Diagnostic output should reject reading a WriteOnly pixel-local attachment.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-read-only-write',
      title: 'Diagnostic: ReadOnly pixel-local attachments cannot be written',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-read-only-write',
      sourceFile: 'InvalidPixelLocalReadOnlyWrite.hpp',
      description: 'Confirms PixelLocalAccess::ReadOnly is enforced from the enum declaration rather than hardcoded numeric values.',
      validates: [
        'ReadOnly pixel-local attachment writes fail during UGLC lowering.',
        'The diagnostic names the incompatible access policy.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalAccess::ReadOnly but is written', 'Diagnostic output should reject writing a ReadOnly pixel-local attachment.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-transient-persistent-policy',
      title: 'Diagnostic: transient pixel-local attachments cannot request persistent load/store',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-transient-persistent-policy',
      sourceFile: 'InvalidPixelLocalTransientPersistentPolicy.hpp',
      description: 'Confirms PixelLocalStorage::Transient rejects PixelLocalLoad::Load and PixelLocalStore::Store semantics.',
      validates: [
        'Transient pixel-local attachments cannot request persistent load/store behavior.',
        'The policy diagnostic is emitted while lowering framebuffer descriptors.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalStorage::Transient', 'Diagnostic output should identify the transient storage policy.');
        await t.expectStepOutputContains('uglc', 'persistent load/store semantics', 'Diagnostic output should reject persistent semantics on transient storage.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-output-read',
      title: 'Diagnostic: pixel-local output attachment reads are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-output-read',
      sourceFile: 'InvalidPixelLocalOutputRead.hpp',
      description: 'Confirms PixelLocalColorAttachment::read() is only valid on direct [[PixelLocalInput]] framebuffer fields.',
      validates: [
        'Pixel-local reads from output framebuffer fields fail during shader lowering.',
        'Generated metadata cannot drift from shader read calls.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalColorAttachment::read() must be called directly', 'Diagnostic output should explain the direct PixelLocalInput field rule.');
        await t.expectStepOutputContains('uglc', '[[PixelLocalInput]]', 'Diagnostic output should name the required input annotation.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-local-read',
      title: 'Diagnostic: local framebuffer pixel-local reads are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-local-read',
      sourceFile: 'InvalidPixelLocalLocalRead.hpp',
      description: 'Confirms PixelLocalColorAttachment::read() cannot be called on ordinary local framebuffer values.',
      validates: [
        'Pixel-local reads are tied to a direct [[PixelLocalInput]] parameter field.',
        'Local framebuffer values cannot invent pixel-local input metadata.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalColorAttachment::read() must be called directly', 'Diagnostic output should explain the direct PixelLocalInput field rule.');
        await t.expectStepOutputContains('uglc', '[[PixelLocalInput]]', 'Diagnostic output should name the required input annotation.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-raster-entry',
      title: 'Diagnostic: IPixelLocalRenderClass raster entries are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-raster-entry',
      sourceFile: 'InvalidPixelLocalRasterEntry.hpp',
      description: 'Confirms IPixelLocalRenderClass is reserved for pixel-only passes and raster GBuffer producers must derive from IRenderClass.',
      validates: [
        'Pixel-local classes declaring vertex()/fragment() fail at UGLC codegen time.',
        'The diagnostic points users to IRenderClass for raster producers inside pixelLocalPass().'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: stage interface is not supported in shader-reachable code', 'Diagnostic output should reject raster entries on IPixelLocalRenderClass.');
        await t.expectStepOutputContains('uglc', 'InvalidPixelLocalRasterEntry.hpp', 'Diagnostic output should identify the invalid pixel-local raster entry source.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-input-in-render',
      title: 'Diagnostic: IRenderClass cannot declare PixelLocalInput parameters',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-input-in-render',
      sourceFile: 'InvalidPixelLocalInputInRender.hpp',
      description: 'Confirms [[PixelLocalInput]] is only valid on IPixelLocalRenderClass::pixel(...).',
      validates: [
        'Raster render classes cannot consume pixel-local input attachments directly.',
        'The diagnostic names the pixel-only entry point that owns PixelLocalInput.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', '[[PixelLocalInput]] parameters are only valid', 'Diagnostic output should reject PixelLocalInput outside pixel().');
        await t.expectStepOutputContains('uglc', 'IPixelLocalRenderClass::pixel', 'Diagnostic output should identify the allowed entry.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-read-in-render',
      title: 'Diagnostic: IRenderClass cannot read pixel-local attachment values',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-read-in-render',
      sourceFile: 'InvalidPixelLocalReadInRender.hpp',
      description: 'Confirms PixelLocalColorAttachment::read() is only valid on direct PixelLocalInput fields inside IPixelLocalRenderClass::pixel(...).',
      validates: [
        'Raster render classes cannot call PixelLocalColorAttachment::read().',
        'The diagnostic preserves the direct PixelLocalInput field rule.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'PixelLocalColorAttachment::read() must be called directly', 'Diagnostic output should reject read() outside pixel().');
        await t.expectStepOutputContains('uglc', 'IPixelLocalRenderClass::pixel', 'Diagnostic output should identify the allowed entry.');
      }
    }),
    createFixtureCase({
      id: 'invalid-pixel-local-run-with-extent',
      title: 'Diagnostic: IPixelLocalRenderClass tasks no longer accept pixel extents',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'pixel-local', 'validation'],
      fixtureDir: 'invalid-pixel-local-run-with-extent',
      sourceFile: 'InvalidPixelLocalRunWithExtent.hpp',
      description: 'Confirms pixel-local pixel-only tasks are full-attachment tasks and cannot be invoked with width/height.',
      validates: [
        'Pixel-local RenderClass operator() is parameterless.',
        'Old extent-style pixel-local task calls fail at source level.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'no matching function', 'Diagnostic output should reject width/height pixel-local task invocation.');
        await t.expectStepOutputContains('uglc', 'InvalidPixelLocalRunWithExtent', 'Diagnostic output should identify the invalid fixture.');
      }
    }),
    createFixtureCase({
      id: 'invalid-missing-attribute',
      title: 'Diagnostic: missing vertex [[AttributeN]] is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'vertex', 'validation', 'layout'],
      fixtureDir: 'invalid-missing-attribute',
      sourceFile: 'InvalidMissingAttribute.hpp',
      description: 'Verifies the compiler reports a clear error when a vertex input field is missing an explicit `[[AttributeN]]` annotation.',
      validates: [
        'Invalid vertex layouts fail fast.',
        'The error message points to the missing explicit attribute requirement.'
      ],
      watchouts: [
        'This prevents silent shaderLocation drift between DSL struct layout and generated vertex descriptors.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'error:', 'Diagnostic output should reject vertex input fields missing explicit [[AttributeN]] annotations.');
        await t.expectStepOutputContains('uglc', 'InvalidMissingAttribute.hpp', 'Diagnostic output should point to the invalid vertex input fixture.');
      }
    }),
    createFixtureCase({
      id: 'invalid-missing-varying-attribute',
      title: 'Diagnostic: missing render varying [[AttributeN]] is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'varying', 'validation'],
      fixtureDir: 'invalid-missing-varying-attribute',
      sourceFile: 'InvalidMissingVaryingAttribute.hpp',
      description: 'Verifies the compiler fails before HLSL emission when a non-system vertex output or fragment input field omits its explicit `[[AttributeN]]` annotation.',
      validates: [
        'Invalid render varying layouts fail fast before DXC sees malformed HLSL.',
        'The error message points to the missing explicit varying attribute requirement.'
      ],
      watchouts: [
        'Without this guard, render passes can slip through codegen and only fail later with opaque `semantic string missing` diagnostics from DXC.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'requires every non-system field of vertex output', 'Diagnostic output should explain the explicit varying attribute requirement.');
        await t.expectStepOutputContains('uglc', 'Field "color" is missing one', 'Diagnostic output should identify the missing varying field.');
      }
    }),
    createFixtureCase({
      id: 'invalid-varying-type-mismatch',
      title: 'Diagnostic: vertex/fragment varyings must agree on types',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'varying', 'validation', 'types'],
      fixtureDir: 'invalid-varying-type-mismatch',
      sourceFile: 'InvalidVaryingTypeMismatch.hpp',
      description: 'Verifies fragment inputs cannot reuse a vertex varying location with a different field type.',
      validates: [
        'Matching [[AttributeN]] locations must agree on field types across vertex output and fragment input.',
        'The diagnostic identifies both records and the conflicting field types.'
      ],
      watchouts: [
        'Without this, semantic/interface mismatches leak into backend shader compilation with much less actionable diagnostics.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'fragment input "InvalidVaryingTypeMismatchFragmentInput" field "color" declares [[Attribute0]] with type', 'Diagnostic output should identify the mismatched fragment varying field.');
        await t.expectStepOutputContains('uglc', 'vertex output "InvalidVaryingTypeMismatchVertexOutput" field "color" uses type', 'Diagnostic output should identify the conflicting vertex varying field.');
      }
    }),
    createFixtureCase({
      id: 'invalid-fragment-input-extra-varying',
      title: 'Diagnostic: fragment inputs cannot require missing vertex varyings',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'varying', 'validation', 'signature'],
      fixtureDir: 'invalid-fragment-input-extra-varying',
      sourceFile: 'InvalidFragmentInputExtraVarying.hpp',
      description: 'Verifies fragment inputs cannot declare extra [[AttributeN]] varyings that the vertex stage never produces.',
      validates: [
        'Fragment inputs must be a subset of the vertex output varying locations.',
        'The diagnostic identifies the missing vertex varying location and field.'
      ],
      watchouts: [
        'This prevents backend-only signature mismatches when fragment stages assume varyings the vertex stage does not export.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'fragment input "InvalidFragmentInputExtraVaryingFragmentInput" field "uv" declares [[Attribute1]]', 'Diagnostic output should identify the extra fragment varying field.');
        await t.expectStepOutputContains('uglc', 'vertex output "InvalidFragmentInputExtraVaryingVertexOutput" does not provide it', 'Diagnostic output should explain that the vertex stage is missing the varying.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-set-missing-vertex-buffer',
      title: 'Diagnostic: RenderSet missing [[RenderSetVertexBuffer]] is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render-set', 'validation', 'vertex-buffer'],
      fixtureDir: 'invalid-render-set-missing-vertex-buffer',
      sourceFile: 'InvalidRenderSetMissingVertexBuffer.hpp',
      description: 'Confirms the compiler now reports a clear DSL error instead of dereferencing null state when a RenderSet omits its required vertex-buffer marker.',
      validates: [
        'RenderSet declarations must define exactly one [[RenderSetVertexBuffer]] field.',
        'Missing special-buffer annotations fail fast with a clear diagnostic.'
      ],
      watchouts: [
        'Without this check, malformed RenderSets could crash the compiler instead of producing a user-facing error.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'requires exactly one [[RenderSetVertexBuffer]] field', 'Diagnostic output should explain the missing vertex-buffer marker.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-set-duplicate-vertex-buffer',
      title: 'Diagnostic: duplicate [[RenderSetVertexBuffer]] fields are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render-set', 'validation', 'vertex-buffer'],
      fixtureDir: 'invalid-render-set-duplicate-vertex-buffer',
      sourceFile: 'InvalidRenderSetDuplicateVertexBuffer.hpp',
      description: 'Checks that RenderSets with more than one vertex-buffer marker fail with a precise diagnostic that lists the conflicting fields.',
      validates: [
        'RenderSet declarations must not mark multiple fields as the vertex buffer.',
        'The diagnostic calls out the conflicting field names.'
      ],
      watchouts: [
        'This prevents accidental ambiguity from silently drifting into the generated render-set metadata.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'requires exactly one [[RenderSetVertexBuffer]] field', 'Diagnostic output should explain the single-vertex-buffer requirement.');
        await t.expectStepOutputContains('uglc', '"vertices0", "vertices1"', 'Diagnostic output should identify the duplicate vertex-buffer fields.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-set-unsupported-component',
      title: 'Diagnostic: unsupported RenderSet component types are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render-set', 'validation', 'components'],
      fixtureDir: 'invalid-render-set-unsupported-component',
      sourceFile: 'InvalidRenderSetUnsupportedComponent.hpp',
      description: 'Verifies that non-component fields no longer fall through the old buffer-or-texture split and instead fail with a precise unsupported-type diagnostic.',
      validates: [
        'Only `UGL::BufferComponent<T>` and `UGL::TextureComponent<T, MaxResourceCount>` are accepted as RenderSet component fields.',
        'Unsupported fields fail with a non-zero exit code and a clear message.'
      ],
      watchouts: [
        'This closes a historically brittle else-branch that used to misclassify arbitrary fields as texture components.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'contains unsupported component field "debugValue"', 'Diagnostic output should identify the unsupported RenderSet field.');
      }
    }),
    createFixtureCase({
      id: 'render-set-texture-get',
      title: 'Regression: RenderSet texture components expose get(entity, slot)',
      group: 'regressions',
      labels: ['regression', 'render-set', 'texture', 'api'],
      fixtureDir: 'invalid-render-set-texture-get',
      sourceFile: 'InvalidRenderSetTextureGet.hpp',
      description: 'Verifies TextureComponentDataPack exposes the restored `get(entity, slot)` API and returns a sampled Texture2D resource.',
      validates: [
        'Texture components return Texture2D resources through entity-slot lookup.',
        'The frontend rejects neither the restored API nor the Texture2D operations chained after it.'
      ],
      watchouts: [
        'This protects the bindless 8-slot RenderSet texture ABI from accidentally drifting back to handle-only texture operations.'
      ],
      verify: async (t) => {
        await t.expectArtifactExists('generate_result.hpp', 'Restored RenderSet texture get fixture should generate successfully.');
        await t.expectFileContains('msl/InvalidRenderSetTextureGetPass__vertex.msl', 'device UGLSampleHalfTextureArrayWraper* albedo [[id(2)]];', 'MSL should expose the RenderSet texture pool.');
        await t.expectFileContains('msl/InvalidRenderSetTextureGetPass__vertex.msl', 'texture2d<half> texture = renderSet->albedo[', 'MSL should resolve get(entity, slot) to a sampled texture2d.');
        await t.expectFileContains('msl/InvalidRenderSetTextureGetPass__vertex.msl', 'uint2 textureSize = uint2(texture.get_width(), texture.get_height());', 'MSL should support chained Texture2D operations on the returned texture.');
        await t.expectFileContains('spv/InvalidRenderSetTextureGetPass__vertex.spvasm', 'OpCapability RuntimeDescriptorArray', 'SPIR-V should enable RuntimeDescriptorArray for RenderSet texture get().');
        await t.expectFileContains('spv/InvalidRenderSetTextureGetPass__vertex.raw.spvasm', 'OpImageQuerySizeLod', 'Raw SPIR-V should emit OpImageQuerySizeLod for chained texture dimensions queries.');
      }
    }),
    createFixtureCase({
      id: 'invalid-missing-local-workgroup',
      title: 'Diagnostic: missing [[LocalWorkGroupSize]] is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'validation', 'workgroup'],
      fixtureDir: 'invalid-missing-local-workgroup',
      sourceFile: 'InvalidMissingLocalWorkGroup.hpp',
      description: 'Checks that compute classes without the required local workgroup-size attribute fail with a precise error message.',
      validates: [
        'Compute classes must declare exactly one valid `[[LocalWorkGroupSize(x, y, z)]]` attribute.',
        'The error message clearly identifies the compute class.'
      ],
      watchouts: [
        'Without this check, generated compute pipelines can be built with garbage workgroup metadata.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'compute shader class "InvalidMissingLocalWorkGroupPass" requires', 'Diagnostic output should explain the missing workgroup attribute.');
      }
    }),
    createFixtureCase({
      id: 'invalid-local-workgroup-zero',
      title: 'Diagnostic: [[LocalWorkGroupSize]] rejects zero dimensions',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'workgroup', 'validation'],
      fixtureDir: 'invalid-local-workgroup-zero',
      sourceFile: 'InvalidLocalWorkGroupZero.hpp',
      description: 'Verifies compute classes now reject zero-valued LocalWorkGroupSize dimensions before backend entry generation.',
      validates: [
        'Each LocalWorkGroupSize dimension must be greater than zero.',
        'The diagnostic identifies the offending dimension and expression.'
      ],
      watchouts: [
        'A zero threadgroup dimension is never valid and should fail in the DSL frontend instead of leaking to backend shader compilation.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'InvalidLocalWorkGroupZero.hpp:', 'Diagnostic output should include the source file path in clang-style form.');
        await t.expectStepOutputContains('uglc', ': error:', 'Diagnostic output should use clang-style error formatting.');
        await t.expectStepOutputContains('uglc', 'LocalWorkGroupSize argument "0" must resolve to a positive integer', 'Diagnostic output should identify the invalid zero LocalWorkGroupSize dimension.');
      }
    }),
    createFixtureCase({
      id: 'invalid-local-workgroup-negative',
      title: 'Diagnostic: [[LocalWorkGroupSize]] rejects negative dimensions',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'workgroup', 'validation'],
      fixtureDir: 'invalid-local-workgroup-negative',
      sourceFile: 'InvalidLocalWorkGroupNegative.hpp',
      description: 'Verifies compute classes reject negative LocalWorkGroupSize dimensions before any backend sees an invalid numthreads/threadgroup contract.',
      validates: [
        'Each LocalWorkGroupSize dimension must be positive.',
        'The diagnostic reports the evaluated negative value.'
      ],
      watchouts: [
        'Without this, negative dimensions can degrade into backend-specific parse errors or undefined host pipeline metadata.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'LocalWorkGroupSize argument "-1" must resolve to a positive integer', 'Diagnostic output should identify the invalid negative LocalWorkGroupSize dimension.');
      }
    }),
    createFixtureCase({
      id: 'invalid-local-workgroup-nonconst',
      title: 'Diagnostic: [[LocalWorkGroupSize]] requires compile-time constants',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'workgroup', 'constexpr'],
      fixtureDir: 'invalid-local-workgroup-nonconst',
      sourceFile: 'InvalidLocalWorkGroupNonconst.hpp',
      description: 'Verifies LocalWorkGroupSize dimensions cannot be sourced from non-constexpr variables, even if they have integral initializers.',
      validates: [
        'LocalWorkGroupSize dimensions must resolve from compile-time integer constants.',
        'The diagnostic names the non-constant expression.'
      ],
      watchouts: [
        'This prevents runtime-looking state from silently leaking into backend-only threadgroup metadata.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'InvalidLocalWorkGroupNonconstSize', 'Diagnostic output should identify the non-constant LocalWorkGroupSize dimension.');
        await t.expectStepOutputContains('uglc', ': error:', 'Diagnostic output should emit a clang-style error.');
      }
    }),
    createFixtureCase({
      id: 'invalid-explicit-this-pointer-access',
      title: 'Diagnostic: explicit this-pointer syntax is rejected in DSL shader code',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'this', 'pointer', 'validation'],
      fixtureDir: 'invalid-explicit-this-pointer-access',
      sourceFile: 'InvalidExplicitThisPointerAccess.hpp',
      description: 'Verifies that user-authored `this->...` remains rejected as explicit pointer syntax, while the new implicit-this recovery only applies to compiler-synthesized `CXXThisExpr` nodes.',
      validates: [
        'Explicit `this->` access fails with a DSL diagnostic.',
        'The diagnostic is emitted in clang-style file:line:column form.'
      ],
      watchouts: [
        'Without this guard, the implicit-this fix could accidentally make all explicit pointer-style member access legal too.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'InvalidExplicitThisPointerAccess.hpp:', 'Diagnostic output should include the source file path.');
        await t.expectStepOutputContains('uglc', ': error:', 'Diagnostic output should use clang-style formatting.');
        await t.expectStepOutputContains('uglc', 'does not allow explicit this-pointer access', 'Diagnostic output should explain that explicit this-pointer syntax is forbidden.');
      }
    }),
    createFixtureCase({
      id: 'invalid-legacy-wave-attributes',
      title: 'Diagnostic: removed [[WaveLaneIndex]] / [[WaveLaneCount]] parameters are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'wave', 'validation'],
      fixtureDir: 'invalid-legacy-wave-attributes',
      sourceFile: 'InvalidLegacyWaveAttributes.hpp',
      description: 'Locks in the DSL surface change from entry-parameter attributes to global wave builtins by requiring a clear diagnostic when old wave attributes are still present on shader parameters.',
      validates: [
        'Legacy wave builtin parameter attributes fail with a non-zero exit code.',
        'The diagnostic tells users to migrate to the new global functions.'
      ],
      watchouts: [
        'Without this, removed wave attributes can silently slip back into codegen through old attribute-mapping paths.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'error:', 'Diagnostic output should reject removed legacy WaveLaneIndex parameter attributes.');
        await t.expectStepOutputContains('uglc', 'InvalidLegacyWaveAttributes.hpp', 'Diagnostic output should point to the invalid legacy wave attribute fixture.');
      }
    }),
    createFixtureCase({
      id: 'invalid-wave-builtins-in-render',
      title: 'Diagnostic: global wave builtins are rejected outside compute shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'wave', 'validation'],
      fixtureDir: 'invalid-wave-builtins-in-render',
      sourceFile: 'InvalidWaveBuiltinsInRender.hpp',
      description: 'Ensures the new global wave builtin API fails loudly when used from a render-stage shader entry, where the current Metal lowering cannot provide simdgroup builtins safely.',
      validates: [
        'Wave builtins used from non-compute shader entries fail with a non-zero exit code.',
        'The diagnostic explicitly states that the feature is compute-only today.'
      ],
      watchouts: [
        'This avoids silently generating invalid Metal for render-stage wave builtin calls.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'WaveGetLaneIndex() and WaveGetLaneCount() are currently only supported in compute shaders', 'Diagnostic output should explain the current compute-only support boundary.');
      }
    }),
    createFixtureCase({
      id: 'invalid-barrier-in-render',
      title: 'Diagnostic: shader memory barriers are rejected outside compute shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'barrier', 'validation'],
      fixtureDir: 'invalid-barrier-in-render',
      sourceFile: 'InvalidBarrierInRender.hpp',
      description: 'Ensures group/device memory barrier intrinsics fail before backend emission when used from render-stage shader entries.',
      validates: [
        'DeviceMemoryBarrierWithGroupSync used from a render-stage shader fails with a non-zero exit code.',
        'The diagnostic explains that the barrier intrinsic is compute-only.'
      ],
      watchouts: [
        'This keeps explicit UGL barrier calls from turning into invalid Metal threadgroup barriers in vertex or fragment functions.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'DeviceMemoryBarrierWithGroupSync() is only supported in compute shaders', 'Diagnostic output should explain the compute-only barrier support boundary.');
        await t.expectStepOutputContains('uglc', 'InvalidBarrierInRender.hpp:', 'Diagnostic output should include the source file path.');
      }
    }),
    createFixtureCase({
      id: 'invalid-discard-in-vertex',
      title: 'Diagnostic: fragment discard builtin is rejected outside fragment-capable shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'fragment', 'discard', 'validation'],
      fixtureDir: 'invalid-discard-in-vertex',
      sourceFile: 'InvalidDiscardInVertex.hpp',
      description: 'Ensures `discard_fragment()` fails before backend emission when it appears in a vertex shader, where neither HLSL nor MSL fragment discard semantics apply.',
      validates: [
        'Vertex-stage use of the fragment discard builtin fails with a non-zero exit code.',
        'The diagnostic explicitly states that the builtin is limited to fragment and pixel-local shader entries.'
      ],
      watchouts: [
        'Without this guard, vertex shaders could emit invalid backend code or silently compile with the wrong control-flow semantics.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'discard_fragment() is only supported in fragment or pixel-local shaders', 'Diagnostic output should explain the fragment-capable discard support boundary.');
        await t.expectStepOutputContains('uglc', 'InvalidDiscardInVertex.hpp:', 'Diagnostic output should include the source file path.');
      }
    }),
    createFixtureCase({
      id: 'invalid-clip-in-vertex',
      title: 'Diagnostic: clip builtin is rejected outside fragment-capable shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'fragment', 'clip', 'validation'],
      fixtureDir: 'invalid-clip-in-vertex',
      sourceFile: 'InvalidClipInVertex.hpp',
      description: 'Ensures `clip()` fails before backend emission when it appears in a vertex shader.',
      validates: [
        'Vertex-stage use of clip fails with a non-zero exit code.',
        'The diagnostic explicitly states that the builtin is limited to fragment and pixel-local shader entries.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'clip() is only supported in fragment or pixel-local shaders', 'Diagnostic output should explain the fragment-capable clip support boundary.');
        await t.expectStepOutputContains('uglc', 'InvalidClipInVertex.hpp:', 'Diagnostic output should include the source file path.');
      }
    }),
    createFixtureCase({
      id: 'invalid-wave-read-lane-at-in-render',
      title: 'Diagnostic: WaveReadLaneAt is rejected outside compute shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'wave', 'validation', 'shuffle'],
      fixtureDir: 'invalid-wave-read-lane-at-in-render',
      sourceFile: 'InvalidWaveReadLaneAtInRender.hpp',
      description: 'Ensures the real wave lane-read intrinsic stays on the compute path where the Metal backend can model subgroup semantics safely.',
      validates: [
        'WaveReadLaneAt used from a render-stage shader fails with a non-zero exit code.',
        'The diagnostic points users to QuadReadLaneAt when quad-local behavior was intended.'
      ],
      watchouts: [
        'Without this boundary, render-stage code could accidentally rely on unsupported subgroup semantics.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'WaveReadLaneAt() is currently only supported in compute shaders', 'Diagnostic output should explain the current WaveReadLaneAt support boundary.');
        await t.expectStepOutputContains('uglc', 'Use QuadReadLaneAt() if quad semantics were intended.', 'Diagnostic output should provide the quad migration path.');
      }
    }),
    createFixtureCase({
      id: 'invalid-wave-collectives-in-render',
      title: 'Diagnostic: wave collectives are rejected outside compute shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'wave', 'validation', 'collectives'],
      fixtureDir: 'invalid-wave-collectives-in-render',
      sourceFile: 'InvalidWaveCollectivesInRender.hpp',
      description: 'Ensures ballot-style and prefix-style wave collectives stay on the compute path where the current Metal backend can provide subgroup semantics safely.',
      validates: [
        'Wave collectives used from a render-stage shader fail with a non-zero exit code.',
        'The diagnostic explicitly names the offending collective and its current compute-only support boundary.'
      ],
      watchouts: [
        'Without this guard, render shaders could start depending on wave collectives that the current backend contract does not actually support.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'WaveActiveBallot() is currently only supported in compute shaders', 'Diagnostic output should explain the current compute-only support boundary for wave collectives.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-missing-binding',
      title: 'Diagnostic: bind-group resources must declare explicit [[BindingN]]',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'binding', 'validation'],
      fixtureDir: 'invalid-bindgroup-missing-binding',
      sourceFile: 'InvalidBindGroupMissingBinding.hpp',
      description: 'Confirms the stricter bind-group ABI contract needed for HLSL/SPIR-V: bind-group resources no longer fall back to declaration order and must declare an explicit `[[BindingN]]`.',
      validates: [
        'Bind-group resources without an explicit binding fail with a non-zero exit code.',
        'The diagnostic explains that declaration order is no longer the binding ABI.'
      ],
      watchouts: [
        'This is the key contract change for backend-stable descriptor binding and must not silently regress into field-order defaults.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'requires an explicit [[BindingN]] attribute', 'Diagnostic output should explain the explicit bind-group binding requirement.');
        await t.expectStepOutputContains('uglc', 'no longer default to declaration order', 'Diagnostic output should explain that field order is no longer the binding ABI.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-legacy-slot',
      title: 'Diagnostic: legacy [[SlotN]] on bind-group resources is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'binding', 'slot', 'validation'],
      fixtureDir: 'invalid-bindgroup-legacy-slot',
      sourceFile: 'InvalidBindGroupLegacySlot.hpp',
      description: 'Confirms that `[[SlotN]]` is now reserved for shader-class bind-group or render-set parameters and can no longer be used as a bind-group resource binding annotation.',
      validates: [
        'Bind-group resources that still use legacy Slot syntax fail with a non-zero exit code.',
        'The diagnostic explains the Slot-vs-Binding contract split.'
      ],
      watchouts: [
        'This prevents old Metal-only habits from leaking into the cross-backend binding ABI.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses legacy [[SlotN]] syntax', 'Diagnostic output should reject legacy Slot syntax on bind-group resources.');
        await t.expectStepOutputContains('uglc', 'must declare explicit [[BindingN]] attributes', 'Diagnostic output should point users to the required Binding syntax.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-duplicate-binding',
      title: 'Diagnostic: duplicate [[BindingN]] in one bind group is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'binding', 'validation'],
      fixtureDir: 'invalid-bindgroup-duplicate-binding',
      sourceFile: 'InvalidBindGroupDuplicateBinding.hpp',
      description: 'Checks that bind-group resources cannot alias the same binding index, which would otherwise produce backend-specific descriptor collisions.',
      validates: [
        'Duplicate bind-group resource bindings fail with a non-zero exit code.',
        'The diagnostic identifies the conflicting binding index and fields.'
      ],
      watchouts: [
        'This protects the explicit resource-binding ABI from silently collapsing multiple resources onto one descriptor binding.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'reuses [[Binding0]]', 'Diagnostic output should identify the duplicated binding index.');
        await t.expectStepOutputContains('uglc', 'albedoTexture', 'Diagnostic output should identify the first conflicting field.');
        await t.expectStepOutputContains('uglc', 'linearSampler', 'Diagnostic output should identify the second conflicting field.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-binding32',
      title: 'Diagnostic: bind-group resources beyond [[Binding31]] are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'binding', 'validation'],
      fixtureDir: 'invalid-bindgroup-binding32',
      sourceFile: 'InvalidBindGroupBinding32.hpp',
      description: 'Confirms the explicit bind-group resource ABI has a clear upper bound today, so out-of-range bindings fail before any backend sees a partially valid descriptor layout.',
      validates: [
        'Bind-group resources using `[[Binding32]]` fail with a non-zero exit code.',
        'The diagnostic explains the currently supported binding range.'
      ],
      watchouts: [
        'Without this, projects can accidentally depend on unbounded binding indices that different backends may lower inconsistently.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses [[Binding32]]', 'Diagnostic output should identify the out-of-range binding index.');
        await t.expectStepOutputContains('uglc', 'only supports [[Binding0]] through [[Binding31]]', 'Diagnostic output should explain the supported bind-group resource binding range.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-helper-parameter-out',
      title: 'Diagnostic: BindGroup helper parameters cannot use [[OUT]] / [[INOUT]]',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'helpers', 'abi', 'validation'],
      fixtureDir: 'invalid-bindgroup-helper-parameter-out',
      sourceFile: 'InvalidBindGroupHelperParameterOut.hpp',
      description: 'Locks in the helper-ABI rule that `BindGroup<T>` parameters are read-only handle inputs and cannot be declared as `[[OUT]]` or `[[INOUT]]` helper parameters.',
      validates: [
        'Helper functions that annotate a BindGroup parameter as output or inout fail with a non-zero exit code.',
        'The diagnostic explains that bind-group helper parameters must stay input-only.'
      ],
      watchouts: [
        'Without this guard, backend-specific signature generation could silently accept an impossible mutable bind-group ABI on one backend and fail later on another.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses a shader resource handle with [[OUT]] or [[INOUT]]', 'Diagnostic output should explain that bind-group helper parameters cannot use output-style attributes.');
        await t.expectStepOutputContains('uglc', 'can only be input parameters', 'Diagnostic output should explain the input-only bind-group helper ABI requirement.');
      }
    }),
    createFixtureCase({
      id: 'invalid-hlsl-texture-helper-parameter-out',
      title: 'Diagnostic: standalone sampled texture helper parameters cannot use [[OUT]] / [[INOUT]]',
      group: 'diagnostics',
      labels: ['diagnostic', 'hlsl', 'texture', 'sampler', 'helpers', 'abi', 'validation'],
      fixtureDir: 'invalid-hlsl-texture-helper-parameter-out',
      sourceFile: 'InvalidHLSLTextureHelperParameterOut.hpp',
      description: 'Locks in the HLSL helper-ABI rule that standalone sampled texture and sampler parameters are read-only input handles.',
      validates: [
        'Helper functions that annotate a standalone sampled texture parameter as output or inout fail with a non-zero exit code.',
        'The diagnostic explains that sampled texture and sampler helper parameters must stay input-only.'
      ],
      watchouts: [
        'This does not expand support to RWTexture, StructuredBuffer, or RWStructuredBuffer standalone helper parameters.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'sampled texture/sampler', 'Diagnostic output should identify standalone sampled texture or sampler helper parameters.');
        await t.expectStepOutputContains('uglc', '[[OUT]] or [[INOUT]]', 'Diagnostic output should explain that output-style attributes are invalid for sampled texture helper parameters.');
        await t.expectStepOutputContains('uglc', 'input parameters', 'Diagnostic output should explain the input-only sampled texture helper ABI requirement.');
      }
    }),
    createFixtureCase({
      id: 'invalid-host-resource-handle-in-shader',
      title: 'Diagnostic: host-only resource handles cannot be used in shader code',
      group: 'diagnostics',
      labels: ['diagnostic', 'host', 'shader', 'resource', 'validation'],
      fixtureDir: 'invalid-host-resource-handle-in-shader',
      sourceFile: 'InvalidHostResourceHandleInShader.hpp',
      description: 'Confirms that host-only resource records may exist in a translation unit but fail with a DSL diagnostic when shader code declares or passes them.',
      validates: [
        'Shader code that declares a record containing `UGL::Texture` or `UGL::TextureView` fails before backend compiler parsing.',
        'The diagnostic explains that host-only resource handles cannot be used in shader code.'
      ],
      watchouts: [
        'Without this guard, skipped host-only records can still re-enter backend code through local declarations or helper calls and fail as unknown HLSL/MSL types.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'host resource handle is not supported in shader-reachable code', 'Diagnostic output should identify host-only resource handles in shader code.');
        await t.expectStepOutputContains('uglc', 'InvalidHostResourceHandleInShader.hpp', 'Diagnostic output should point back to the invalid fixture source.');
      }
    }),
    createFixtureCase({
      id: 'entry-local-bindgroup-leak-negative',
      title: 'Diagnostic: shader resource handles cannot be namespace-scope variables',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'namespace', 'resource', 'validation'],
      fixtureDir: 'entry-local-bindgroup-leak-negative',
      sourceFile: 'EntryLocalBindGroupLeakNegative.hpp',
      description: 'Confirms a helper cannot reach shader resources through a namespace-scope BindGroup variable instead of receiving the handle from the shader entry or another helper parameter.',
      validates: [
        'Reachable namespace-scope `BindGroup<T>` variables fail during shared shader-reference collection.',
        'The diagnostic tells users to pass resource handles through entry or helper parameters.',
        'The error is emitted before HLSL/MSL backend code reports an undeclared resource.'
      ],
      watchouts: [
        'This keeps entry-local bind-group scope rules backend-independent after namespace reachability was tightened.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR verifier: global/static storage is not supported in shader-reachable code', 'Diagnostic output should reject namespace-scope resource handle storage.');
        await t.expectStepOutputContains('uglc', 'EntryLocalBindGroupLeakNegative.hpp', 'Diagnostic output should point back to the invalid fixture source.');
      }
    }),
    createFixtureCase({
      id: 'invalid-legacy-storage-buffer',
      title: 'Diagnostic: legacy StorageBuffer is rejected with a migration hint',
      group: 'diagnostics',
      labels: ['diagnostic', 'buffer', 'migration', 'validation'],
      fixtureDir: 'invalid-legacy-storage-buffer',
      sourceFile: 'InvalidLegacyStorageBuffer.hpp',
      description: 'Confirms that the removed `UGL::StorageBuffer<T>` spelling fails fast and points users to the new read-only vs read-write buffer split.',
      validates: [
        'Legacy `UGL::StorageBuffer<T>` fails with a non-zero exit code.',
        'The diagnostic tells users to choose between `UGL::StructuredBuffer<T>` and `UGL::RWStructuredBuffer<T>`.'
      ],
      watchouts: [
        'This keeps migration guidance stable after the API split and prevents the compiler from silently accepting the legacy alias again.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGL::StorageBuffer<T> has been removed', 'Diagnostic output should explicitly reject the legacy StorageBuffer spelling.');
        await t.expectStepOutputContains('uglc', 'UGL::StructuredBuffer<T>', 'Diagnostic output should recommend the read-only replacement.');
        await t.expectStepOutputContains('uglc', 'UGL::RWStructuredBuffer<T>', 'Diagnostic output should recommend the read-write replacement.');
      }
    }),
    createFixtureCase({
      id: 'invalid-legacy-atomic-template',
      title: 'Diagnostic: legacy Atomic<T> resource spelling is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'atomic', 'migration', 'validation'],
      fixtureDir: 'invalid-legacy-atomic-template',
      sourceFile: 'InvalidLegacyAtomicTemplate.hpp',
      description: 'Confirms that user-authored DSL can no longer declare resources as `Atomic<T>` and must instead use plain integral storage with atomic builtins.',
      validates: [
        'Legacy `Atomic<T>` resource payloads fail with a non-zero exit code.',
        'The failure protects the HLSL-style DSL surface where atomic layout is inferred from use sites.'
      ],
      watchouts: [
        'This prevents Metal layout spelling from leaking back into user-authored DSL declarations.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'Atomic', 'Diagnostic output should identify the removed Atomic<T> spelling.');
      }
    }),
    createFixtureCase({
      id: 'invalid-structured-buffer-write',
      title: 'Diagnostic: StructuredBuffer rejects writes',
      group: 'diagnostics',
      labels: ['diagnostic', 'buffer', 'readonly', 'validation'],
      fixtureDir: 'invalid-structured-buffer-write',
      sourceFile: 'InvalidStructuredBufferWrite.hpp',
      description: 'Confirms that the new read-only `UGL::StructuredBuffer<T>` surface rejects write attempts before shader code generation continues.',
      validates: [
        'Writing through `UGL::StructuredBuffer<T>` fails with a non-zero exit code.',
        'The diagnostic explains that the indexed element is const-qualified.'
      ],
      watchouts: [
        'This protects the StructuredBuffer/RWStructuredBuffer split from regressing into an accidentally writable read-only buffer API.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', "cannot assign to return value because function 'operator[]' returns a const", 'Diagnostic output should reject writes through read-only StructuredBuffer::operator[].');
        await t.expectStepOutputContains('uglc', 'InvalidStructuredBufferWrite.hpp', 'Diagnostic output should point back to the read-only StructuredBuffer fixture.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-sampled-texture-type',
      title: 'Diagnostic: unsupported sampled texture element type is rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'texture', 'validation'],
      fixtureDir: 'invalid-bindgroup-sampled-texture-type',
      sourceFile: 'InvalidBindGroupSampledTextureType.hpp',
      description: 'Confirms the compiler now fails loudly when a sampled texture bind-group field uses an element type that cannot be mapped to a valid RHI texture sample type.',
      validates: [
        'Unsupported sampled texture element types fail with a non-zero exit code.',
        'The diagnostic identifies the field and the unsupported element type.'
      ],
      watchouts: [
        'Without this, users can get syntactically generated output that is semantically wrong for the backend binding model.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses unsupported sampled texture type "bool"', 'Diagnostic output should name the unsupported sampled texture element type.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-rwtexture-nonformat',
      title: 'Diagnostic: storage textures require TextureFormat template arguments',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'texture', 'storage-texture', 'validation'],
      fixtureDir: 'invalid-bindgroup-rwtexture-nonformat',
      sourceFile: 'InvalidBindGroupRWTextureNonformat.hpp',
      description: 'Confirms read-write storage textures are rejected early when users pass a sampled-type payload like `float4` instead of a `UGL::TextureFormat::*` format tag.',
      validates: [
        'RWTexture2D and RWTexture2DArray require a concrete TextureFormat template argument.',
        'The diagnostic identifies the offending field and the wrong non-format type.'
      ],
      watchouts: [
        'Without this front-end check, the same mistake used to fall through to backend-specific unknown-format failures with much worse context.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'read-write storage textures require a UGL::TextureFormat::* template argument', 'Diagnostic output should explain the storage-texture template contract.');
        await t.expectStepOutputContains('uglc', 'Found "UGL::float4"', 'Diagnostic output should name the non-format template argument.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-rwtexture3d-nonformat',
      title: 'Diagnostic: RWTexture3D requires a TextureFormat template argument',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'texture', 'texture3d', 'storage-texture', 'validation'],
      fixtureDir: 'invalid-bindgroup-rwtexture3d-nonformat',
      sourceFile: 'InvalidBindGroupRWTexture3DNonformat.hpp',
      description: 'Confirms `RWTexture3D<T>` follows the same storage-texture contract as 2D storage textures and rejects sampled vector payload types.',
      validates: [
        'RWTexture3D requires a concrete TextureFormat template argument.',
        'The diagnostic identifies the offending non-format type.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'read-write storage textures require a UGL::TextureFormat::* template argument', 'Diagnostic output should explain the RWTexture3D template contract.');
        await t.expectStepOutputContains('uglc', 'Found "UGL::float4"', 'Diagnostic output should name the non-format template argument.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-rwtexture-depth-format',
      title: 'Diagnostic: depth formats are rejected for read-write storage textures',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'texture', 'storage-texture', 'depth'],
      fixtureDir: 'invalid-bindgroup-rwtexture-depth-format',
      sourceFile: 'InvalidBindGroupRWTextureDepthFormat.hpp',
      description: 'Verifies depth formats fail fast on `RWTexture2D<T>` because depth textures are sampled-only in the current DSL/backend contract.',
      validates: [
        'Depth formats cannot be used as read-write storage textures.',
        'The diagnostic identifies both the format and the offending field.'
      ],
      watchouts: [
        'This prevents depth textures from drifting into generated HLSL/MSL storage-texture declarations that backends cannot legally compile.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses storage texture format "UGL::TextureFormat::Depth32Float"', 'Diagnostic output should identify the rejected depth format.');
        await t.expectStepOutputContains('uglc', 'depth formats are read-only sampled textures', 'Diagnostic output should explain why depth formats are invalid for RW storage textures.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-rwtexture3d-depth-format',
      title: 'Diagnostic: depth formats are rejected for RWTexture3D',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'texture', 'texture3d', 'storage-texture', 'depth'],
      fixtureDir: 'invalid-bindgroup-rwtexture3d-depth-format',
      sourceFile: 'InvalidBindGroupRWTexture3DDepthFormat.hpp',
      description: 'Verifies depth formats fail fast on `RWTexture3D<T>` because depth textures are sampled-only in the current DSL/backend contract.',
      validates: [
        'Depth formats cannot be used as 3D read-write storage textures.',
        'The diagnostic identifies both the format and the offending field.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses storage texture format "UGL::TextureFormat::Depth32Float"', 'Diagnostic output should identify the rejected depth format.');
        await t.expectStepOutputContains('uglc', 'depth formats are read-only sampled textures', 'Diagnostic output should explain why depth formats are invalid for RWTexture3D.');
      }
    }),
    createFixtureCase({
      id: 'invalid-bindgroup-rwtexture3d-astc4x4',
      title: 'Diagnostic: ASTC4x4Unorm is rejected for RWTexture3D storage textures',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'texture', 'texture3d', 'storage-texture', 'astc'],
      fixtureDir: 'invalid-bindgroup-rwtexture3d-astc4x4',
      sourceFile: 'InvalidBindGroupRWTexture3DASTC4x4.hpp',
      description: 'Verifies ASTC4x4Unorm stays sampled-only and cannot be used as a read-write storage texture format.',
      validates: [
        'Compressed ASTC textures cannot lower to RWTexture3D storage declarations.',
        'The diagnostic identifies ASTC4x4Unorm as an unsupported storage texture format.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses unsupported storage texture format "UGL::TextureFormat::ASTC4x4Unorm"', 'Diagnostic output should identify the rejected compressed format.');
        await t.expectStepOutputContains('uglc', 'valid MSL lowering and an explicit Vulkan image format lowering', 'Diagnostic output should explain the storage texture lowering contract.');
      }
    }),
    createFixtureCase({
      id: 'invalid-uniform-buffer-resource-member',
      title: 'Diagnostic: UniformBuffer element types cannot hide nested shader resources',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'buffer', 'uniform-buffer', 'validation'],
      fixtureDir: 'invalid-uniform-buffer-resource-member',
      sourceFile: 'InvalidUniformBufferResourceMember.hpp',
      description: 'Confirms UniformBuffer payload validation now recursively rejects nested textures/samplers instead of letting illegal resource members hide inside user-defined structs.',
      validates: [
        'UniformBuffer payload types may only contain plain shader data.',
        'The diagnostic reports the nested member path that introduced the hidden resource.'
      ],
      watchouts: [
        'Without recursive payload validation, nested resource handles can silently slip into shader buffer layouts and only explode much later in backend codegen.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses UniformBuffer element type "InvalidUniformBufferResourceMemberPayload"', 'Diagnostic output should identify the invalid UniformBuffer payload type.');
        await t.expectStepOutputContains('uglc', 'member path "textures.albedo"', 'Diagnostic output should name the nested illegal resource field path.');
        await t.expectStepOutputContains('uglc', 'Nested textures, samplers, bind groups, render sets, and host resource handles are not allowed', 'Diagnostic output should explain the buffer-payload restriction.');
      }
    }),
    createFixtureCase({
      id: 'invalid-shader-resource-behavior-structured-buffer',
      title: 'Diagnostic: shader-resource behavior records cannot enter StructuredBuffer layouts',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'buffer', 'structured-buffer', 'resource', 'behavior', 'layout'],
      fixtureDir: 'invalid-shader-resource-behavior-structured-buffer',
      sourceFile: 'InvalidShaderResourceBehaviorStructuredBuffer.hpp',
      description: 'Confirms shader-only behavior records that store resource handles are rejected when used as ordinary StructuredBuffer element layouts.',
      validates: [
        'StructuredBuffer element types may only contain plain shader data.',
        'A behavior record with a Texture2D field cannot be treated as a value record just because it is reachable from shader code.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'uses StructuredBuffer element type "InvalidShaderResourceBehaviorStructuredBufferElement"', 'Diagnostic output should identify the invalid StructuredBuffer payload type.');
        await t.expectStepOutputContains('uglc', 'member path "texture"', 'Diagnostic output should name the resource field that entered the layout.');
        await t.expectStepOutputContains('uglc', 'Nested textures, samplers, bind groups, render sets, and host resource handles are not allowed', 'Diagnostic output should explain that buffer payloads must be plain data.');
      }
    }),
    createFixtureCase({
      id: 'invalid-hlsl-uniform-array-layout',
      title: 'Diagnostic: HLSL uniform-buffer scalar arrays must match constant-buffer layout',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'uniform-buffer', 'hlsl', 'layout'],
      fixtureDir: 'invalid-hlsl-uniform-array-layout',
      sourceFile: 'InvalidHLSLUniformArrayLayout.hpp',
      description: 'Verifies the HLSL backend now rejects UniformBuffer payloads whose C++ array stride does not match HLSL constant-buffer packing, instead of silently shifting later member offsets.',
      validates: [
        'Scalar arrays inside UniformBuffer payloads fail fast when HLSL constant-buffer stride becomes 16 bytes per element.',
        'The diagnostic names the offending member path and reports the array-stride mismatch directly.'
      ],
      watchouts: [
        'This locks down the exact `float pad[3]` class of bug that previously zeroed later Vulkan/HLSL cbuffer members without breaking unrelated objects.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR SPIR-V validator', 'Diagnostic output should reject uniform arrays violating Vulkan std140 stride layout.');
        await t.expectStepOutputContains('uglc', 'decorated as Block', 'Diagnostic output should identify the invalid uniform block layout.');
      }
    }),
    createFixtureCase({
      id: 'invalid-msl-uniform-float3-layout',
      title: 'Diagnostic: MSL uniform-buffer float3 layout must match host struct layout',
      group: 'diagnostics',
      labels: ['diagnostic', 'bindgroup', 'uniform-buffer', 'msl', 'layout'],
      fixtureDir: 'invalid-msl-uniform-float3-layout',
      sourceFile: 'InvalidMSLUniformFloat3Layout.hpp',
      description: 'Verifies the Metal backend now rejects UniformBuffer payloads whose `float3` member layout diverges from the host struct layout instead of relying on a generated assert or silently misreading later fields.',
      validates: [
        'UniformBuffer payloads with `float3` in a struct fail fast when Metal expands the member to a four-component slot.',
        'The diagnostic points to the concrete member path whose size/offset no longer matches the host layout.'
      ],
      watchouts: [
        'Without this, Metal could still appear to compile while reading a different byte layout than the host-side DSL struct.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'MSL/Metal UniformBuffer buffer layout mismatch', 'Diagnostic output should identify the Metal backend layout failure.');
        await t.expectStepOutputContains('uglc', 'member path "direction"', 'Diagnostic output should identify the float3 member that expanded.');
        await t.expectStepOutputContains('uglc', 'size', 'Diagnostic output should report the member size mismatch explicitly.');
      }
    }),
    createFixtureCase({
      id: 'invalid-compute-slot8',
      title: 'Diagnostic: compute bind groups beyond the Metal SlotN limit are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'bindgroup', 'slot', 'metal'],
      fixtureDir: 'invalid-compute-slot8',
      sourceFile: 'InvalidComputeSlot8.hpp',
      description: 'Confirms the compiler rejects a ninth compute bind-group parameter before code generation falls through to a later Metal shader-module failure.',
      validates: [
        'Compute classes fail fast when a bind-group parameter exceeds the supported Slot range.',
        'The diagnostic names the offending class and explains that only [[Slot0]] through [[Slot7]] are supported.',
        'The failure happens during UGLC code generation instead of at runtime shader compilation.'
      ],
      watchouts: [
        'This specifically locks down the renderer-team complaint where [[Slot8]] was accepted, but the generated Metal entry still referenced a bind group that the backend could not bind.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', "unknown attribute 'Slot8'", 'Diagnostic output should reject overflowing [[Slot8]] attribute.');
        await t.expectStepOutputContains('uglc', 'InvalidComputeSlot8.hpp', 'Diagnostic output should identify the offending compute fixture.');
      }
    }),
    createFixtureCase({
      id: 'render-slot7-vertex-input',
      title: 'Bind groups: render Slot7 with vertex input maps to the fixed Metal buffer table',
      group: 'uglir',
      labels: ['render', 'bindgroup', 'slot', 'metal', 'positive'],
      fixtureDir: 'render-slot7-vertex-input',
      sourceFile: 'RenderSlot7VertexInput.hpp', uglcArgs: ['--shader-pipeline=uglir'],
      description: 'Confirms a render class with a [[VertexInput0]] entry and a [[Slot7]] bind group binds the group at the fixed Metal buffer(7).',
      validates: [
        'Render bind groups map directly to Metal buffer(groupIndex) regardless of vertex-input usage.',
        '[[Slot7]] remains valid with a vertex input because bind groups no longer shift after vertex buffer slots.'
      ],
      verify: async (t) => {
        await t.expectFileContains('msl/RenderSlot7Pass__fragment.msl', '[[buffer(7)]]',
          'The fragment MSL binds the Slot7 bind group at the fixed Metal buffer(7).');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-missing-vertex',
      title: 'Diagnostic: render classes without a vertex entry fail with a clear error',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'entry', 'validation'],
      fixtureDir: 'invalid-render-missing-vertex',
      sourceFile: 'InvalidRenderMissingVertex.hpp',
      description: 'Confirms the compiler reports a readable DSL error when a render class reaches code generation without defining its required `vertex(...)` shader entry.',
      validates: [
        'Missing render shader entry points fail with a non-zero exit code.',
        'The diagnostic names the render class and the missing required method.'
      ],
      watchouts: [
        'Without this guard, downstream shader code generation could dereference null state and crash instead of producing a user-facing error.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'render shader class "InvalidRenderMissingVertexPass" is missing', 'Diagnostic output should explain the missing render entry.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-missing-create',
      title: 'Diagnostic: render classes without constructor/create fail clearly',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'constructor', 'validation'],
      fixtureDir: 'invalid-render-missing-create',
      sourceFile: 'InvalidRenderMissingCreate.hpp',
      description: 'Confirms render classes now fail fast when the DSL class never defines its required constructor/create entry instead of crashing later while generating the host wrapper.',
      validates: [
        'Render classes must define a constructor/create method.',
        'The diagnostic names the offending render class and the missing method contract.'
      ],
      watchouts: [
        'Without this guard, later code paths could dereference a null create function while building the generated host pipeline wrapper.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'RenderClass "InvalidRenderMissingCreatePass" is missing required constructor method "create(...)"', 'Diagnostic output should explain the missing render constructor/create method.');
      }
    }),
    createFixtureCase({
      id: 'invalid-compute-missing-create',
      title: 'Diagnostic: compute classes without constructor/create fail clearly',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'constructor', 'validation'],
      fixtureDir: 'invalid-compute-missing-create',
      sourceFile: 'InvalidComputeMissingCreate.hpp',
      description: 'Confirms compute classes now fail fast when they omit the required constructor/create surface instead of crashing during wrapper generation.',
      validates: [
        'Compute classes must define a constructor/create method.',
        'The diagnostic names the offending compute class and the missing method contract.'
      ],
      watchouts: [
        'This protects the compute path from the same null-create crash class as render and bind-group generation.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'ComputeClass "InvalidComputeMissingCreatePass" is missing required constructor method "create(...)"', 'Diagnostic output should explain the missing compute constructor/create method.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-duplicate-slot',
      title: 'Diagnostic: duplicate render [[SlotN]] parameters are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'bindgroup', 'slot', 'validation'],
      fixtureDir: 'invalid-render-duplicate-slot',
      sourceFile: 'InvalidRenderDuplicateSlot.hpp',
      description: 'Checks that two render bind-group parameters cannot alias the same Slot index, which would otherwise collapse distinct resources onto one backend bind-group slot.',
      validates: [
        'Duplicate render Slot indices fail with a non-zero exit code.',
        'The diagnostic identifies the duplicated Slot index and conflicting parameters.'
      ],
      watchouts: [
        'This prevents silent bind-group aliasing before pipeline layouts or shader entry signatures are emitted.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'duplicate resource binding', 'Diagnostic output should identify the duplicated Slot binding.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-set-texture-count-zero',
      title: 'Diagnostic: RenderSet texture components require MaxResourceCount > 0',
      group: 'diagnostics',
      labels: ['diagnostic', 'render-set', 'texture', 'validation'],
      fixtureDir: 'invalid-render-set-texture-count-zero',
      sourceFile: 'InvalidRenderSetTextureCountZero.hpp',
      description: 'Verifies that RenderSet texture components now reject zero-sized MaxResourceCount values before any backend tries to expand invalid bindless resource arrays.',
      validates: [
        'TextureComponent MaxResourceCount must be greater than zero.',
        'The diagnostic names the offending RenderSet field.'
      ],
      watchouts: [
        'A zero-sized bindless expansion is always invalid and used to slip into later backend code paths.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'texture component field "albedo" requires MaxResourceCount to be greater than 0', 'Diagnostic output should explain the zero-count RenderSet texture restriction.');
      }
    }),
    createFixtureCase({
      id: 'invalid-duplicate-varying-attribute',
      title: 'Diagnostic: duplicate render varying [[AttributeN]] are rejected',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'varying', 'validation'],
      fixtureDir: 'invalid-duplicate-varying-attribute',
      sourceFile: 'InvalidDuplicateVaryingAttribute.hpp',
      description: 'Verifies that render varying records cannot alias two fields onto the same explicit Attribute location.',
      validates: [
        'Duplicate varying Attribute locations fail before backend shader emission.',
        'The diagnostic names the duplicated Attribute index and both conflicting fields.'
      ],
      watchouts: [
        'This keeps vertex-to-fragment ABI mismatches from turning into opaque backend semantic collisions.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLIR SPIR-V validator', 'Diagnostic output should reject duplicated varying Attribute locations.');
        await t.expectStepOutputContains('uglc', 'VUID-StandaloneSpirv-OpEntryPoint', 'Diagnostic output should report the duplicate location validation error.');
      }
    }),
    createFixtureCase({
      id: 'invalid-missing-position',
      title: 'Diagnostic: vertex outputs must declare [[Position]] exactly once',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'vertex', 'validation'],
      fixtureDir: 'invalid-missing-position',
      sourceFile: 'InvalidMissingPosition.hpp',
      description: 'Checks that render vertex output records fail fast when they omit the required Position semantic entirely.',
      validates: [
        'Vertex outputs must declare exactly one [[Position]] field.',
        'The diagnostic names the offending vertex output record.'
      ],
      watchouts: [
        'Without this guard, Metal clip-space correction and backend ABI generation both become unreliable.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'MSL vertex output record "InvalidMissingPositionVertexOutput" is missing', 'Diagnostic output should explain the missing vertex Position requirement.');
      }
    }),
    createFixtureCase({
      id: 'invalid-render-entity-in-fragment',
      title: 'Diagnostic: [[RenderEntityID]] is rejected outside vertex shaders',
      group: 'diagnostics',
      labels: ['diagnostic', 'render', 'builtin', 'validation'],
      fixtureDir: 'invalid-render-entity-in-fragment',
      sourceFile: 'InvalidRenderEntityInFragment.hpp',
      description: 'Ensures RenderEntity-derived entry parameters cannot silently leak into fragment shaders, where the current ABI contract does not define them.',
      validates: [
        'RenderEntity builtin parameters are restricted to vertex shaders.',
        'The diagnostic names the offending parameter and stage restriction.'
      ],
      watchouts: [
        'This prevents later backend entry-signature generation from fabricating invalid instance-derived semantics in fragment stages.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'DrawEntity entry parameters require command-parameter', 'Diagnostic output should reject RenderEntity builtins in fragment shaders without draw-entity command params.');
        await t.expectStepOutputContains('uglc', 'InvalidRenderEntityInFragment.hpp', 'Diagnostic output should point back to the invalid fragment RenderEntity fixture.');
      }
    }),
    createFixtureCase({
      id: 'invalid-framebuffer-unsupported-field',
      title: 'Diagnostic: framebuffer fields must be attachment types',
      group: 'diagnostics',
      labels: ['diagnostic', 'framebuffer', 'render-target', 'validation'],
      fixtureDir: 'invalid-framebuffer-unsupported-field',
      sourceFile: 'InvalidFrameBufferUnsupportedField.hpp',
      description: 'Confirms framebuffer records now reject arbitrary plain fields instead of silently dropping them from generated render-pass descriptors.',
      validates: [
        'Framebuffer fields must be declared as attachment wrapper types.',
        'The diagnostic names the invalid field type.'
      ],
      watchouts: [
        'Without this, users can believe a fragment output field participates in the render pass even though codegen ignores it.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'must be declared as UGL::ColorAttachment<Format>, UGL::DepthStencilAttachment<Format>, UGL::PixelLocalColorAttachment<Format, ...>, or UGL::PixelLocalDepthAttachment<Format, ...>', 'Diagnostic output should explain the framebuffer attachment-type contract.');
        await t.expectStepOutputContains('uglc', 'float4', 'Diagnostic output should identify the unsupported framebuffer field type.');
      }
    }),
    createFixtureCase({
      id: 'invalid-framebuffer-astc4x4',
      title: 'Diagnostic: ASTC4x4Unorm is rejected as a framebuffer attachment',
      group: 'diagnostics',
      labels: ['diagnostic', 'framebuffer', 'render-target', 'texture', 'astc'],
      fixtureDir: 'invalid-framebuffer-astc4x4',
      sourceFile: 'InvalidFrameBufferASTC4x4.hpp',
      description: 'Verifies ASTC4x4Unorm remains a sampled compressed texture format and cannot be used as a color attachment.',
      validates: [
        'Compressed ASTC textures cannot lower to framebuffer attachment return types.',
        'The diagnostic explains that the format cannot be used as a framebuffer or color attachment format.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', "no viable overloaded '='", 'Diagnostic output should reject ASTC framebuffer color attachment assignment.');
        await t.expectStepOutputContains('uglc', 'InvalidFrameBufferASTC4x4.hpp', 'Diagnostic output should point back to the ASTC framebuffer fixture.');
      }
    }),
    createFixtureCase({
      id: 'invalid-missing-source-file',
      title: 'Diagnostic: missing source files fail before discovery starts',
      group: 'diagnostics',
      labels: ['diagnostic', 'frontend', 'cli', 'validation'],
      fixtureDir: 'invalid-missing-source-file',
      sourceFile: 'MissingSource.hpp',
      description: 'Verifies the CLI now rejects a missing `-s` source file up front instead of falling through into discovery/codegen setup.',
      validates: [
        'UGLC exits with a non-zero status when the requested source file does not exist.',
        'The diagnostic is emitted as a stable front-end configuration error.'
      ],
      watchouts: [
        'This keeps obvious invocation mistakes from surfacing later as empty discovery or unrelated parser failures.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLC: error: Source file does not exist:', 'Diagnostic output should explain that the requested source path is missing.');
        await t.expectStepOutputContains('uglc', 'MissingSource.hpp', 'Diagnostic output should include the missing source file path.');
      }
    }),
    createFixtureCase({
      id: 'invalid-missing-include-path',
      title: 'Diagnostic: missing include search paths fail before discovery starts',
      group: 'diagnostics',
      labels: ['diagnostic', 'frontend', 'cli', 'validation'],
      fixtureDir: 'invalid-missing-include-path',
      sourceFile: 'InvalidMissingIncludePath.hpp',
      extraIncludeDirs: [
        path.join(sourceDir, 'tests', 'uglc', 'fixtures', 'invalid-missing-include-path', 'MissingIncludeDir')
      ],
      description: 'Verifies the CLI now rejects nonexistent `-I` include directories before running the single-header discovery pass.',
      validates: [
        'UGLC exits with a non-zero status when any configured include search path does not exist.',
        'The diagnostic is emitted as a stable front-end configuration error.'
      ],
      watchouts: [
        'This keeps typos in include path wiring from surfacing later as missing local headers or empty discovery noise.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'UGLC: error: Include path does not exist:', 'Diagnostic output should explain that one of the requested include directories is missing.');
        await t.expectStepOutputContains('uglc', 'MissingIncludeDir', 'Diagnostic output should include the missing include directory path.');
      }
    }),
    createFixtureCase({
      id: 'invalid-local-include-missing',
      title: 'Diagnostic: missing quoted local includes fail clearly',
      group: 'diagnostics',
      labels: ['diagnostic', 'include', 'frontend', 'validation'],
      fixtureDir: 'invalid-local-include-missing',
      sourceFile: 'InvalidLocalIncludeMissing.hpp',
      description: 'Verifies the single-header discovery pass no longer treats missing quoted project includes like external system headers and instead fails with a direct configuration error.',
      validates: [
        'Missing quoted local includes fail with a non-zero exit code.',
        'The diagnostic names both the missing include and the source file that referenced it.'
      ],
      watchouts: [
        'This keeps include-path mistakes from being misdiagnosed later as missing DSL types or parser failures.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'Unable to resolve local include "MissingLocalHeader.hpp"', 'Diagnostic output should identify the missing quoted include.');
        await t.expectStepOutputContains('uglc', 'InvalidLocalIncludeMissing.hpp', 'Diagnostic output should identify the referencing source file.');
      }
    }),
    createFixtureCase({
      id: 'invalid-local-include-non-hpp',
      title: 'Diagnostic: quoted local .h includes are treated as project headers too',
      group: 'diagnostics',
      labels: ['diagnostic', 'include', 'frontend', 'validation'],
      fixtureDir: 'invalid-local-include-non-hpp',
      sourceFile: 'InvalidLocalIncludeNonHpp.hpp',
      description: 'Verifies quoted project includes no longer special-case `.hpp` and now fail fast even when the missing header uses a `.h` suffix.',
      validates: [
        'Missing quoted local `.h` includes fail with a non-zero exit code.',
        'The diagnostic keeps the same local-include wording and includes the include chain.'
      ],
      watchouts: [
        'Without this, a misspelled local `.h` include could be silently reclassified as an external header and only fail much later with misleading parser errors.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'Unable to resolve local include "MissingLocalHeader.h"', 'Diagnostic output should identify the missing quoted .h include.');
        await t.expectStepOutputContains('uglc', 'Include chain:', 'Diagnostic output should include the local include chain context.');
      }
    }),
    createFixtureCase({
      id: 'invalid-compute-unannotated-param',
      title: 'Diagnostic: compute entry parameters must declare explicit builtins',
      group: 'diagnostics',
      labels: ['diagnostic', 'compute', 'entry', 'validation'],
      fixtureDir: 'invalid-compute-unannotated-param',
      sourceFile: 'InvalidComputeUnannotatedParam.hpp',
      description: 'Confirms compute entries no longer auto-upgrade unannotated parameters into implicit stage inputs, which is invalid for Metal compute entry signatures.',
      validates: [
        'Compute entry parameters must use explicit builtin annotations.',
        'The diagnostic explains that implicit stage_in lowering is not available in compute.'
      ],
      watchouts: [
        'Without this, malformed compute signatures can make it all the way to backend entry generation before failing with much less readable errors.'
      ],
      expectedExitCode: 1,
      verify: async (t) => {
        await t.expectStepOutputContains('uglc', 'error:', 'Diagnostic output should reject unannotated compute shader parameters.');
        await t.expectStepOutputContains('uglc', 'InvalidComputeUnannotatedParam.hpp', 'Diagnostic output should point back to the unannotated compute parameter fixture.');
      }
    }),
    createHarnessCase({
      id: 'app-support-regressions',
      title: 'White-box: shared result aggregation and output failures stay observable',
      group: 'whitebox',
      labels: ['whitebox', 'output', 'aggregation', 'regression'],
      sourceFile: 'app_support_regressions.cpp',
      runArgs: ({ profile }) => [
        '--uglc',
        profile.uglcExecutable,
        '--ugl-headers',
        profile.uglHeadersDir
      ],
      description: 'Exercises the app-level helpers behind the multithreaded driver so duplicate generated keys overwrite with a warning and output-path failures produce a non-zero process result.',
      validates: [
        'Duplicate generated keys overwrite stale content instead of being silently ignored.',
        'Duplicate overwrites emit a readable warning for investigation.',
        'Output-directory and file-write failures stay observable through boolean helpers and a failing UGLC exit code.'
      ],
      watchouts: [
        'These are driver-level regressions; they are easy to miss if we only inspect generated shader text and never probe the app support layer directly.'
      ],
      verify: async (t) => {
        await t.expectStepOutputContains('run', 'shared_results_overwrite_ok', 'Harness should confirm duplicate generated keys overwrite stale content.');
        await t.expectStepOutputContains('run', 'write_result_success_ok', 'Harness should confirm successful writes still work.');
        await t.expectStepOutputContains('run', 'write_result_failure_ok', 'Harness should confirm failing writes return false.');
        await t.expectStepOutputContains('run', 'uglc_output_failure_exit_ok', 'Harness should confirm UGLC exits non-zero when the output path is invalid.');
      }
    }),
    createHarnessCase({
      id: 'msl-safety-regressions',
      title: 'White-box: MSL format mappings stay stable',
      group: 'whitebox',
      labels: ['whitebox', 'msl', 'format'],
      sourceFile: 'msl_safety_regressions.cpp',
      description: 'Runs direct host-side checks against the MSL type convertor so confirmed format-mapping bugs cannot silently return.',
      validates: [
        '`RG8Sint` framebuffer output types stay mapped to `short2`.',
        'Integer texture scalar categories remain available for the texture-object path.',
        'Exact format-key lookup keeps sRGB and integer formats on stable explicit rows.'
      ],
      watchouts: [
        'This is the narrowest way to lock down the exact helper-layer contracts behind S1-15 without depending on full shader generation.'
      ],
      verify: async (t) => {
        await t.expectStepOutputContains('run', 'msl_format_mapping_ok', 'Harness should confirm the MSL format mapping regression is fixed.');
      }
    }),
    createHarnessCase({
      id: 'space-manager-regressions',
      title: 'White-box: SpaceManager indentation depth stays saturated at zero',
      group: 'whitebox',
      labels: ['whitebox', 'indentation', 'space-manager', 'regression'],
      sourceFile: 'space_manager_regressions.cpp',
      extraSources: ['UGLC/Source/CodeGen/SpaceManager.cpp'],
      description: 'Compiles and runs a tiny host-side harness that exercises repeated enter/quit calls so indentation depth cannot underflow and poison later code emission.',
      validates: [
        'Calling `quit()` at depth zero no longer produces a negative indentation state.',
        'A later `enter()` still restores the expected single indent after an underflow attempt.',
        'Balanced enter/quit sequences still return to zero indentation.'
      ],
      watchouts: [
        'This is a low-level emitter invariant; if it regresses, later generated code can become hard to inspect even when semantics are otherwise correct.'
      ],
      verify: async (t) => {
        await t.expectStepOutputContains('run', 'space_manager_underflow_guard_ok', 'Harness should confirm SpaceManager no longer underflows below zero indentation.');
      }
    }),
    createHarnessCase({
      id: 'single-header-state-reset',
      title: 'White-box: SingleHeaderGenerator state resets between runs',
      group: 'whitebox',
      labels: ['whitebox', 'single-header', 'state', 'regression'],
      sourceFile: 'single_header_state_reset.cpp',
      description: 'Compiles and runs a tiny host-side harness that reuses one `SingleHeaderGenerator` instance across two different inputs to verify state is fully reset.',
      validates: [
        'The include-path list is reset on `init(...)`.',
        'In-memory file cache and raw/export state are cleared on `create(...)`.',
        'A second run does not leak content from the first run.',
        'Local includes after a shader-artifact raw string still get expanded.'
      ],
      watchouts: [
        'This is a pure host-side regression that the black-box UGLC executable path would not expose on its own.'
      ],
      verify: async (t) => {
        await t.expectStepOutputContains('run', 'single_header_cache_lookup_ok', 'Harness should confirm canonical cache lookups hit the in-memory file map.');
        await t.expectStepOutputContains('run', 'single_header_reuse_ok', 'Harness should report that state reset behaved correctly.');
        await t.expectStepOutputContains('run', 'single_header_raw_string_close_ok', 'Harness should confirm raw strings that close with a trailing comma do not stop later include expansion.');
      }
    }),
    createHarnessCase({
      id: 'single-header-include-paths',
      title: 'White-box: canonical include identity preserves ambiguity checks',
      group: 'whitebox',
      labels: ['whitebox', 'single-header', 'include-path', 'regression'],
      sourceFile: 'single_header_include_paths.cpp',
      description: 'Resolves relative, absolute and symbolic-link aliases of a dependency while rejecting genuinely different include candidates.',
      validates: [
        'Dot and parent components do not cause false include conflicts.',
        'Absolute paths and symbolic links use the same canonical file identity.',
        'Dependencies outside the declared DSL roots remain external includes.',
        'Repeated aliases expand a DSL dependency only once.',
        'Different files with the same include name still fail.'
      ],
      /** Checks each independent include-resolution scenario completed successfully. */
      verify: async (t) => {
        for (const marker of [
          'plain_include_ok', 'dot_include_ok', 'parent_dsl_include_ok',
          'external_include_preserved_ok', 'canonical_absolute_include_ok',
          'absolute_alias_include_ok', 'symlink_include_ok',
          'duplicate_alias_expanded_once_ok', 'distinct_files_rejected_ok'
        ]) {
          await t.expectStepOutputContains('run', marker, `Include-resolution scenario: ${marker}`);
        }
      }
    }),
    ...[
      createFixtureCase({
        id: 'experimental-uglir-excluded-hull-domain',
        title: 'Experimental UGLIR: excluded Hull and Domain stages are explicitly rejected',
        group: 'uglir', labels: ['uglir', 'uglir', 'diagnostic', 'stage'],
        fixtureDir: 'experimental-uglir-excluded-stages', sourceFile: 'ExcludedStages.hpp',
        uglcArgs: ['--shader-pipeline=uglir'], expectedExitCode: 1,
        description: 'Keeps the user-excluded stages out of the experimental path without falling back to Legacy.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'unsupported method "hull"', 'Hull must be rejected explicitly.');
          await t.expectStepOutputContains('uglc', 'unsupported method "domain"', 'Domain must be rejected explicitly.');
          await t.expectArtifactNotExists('generate_result.hpp', 'Excluded stages must not publish a fallback artifact.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-unoptimized-evaluation-semantics',
        title: 'Experimental UGLIR: explicitly deliver validated unoptimized SPIR-V',
        group: 'uglir', labels: ['uglir', 'uglir', 'evaluation', 'spirv', 'unoptimized'],
        fixtureDir: '../../rhi_cases', sourceFile: 'EvaluationSemantics.hpp',
        uglcArgs: ['--shader-pipeline=uglir', '--no-spirv-optimization'],
        description: 'Compiles the GPU evaluation corpus without SPIR-V optimization and checks the actual delivered words.',
        verify: async (t) => {
          const raw = await t.readArtifact('spv/EvaluationSemanticsPass.raw.spv.txt');
          const delivered = await t.readArtifact('spv/EvaluationSemanticsPass.spv.txt');
          t.recordCheck('The unoptimized final module must equal the validated raw writer output.', raw === delivered && raw.length > 0);
          const compilation = JSON.parse(await t.readArtifact('shader-compilation.json'));
          t.recordCheck('Unoptimized delivery must be recorded explicitly.', compilation.spirvOptimization === 'disabled');
          await t.expectArtifactNotExists('hlsl', 'Disabling optimization must not enable HLSL fallback.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-buffer-layout-semantics',
        title: 'Experimental UGLIR: half storage, nested arrays, and non-square matrix layout',
        group: 'uglir', labels: ['uglir', 'uglir', 'layout', 'half', 'spirv'],
        fixtureDir: '../../rhi_cases', sourceFile: 'BufferLayoutSemantics.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        description: 'Compiles the accepted host-layout corpus shared with GPU readback tests.',
        verify: async (t) => {
          await t.expectArtifactExists('generate_result.hpp', 'Both direct emitters must accept the layout.');
          await t.expectFileContains('spv/BufferLayoutPass.spvasm', 'StorageBuffer16BitAccess', 'Half storage must declare its own capability.');
          await t.expectFileContains('spv/BufferLayoutPass.spvasm', 'UniformAndStorageBuffer16BitAccess', 'Half uniform storage must declare its own capability.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-failure-invalidates-stale-artifacts',
        title: 'Experimental UGLIR: failed compilation invalidates stale shader artifacts',
        group: 'uglir', labels: ['uglir', 'uglir', 'diagnostic', 'artifacts'],
        fixtureDir: 'experimental-uglir-invalid-raw-pointer', sourceFile: 'ExperimentalUGLIRInvalidRawPointer.hpp',
        uglcArgs: ['--shader-pipeline=uglir'], expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success', 'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.json': '{}', 'spv/stale.spvasm': 'stale binary',
          'msl/stale.msl': 'stale source', 'hlsl/stale.hlsl': 'stale fallback',
          'unrelated.txt': 'preserved'
        },
        description: 'Seeds previous output before a rejected source invocation to test failure publication behavior.',
        verify: async (t) => {
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'spv', 'msl', 'hlsl']) {
            await t.expectArtifactNotExists(artifact, 'A failed experiment must invalidate ' + artifact);
          }
          await t.expectFileContains('unrelated.txt', 'preserved', 'Unrelated files must survive artifact invalidation.');
          await t.expectStepOutputContains('uglc', 'UGLIR verifier:', 'The failure must identify the experimental source verifier.');
        }
      }),
      createFixtureCase({
        id: 'uglc-default-skips-debug-artifacts',
        title: 'UGLC default invocation skips debug artifacts unless --dump-debug-artifacts is passed',
        group: 'uglir', labels: ['uglir', 'cli', 'debug-artifacts'],
        fixtureDir: 'compute-basic', sourceFile: 'ComputeBasic.hpp',
        skipDebugArtifacts: true,
        uglcArgs: ['--shader-pipeline=uglir'],
        description: 'Confirms default UGLC runs skip writing uglir/, msl/, and spv/ debug artifacts.',
        verify: async (t) => {
          await t.expectArtifactExists('generate_result.hpp', 'Default run should still generate host artifacts.');
          await t.expectArtifactExists('exports.hpp', 'Default run should still generate exports.');
          await t.expectArtifactExists('shader-compilation.json', 'Default run should still write compilation manifest.');
          await t.expectArtifactNotExists('uglir', 'Default run should not write uglir debug directory.');
          await t.expectArtifactNotExists('msl', 'Default run should not write msl debug directory.');
          await t.expectArtifactNotExists('spv', 'Default run should not write spv debug directory.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-evaluation-semantics',
        title: 'Experimental UGLIR: evaluation semantics reach both direct emitters',
        group: 'uglir', labels: ['uglir', 'uglir', 'evaluation', 'msl', 'spirv'],
        fixtureDir: '../../rhi_cases', sourceFile: 'EvaluationSemantics.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        description: 'Compiles the same dynamic evaluation corpus used by the Metal and Vulkan GPU readback tests.',
        verify: async (t) => {
          await t.expectArtifactExists('generate_result.hpp', 'Both direct emitters must succeed.');
          await t.expectArtifactNotExists('hlsl', 'The direct path must not use HLSL/DXC fallback.');
          await t.expectFileContains('uglir/EvaluationSemanticsPass.uglir.txt', ' postfix ', 'IR must preserve postfix evaluation.');
          await t.expectFileContains('spv/EvaluationSemanticsPass.raw.spvasm', 'OpSelectionMerge', 'Conditional operands must have structured control flow.');
          await t.expectArtifactExists('spv/EvaluationSemanticsPass.spvasm', 'The validated final SPIR-V must be available.');
          const compilation = JSON.parse(await t.readArtifact('shader-compilation.json'));
          t.recordCheck('Provenance must identify the UGLIR path and toolchains.', !("experimental" in compilation) &&
            compilation.pipeline === 'UGLIR' && compilation.defaultPipeline === 'UGLIR' && compilation.fallbackUsed === false &&
            compilation.clangVersion.length > 0 && compilation.spirvToolsVersion.length > 0 && compilation.targetTriple.length > 0 &&
            compilation.spirvOptimization === 'runtime');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'msl/EvaluationSemanticsPass.msl', 'spv/EvaluationSemanticsPass.spv.txt']) {
            t.recordCheck('Compilation records the delivered ' + artifact, compilation.artifacts.includes(artifact));
            await t.expectArtifactExists(artifact, 'The listed artifact must exist.');
          }
        }
      }),
      createHarnessCase({
        id: 'uglir-core-dump',
        title: 'Experimental white-box: UGLIR core dumps stay deterministic',
        group: 'uglir',
        labels: ['uglir', 'whitebox', 'uglir', 'dump'],
        sourceFile: 'uglir_core_dump.cpp',
        extraSources: [
          'UGLC/Source/CodeGen/UGLIR/UGLIRDump.cpp',
          'UGLC/Source/CodeGen/UGLIR/UGLIRTypeUtils.cpp'
        ],
        description: 'Constructs a minimal compute UGLIR module by hand and verifies stable text dumps without touching real shader lowering.',
        validates: [
          'The phase-1 UGLIR core data model can represent source locations, types, functions, statements, expressions, and reflection.',
          'Text dumps match an exact golden string and stay deterministic across repeated calls.'
        ],
        watchouts: [
          'This case is registered only for build profiles that compile UGLC with UGLIR enabled by default.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('run', 'uglir_text_dump_ok', 'Harness should confirm the UGLIR text dump matches the phase-1 golden output.');
          await t.expectStepOutputContains('run', 'uglir_dump_determinism_ok', 'Harness should confirm repeated UGLIR dumps are byte-identical.');
        }
      }),
      createExperimentalUglirComputeBasicLoweringCase(embedMetallib),
      createFixtureCase({
        id: 'experimental-uglir-explicit-precision-construct-info',
        title: 'Experimental UGLIR shader pipeline: explicit precision constructors carry normalized construct metadata',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'half', 'conversion', 'construct'],
        fixtureDir: 'shader-explicit-precision-conversion',
        sourceFile: 'ShaderExplicitPrecisionConversion.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 0,
        description: 'Confirms explicit scalar, vector splat, and vector-from-vector precision constructors are normalized in UGLIR before backend emission.',
        validates: [
          'UGLIR records scalar conversion metadata for explicit half construction.',
          'UGLIR records vector splat metadata for explicit half vector splats.',
          'UGLIR records vector component mapping for explicit float4 to half4 construction.'
        ],
        verify: async (t) => {
          await t.expectArtifactExists('uglir/ShaderExplicitPrecisionConversionPass.uglir.txt', 'Explicit precision fixture should write a UGLIR text dump.');
          await t.expectFileContains('uglir/ShaderExplicitPrecisionConversionPass.uglir.txt', 'construct_kind scalar_convert', 'Scalar half construction should be normalized as a scalar conversion.');
          await t.expectFileContains('uglir/ShaderExplicitPrecisionConversionPass.uglir.txt', 'construct_kind vector_splat', 'half4(1.0f) should be normalized as a vector splat.');
          await t.expectFileContains('uglir/ShaderExplicitPrecisionConversionPass.uglir.txt', 'construct_kind vector_from_components construct_scalar_kind "half" construct_components 4', 'half4(float4Value) should be normalized as four half components.');
          await t.expectFileContains('uglir/ShaderExplicitPrecisionConversionPass.uglir.txt', 'construct_component operand 0 source_component 0 source_scalar_kind "float" target_scalar_kind "half" source_is_vector true', 'The vector construct should explicitly map source x from float to half.');
        }
      }),
      createExperimentalUglirSymbolicValueTypesCase(),
      createExperimentalUglirSymbolicResourcesCase(),
      createExperimentalUglirStageIOSemanticsCase(),
      createExperimentalUglirNestedStageOutputCase(),
      createAtomicStorageCase(sourceDir, embedMetallib),
      createFixtureCase({
        id: 'uglir-invalid-local-atomic', title: 'UGLIR atomics reject invocation-local targets',
        group: 'uglir', labels: ['uglir', 'atomic', 'diagnostic'],
        fixtureDir: 'atomic-storage', sourceFile: 'InvalidLocalAtomic.hpp',
        uglcArgs: ['--shader-pipeline=uglir'], expectedExitCode: 1,
        initialArtifacts: {'generate_result.hpp': 'stale native artifact'},
        description: 'Diagnoses storage provenance instead of emitting an atomic pointer to a copied local value.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'storage-buffer or GroupShared storage', 'Atomic targets require actual shared storage.');
          await t.expectArtifactNotExists('generate_result.hpp', 'Invalid storage does not publish a usable artifact.');
        }
      }),
      createExperimentalUglirIntrinsicCallKindsComputeCase(),
      createExperimentalUglirIntrinsicCallKindsFragmentCase(),
      createExperimentalUglirControlFlowLoweringCase(),
      createExperimentalUglirRenderBasicCase(),
      createRenderClipDistanceCase(),
      createInvalidRenderClipDistanceCase(),
      createExperimentalUglirMatrixVectorMulVulkanCase(),
      createFixtureCase({
        id: 'experimental-uglir-invalid-non-square-vector-matrix-mul',
        title: 'Experimental UGLIR verifier: non-square vector-matrix multiplication is rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'matrix'],
        fixtureDir: 'experimental-uglir-invalid-non-square-vector-matrix-mul',
        sourceFile: 'InvalidNonSquareVectorMatrixMul.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Rejects a non-square vector-matrix overload at the shared UGLIR validation boundary because Metal and SPIR-V cannot express the same operand shape.',
        validates: [
          'The shared UGLIR verifier diagnoses the unsupported non-square vector-matrix shape before either backend emits code.',
          'A verifier failure removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR validation:', 'The rejection must come from the shared UGLIR verifier.');
          await t.expectStepOutputContains('uglc', 'non-square vector-matrix multiplication is unsupported by the cross-backend shader ABI', 'The diagnostic must identify the unsupported operand shape.');
          await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'The experimental path must not fall back to DXC.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected non-square vector-matrix operation must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-non-square-matrix-matrix-mul',
        title: 'Experimental UGLIR verifier: non-square matrix-matrix multiplication is rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'matrix'],
        fixtureDir: 'experimental-uglir-invalid-non-square-matrix-matrix-mul',
        sourceFile: 'InvalidNonSquareMatrixMatrixMul.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Rejects a non-square matrix-matrix overload at the shared UGLIR validation boundary because the experimental Metal and SPIR-V paths expose incompatible matrix shapes.',
        validates: [
          'The shared UGLIR verifier diagnoses the unsupported non-square matrix-matrix shape before either backend emits code.',
          'A verifier failure removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR validation:', 'The rejection must come from the shared UGLIR verifier.');
          await t.expectStepOutputContains('uglc', 'non-square or mismatched matrix-matrix multiplication is unsupported by the cross-backend shader ABI', 'The diagnostic must identify the unsupported operand shape.');
          await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'The experimental path must not fall back to DXC.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected non-square matrix-matrix operation must remove ' + artifact + '.');
          }
        }
      }),
      createExperimentalUglirTexture2DArrayGatherCase(),
      createExperimentalUglirStorageTextureComputeCase(),
      createExperimentalUglirRenderSetShaderABICase(),
      createExperimentalUglirStaticVariantRenderCase(),
      createExperimentalUglirPixelLocalDeferredScreenCase(),
      createExperimentalUglirNativeHalfSPIRVCase(),
      createExperimentalUglirWVMRegressionCase(),
      createFixtureCase({
        id: 'experimental-uglir-if-constexpr-std-bool',
        title: 'Experimental UGLIR: dependent if constexpr with std::is_same_v<bool>',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'compute', 'template', 'constexpr'],
        fixtureDir: 'experimental-uglir-if-constexpr-std-bool',
        sourceFile: 'ExperimentalUGLIRIfConstexprStdBool.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 0,
        description: 'Compiles a shader helper whose if constexpr condition is std::is_same_v<T, bool> after explicit bool specialization.',
        hostCompileSteps: [
          {
            id: 'host-compile-if-constexpr-bool-specialization',
            title: 'Compile and instantiate the generated bool if constexpr helper',
            sourceText: '#include "__GENERATED_HEADER__"\nint main() { return ExperimentalUGLIRIfConstexprStdBoolHelpers::selectValue<bool>(true) == 1u ? 0 : 1; }\n',
            expectedExitCode: 0
          }
        ],
        validates: [
          'The experimental path compiles the selected bool branch without Legacy ShaderReferenceVisitor analysis.',
          'The discarded branch is not emitted into the UGLIR-derived shader artifact.',
          'The generated host header retains a compilable selectValue<bool>(true) specialization that is instantiated in a host translation unit.'
        ],
        verify: async (t) => {
          await t.expectArtifactExists('generate_result.hpp', 'The dependent if constexpr fixture should generate the host artifact.');
          await t.expectArtifactExists('uglir/ExperimentalUGLIRIfConstexprStdBoolPass.uglir.txt', 'The fixture should generate a UGLIR text dump.');
          await t.expectArtifactExists('spv/ExperimentalUGLIRIfConstexprStdBoolPass.spvasm', 'The fixture should generate direct SPIR-V.');
          await t.expectFileNotContains('uglir/ExperimentalUGLIRIfConstexprStdBoolPass.uglir.txt', 'std::is_same_v', 'The dependent type trait should be resolved before UGLIR emission.');
          await t.expectFileContains('msl/ExperimentalUGLIRIfConstexprStdBoolPass.msl', '1u', 'The selected bool branch should remain observable in MSL.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-dsl-reserved-vertex-local',
        title: 'Experimental UGLIR verifier: shader local vertex is rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'reserved-identifier'],
        fixtureDir: 'invalid-dsl-reserved-vertex-local',
        sourceFile: 'InvalidDSLReservedVertexLocal.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Reuses the existing reserved vertex local fixture to cover reachable local-name validation after the legacy reference visitor is skipped.',
        validates: [
          'The experimental verifier preserves the reserved-name diagnostic for a reachable local declaration.',
          'A verifier failure removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGL DSL reserves variable identifier "vertex" for shader stage names.', 'The experimental verifier should preserve the reserved-name diagnostic.');
          await t.expectStepOutputContains('uglc', 'Rename local variable "vertex"', 'The diagnostic should identify the local role.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A reserved local-name failure must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-dsl-reserved-vertex-parameter',
        title: 'Experimental UGLIR verifier: shader parameter vertex is rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'reserved-identifier'],
        fixtureDir: 'invalid-dsl-reserved-vertex-parameter',
        sourceFile: 'InvalidDSLReservedVertexParameter.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Reuses the existing reserved vertex parameter fixture to cover reachable helper-parameter validation.',
        validates: [
          'The experimental verifier preserves the reserved-name diagnostic for a reachable helper parameter.',
          'A verifier failure removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGL DSL reserves variable identifier "vertex" for shader stage names.', 'The experimental verifier should preserve the reserved-name diagnostic.');
          await t.expectStepOutputContains('uglc', 'Rename parameter "vertex"', 'The diagnostic should identify the parameter role.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A reserved parameter-name failure must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-dsl-reserved-vertex-field',
        title: 'Experimental UGLIR verifier: shader field vertex is rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'reserved-identifier'],
        fixtureDir: 'invalid-dsl-reserved-vertex-field',
        sourceFile: 'InvalidDSLReservedVertexField.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Reuses the existing reserved vertex field fixture to cover shader-visible record-field validation.',
        validates: [
          'The experimental verifier preserves the reserved-name diagnostic for a shader-visible record field.',
          'A verifier failure removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGL DSL reserves variable identifier "vertex" for shader stage names.', 'The experimental verifier should preserve the reserved-name diagnostic.');
          await t.expectStepOutputContains('uglc', 'Rename field "vertex"', 'The diagnostic should identify the field role.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A reserved field-name failure must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-global-mutable-read',
        title: 'Experimental UGLIR verifier: mutable global reads are rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'storage'],
        fixtureDir: 'experimental-uglir-invalid-global-mutable-read',
        sourceFile: 'InvalidGlobalMutableRead.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Rejects a shader read from mutable namespace storage before either experimental emitter can publish artifacts.',
        validates: [
          'The source verifier identifies the mutable global storage reference.',
          'A rejected global-storage read removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR verifier:', 'The rejection must come from the experimental source verifier.');
          await t.expectStepOutputContains('uglc', 'shader-reachable global variables must be immutable compile-time constants', 'The diagnostic must explain why mutable global storage is unavailable.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected mutable global read must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-static-mutable-local',
        title: 'Experimental UGLIR verifier: mutable function statics are rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'storage'],
        fixtureDir: 'experimental-uglir-invalid-static-mutable-local',
        sourceFile: 'InvalidStaticMutableLocal.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Rejects a shader-reachable mutable function-local static instead of treating it as an ordinary local variable.',
        validates: [
          'The source verifier identifies mutable static local storage.',
          'A rejected static-storage use removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR verifier:', 'The rejection must come from the experimental source verifier.');
          await t.expectStepOutputContains('uglc', 'shader-reachable static locals must have immutable compile-time constant initialization', 'The diagnostic must explain why mutable static locals are unavailable.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected mutable static local must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-dynamic-constant-storage',
        title: 'Experimental UGLIR verifier: dynamic const global and static initialization is rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'verifier', 'diagnostic', 'storage', 'constants'],
        fixtureDir: 'experimental-uglir-invalid-dynamic-constant-storage',
        sourceFile: 'InvalidDynamicConstantStorage.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        initialArtifacts: {
          'generate_result.hpp': 'stale success',
          'exports.hpp': 'stale exports',
          'shader-compilation.json': '{"stale":true}',
          'experimental-compilation.json': '{"stale":true}',
          'uglir/stale.uglir.txt': 'stale uglir',
          'msl/stale.msl': 'stale msl',
          'hlsl/stale.hlsl': 'stale hlsl',
          'spv/stale.spvasm': 'stale spv'
        },
        description: 'Rejects const-qualified global and static storage whose initializers are not proven compile-time constants.',
        validates: [
          'Const qualification does not permit a dynamic global initializer in shader-reachable code.',
          'Const qualification does not permit a dynamic static-local initializer in shader-reachable code.',
          'A rejected dynamic constant removes all compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR verifier:', 'The rejection must come from the experimental source verifier.');
          await t.expectStepOutputContains('uglc', 'shader-reachable global variables must be immutable compile-time constants', 'The diagnostic must identify the dynamic global constant.');
          await t.expectStepOutputContains('uglc', 'shader-reachable static locals must have immutable compile-time constant initialization', 'The diagnostic must identify the dynamic static constant.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected dynamic constant must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-mutable-reference-non-memory-object',
        title: 'Experimental UGLIR verifier: ordinary mutable resource references are rejected',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'spirv', 'diagnostic', 'reference'],
        fixtureDir: 'experimental-uglir-invalid-mutable-reference-non-memory-object',
        sourceFile: 'InvalidMutableReferenceNonMemoryObject.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        description: 'Rejects an ordinary mutable C++ reference parameter before resource lvalues reach shader lowering.',
        validates: [
          'The source verifier identifies the forbidden ordinary reference parameter.',
          'Verifier failure does not publish compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR verifier:', 'The diagnostic must come from source verification.');
          await t.expectStepOutputContains('uglc', 'parameter "value" has reference type', 'The verifier must identify the forbidden reference parameter.');
          await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'The experimental path must not fall back to DXC.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected mutable reference must remove ' + artifact + '.');
          }
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-value-result-reference-address-space',
        title: 'Experimental UGLIR SPIR-V emitter: OUT and INOUT address-space crossings are diagnosed',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'spirv', 'diagnostic', 'reference'],
        fixtureDir: 'experimental-uglir-invalid-value-result-reference-address-space',
        sourceFile: 'InvalidValueResultReferenceAddressSpace.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        description: 'Rejects OUT and INOUT value-result calls whose storage-buffer lvalues cannot be represented in Function storage.',
        validates: [
          'The direct SPIR-V emitter identifies unsupported OUT and INOUT address-space crossings.',
          'Emitter failure does not publish compiler-owned shader artifacts.'
        ],
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR SPIR-V emitter:', 'The diagnostic must come from the direct SPIR-V emitter.');
          await t.expectStepOutputContains('uglc', 'OUT/INOUT argument cannot cross a non-function SPIR-V storage class', 'The emitter must identify the unsupported address-space crossing.');
          await t.expectStepOutputNotContains('uglc', 'DXC compilation failed', 'The experimental path must not fall back to DXC.');
          for (const artifact of ['generate_result.hpp', 'exports.hpp', 'shader-compilation.json', 'experimental-compilation.json', 'uglir', 'msl', 'hlsl', 'spv']) {
            await t.expectArtifactNotExists(artifact, 'A rejected OUT/INOUT crossing must remove ' + artifact + '.');
          }
        }
      }),
      createExperimentalUglirStaticVariantComputeTemplateCase(),
      createExperimentalUglirTemplatePolicyClassCallbackCase(),
      createExperimentalUglirConceptsRequiresPolicyCase(),
      createExperimentalUglirLambdaComputeCase(),
      createExperimentalUglirSPIRVEmitterDiagnosticCase(),
      createExperimentalUglirUniformBufferComputeCase(),
      createExperimentalUglirInvalidUniformScalarCase(),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-destructor',
        title: 'Experimental UGLIR verifier: non-trivial destructors are rejected',
        fixtureDir: 'experimental-uglir-invalid-destructor',
        sourceFile: 'InvalidDestructor.hpp',
        feature: 'non-trivial destructor'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-lambda-reference-capture',
        title: 'Experimental UGLIR verifier: lambda reference capture is rejected',
        fixtureDir: 'experimental-uglir-invalid-lambda-reference-capture',
        sourceFile: 'ExperimentalUGLIRInvalidLambdaReferenceCapture.hpp',
        feature: 'lambda reference capture'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-lambda-host-pointer-capture',
        title: 'Experimental UGLIR verifier: lambda raw pointer capture is rejected',
        fixtureDir: 'experimental-uglir-invalid-lambda-host-pointer-capture',
        sourceFile: 'ExperimentalUGLIRInvalidLambdaHostPointerCapture.hpp',
        feature: 'raw pointer'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-escaping-lambda',
        title: 'Experimental UGLIR verifier: escaping lambda is rejected',
        fixtureDir: 'experimental-uglir-invalid-escaping-lambda',
        sourceFile: 'ExperimentalUGLIRInvalidEscapingLambda.hpp',
        feature: 'escaping lambda'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-generic-lambda',
        title: 'Experimental UGLIR verifier: generic lambda is rejected',
        fixtureDir: 'experimental-uglir-invalid-generic-lambda',
        sourceFile: 'ExperimentalUGLIRInvalidGenericLambda.hpp',
        feature: 'generic lambda'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-raw-pointer',
        title: 'Experimental UGLIR verifier: raw pointers are rejected',
        fixtureDir: 'experimental-uglir-invalid-raw-pointer',
        sourceFile: 'ExperimentalUGLIRInvalidRawPointer.hpp',
        feature: 'raw pointer'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-address-of',
        title: 'Experimental UGLIR verifier: address-of is rejected',
        fixtureDir: 'experimental-uglir-invalid-address-of',
        sourceFile: 'ExperimentalUGLIRInvalidAddressOf.hpp',
        feature: 'address-of'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-nullptr',
        title: 'Experimental UGLIR verifier: nullptr flow is rejected',
        fixtureDir: 'experimental-uglir-invalid-nullptr',
        sourceFile: 'ExperimentalUGLIRInvalidNullptr.hpp',
        feature: 'nullptr'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-function-pointer',
        title: 'Experimental UGLIR verifier: function pointers are rejected',
        fixtureDir: 'experimental-uglir-invalid-function-pointer',
        sourceFile: 'ExperimentalUGLIRInvalidFunctionPointer.hpp',
        feature: 'function pointer'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-member-pointer',
        title: 'Experimental UGLIR verifier: member pointers are rejected',
        fixtureDir: 'experimental-uglir-invalid-member-pointer',
        sourceFile: 'ExperimentalUGLIRInvalidMemberPointer.hpp',
        feature: 'member pointer'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-exception',
        title: 'Experimental UGLIR verifier: exceptions are rejected',
        fixtureDir: 'experimental-uglir-invalid-exception',
        sourceFile: 'ExperimentalUGLIRInvalidException.hpp',
        feature: 'exception'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-rtti',
        title: 'Experimental UGLIR verifier: RTTI is rejected',
        fixtureDir: 'experimental-uglir-invalid-rtti',
        sourceFile: 'ExperimentalUGLIRInvalidRTTI.hpp',
        feature: 'RTTI'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-virtual-dispatch',
        title: 'Experimental UGLIR verifier: virtual dispatch is rejected',
        fixtureDir: 'experimental-uglir-invalid-virtual-dispatch',
        sourceFile: 'ExperimentalUGLIRInvalidVirtualDispatch.hpp',
        feature: 'virtual dispatch'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-new-delete',
        title: 'Experimental UGLIR verifier: new/delete is rejected',
        fixtureDir: 'experimental-uglir-invalid-new-delete',
        sourceFile: 'ExperimentalUGLIRInvalidNewDelete.hpp',
        feature: 'new/delete'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-coroutine',
        title: 'Experimental UGLIR verifier: coroutines are rejected',
        fixtureDir: 'experimental-uglir-invalid-coroutine',
        sourceFile: 'ExperimentalUGLIRInvalidCoroutine.hpp',
        feature: 'coroutine'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-thread',
        title: 'Experimental UGLIR verifier: CPU thread primitives are rejected',
        fixtureDir: 'experimental-uglir-invalid-thread',
        sourceFile: 'ExperimentalUGLIRInvalidThread.hpp',
        feature: 'thread'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-stl-container',
        title: 'Experimental UGLIR verifier: complex STL containers are rejected',
        fixtureDir: 'experimental-uglir-invalid-stl-container',
        sourceFile: 'ExperimentalUGLIRInvalidSTLContainer.hpp',
        feature: 'complex STL container'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-direct-recursion',
        title: 'Experimental UGLIR verifier: direct recursion is rejected',
        fixtureDir: 'experimental-uglir-invalid-direct-recursion',
        sourceFile: 'ExperimentalUGLIRInvalidDirectRecursion.hpp',
        feature: 'recursion'
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-mutual-recursion',
        title: 'Experimental UGLIR verifier: mutual recursion is rejected',
        fixtureDir: 'experimental-uglir-invalid-mutual-recursion',
        sourceFile: 'ExperimentalUGLIRInvalidMutualRecursion.hpp',
        feature: 'recursion',
        expectedOutputs: [
          'recursive call graph reaches function "experimentalUGLIRMutualRecursionA"',
          'ExperimentalUGLIRInvalidMutualRecursion.hpp:10:13'
        ]
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-integer-width',
        title: 'Experimental UGLIR: unsupported integer widths cannot silently narrow',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'integer', 'diagnostic'],
        fixtureDir: 'experimental-uglir-invalid-integer-width',
        sourceFile: 'InvalidIntegerWidth.hpp',
        expectedExitCode: 1,
        uglcArgs: ['--shader-pipeline=uglir'],
        description: 'Rejects runtime 64-bit values until exact-width integer lowering is implemented.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'implicit narrowing', 'Unsupported integer widths must fail with a precise diagnostic.');
          await t.expectArtifactNotExists('generate_result.hpp', 'Failure must not publish a success artifact.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-undefined-function',
        title: 'Experimental UGLIR: ordinary calls require a matching function definition',
        group: 'uglir', labels: ['uglir', 'uglir', 'function', 'diagnostic'],
        fixtureDir: 'experimental-uglir-undefined-function', sourceFile: 'UndefinedFunction.hpp',
        expectedExitCode: 1, uglcArgs: ['--shader-pipeline=uglir'],
        description: 'Rejects a declared but undefined shader function at the common IR validation boundary.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'UGLIR validation: function call has no definition: unavailableValue', 'Both backends require a resolved ordinary call.');
          await t.expectArtifactNotExists('generate_result.hpp', 'An unresolved call must not publish a success artifact.');
          await t.expectArtifactNotExists('shader-compilation.json', 'An unresolved call must not leave a success manifest.');
        }
      }),
      createFixtureCase({
        id: 'experimental-uglir-invalid-floating-width',
        title: 'Experimental UGLIR: unsupported floating-point widths cannot silently narrow',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'floating-point', 'diagnostic'],
        fixtureDir: 'experimental-uglir-invalid-floating-width',
        sourceFile: 'InvalidFloatingWidth.hpp',
        expectedExitCode: 1,
        uglcArgs: ['--shader-pipeline=uglir'],
        description: 'Rejects dynamic binary64 arithmetic until exact-width floating-point lowering is implemented.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'implicit narrowing of type "double"', 'Unsupported floating-point widths must fail with a source diagnostic.');
          await t.expectArtifactNotExists('generate_result.hpp', 'Failure must not publish a success artifact.');
        }
      }),
      createExperimentalUglirDiagnosticCase({
        id: 'experimental-uglir-invalid-stage-method',
        title: 'Experimental UGLIR verifier: invalid stage methods are rejected',
        fixtureDir: 'experimental-uglir-invalid-stage-method',
        sourceFile: 'ExperimentalUGLIRInvalidStageMethod.hpp',
        feature: 'stage interface'
      })
    ],
    ...[
      createFixtureCase({
        id: 'experimental-uglir-rgba32float-framebuffer',
        title: 'Experimental UGLIR: RGBA32Float framebuffer output remains float4',
        group: 'uglir',
        labels: ['uglir', 'uglir', 'render', 'format', 'msl', 'spirv'],
        fixtureDir: 'rgba32float-framebuffer',
        sourceFile: 'RGBA32FloatFrameBuffer.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 0,
        description: 'Runs a float4 RGBA32Float fragment output through UGLIR, MSL, and direct SPIR-V to prevent the format from regressing to half4.',
        validates: [
          'UGLIR reflects the RGBA32Float attachment as a four-component 32-bit float output.',
          'Experimental MSL emits a float4 color attachment and direct SPIR-V emits a 32-bit float vector output.'
        ],
        verify: async (t) => {
          await t.expectArtifactExists('generate_result.hpp', 'Experimental RGBA32Float fixture should write the generated host header.');
          await t.expectArtifactExists('uglir/RGBA32FloatRenderPass__fragment.uglir.txt', 'Experimental RGBA32Float fixture should write fragment UGLIR.');
          await t.expectArtifactExists('msl/RGBA32FloatRenderPass__fragment.msl', 'Experimental RGBA32Float fixture should write fragment MSL.');
          await t.expectArtifactExists('spv/RGBA32FloatRenderPass__fragment.spvasm', 'Experimental RGBA32Float fixture should write fragment SPIR-V disassembly.');
          await t.expectFileContains('uglir/RGBA32FloatRenderPass__fragment.uglir.txt', 'field "color" type "float4" semantic "Color"', 'UGLIR should reflect the framebuffer color field as float4.');
          await t.expectFileContains('uglir/RGBA32FloatRenderPass__fragment.uglir.txt', 'type "float4" kind vector scalar_kind float bit_width 32', 'UGLIR should preserve four 32-bit floating-point components.');
          await t.expectFileContains('msl/RGBA32FloatRenderPass__fragment.msl', 'float4 color [[color(0)]]', 'Experimental MSL should emit an RGBA32Float color output as float4.');
          await t.expectFileNotContains('msl/RGBA32FloatRenderPass__fragment.msl', 'half4 color [[color(0)]]', 'Experimental MSL must not narrow RGBA32Float to half4.');
          await t.expectFileContains('spv/RGBA32FloatRenderPass__fragment.spvasm', 'OpTypeFloat 32', 'Direct SPIR-V should declare a 32-bit float scalar.');
          await t.expectFileContains('spv/RGBA32FloatRenderPass__fragment.spvasm', 'OpTypeVector %float 4', 'Direct SPIR-V should declare a four-component float output vector.');
          await t.expectFileContains('spv/RGBA32FloatRenderPass__fragment.raw.spvasm', 'OpStore %color', 'Direct SPIR-V should store the float4 payload to the color output.');
          await t.expectFileContains('generate_result.hpp', 'fragmentState.targets[0].format = GVM::RHI::TextureFormat::RGBA32Float', 'The generated host pipeline should retain the RGBA32Float target format.');
        }
      }),
      createFixtureCase({
        id: 'phase3-codegen-and-layout-regressions',
        title: 'Phase 3 Regression: std430 ArrayStride, mem_texture barrier, monotonic aliases, .get() hoisting, MSL 3D textures, and Host C++ contracts',
        group: 'uglir',
        labels: ['uglir', 'regression', 'msl', 'spirv', 'host-compile'],
        fixtureDir: 'phase3-compiler-regressions',
        sourceFile: 'Phase3CodegenAndLayoutRegressions.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 0,
        description: 'End-to-end verification of Phase 3 UGLC layout, alias, lowering, emitter, and Host C++ generation fixes.',
        hostCompileSteps: [{
          id: 'host-compile-phase3-contracts',
          title: 'Compile Phase 3 Host C++ contracts (C-array RenderSetView, 0-param ctor, default indirect stride)',
          sourceText: [
            '#include "__GENERATED_HEADER__"',
            '#include <type_traits>',
            'static_assert(std::is_same_v<decltype(Phase3RenderSetViewArrayHost::views), GVM::Core::RenderSetView<Phase3RenderSet>[2]>);',
            'static_assert(std::is_same_v<decltype(Phase3RenderSetViewArrayHost::constViews), const GVM::Core::RenderSetView<Phase3RenderSet>[2]>);',
            'static_assert(Phase3ZeroParamRenderPass::UGLConstructorArgumentCount == 0u);',
            'static_assert(std::is_default_constructible_v<Phase3ZeroParamRenderPass>);',
            'static_assert(std::is_constructible_v<Phase3ZeroParamRenderPass, GVM::RHI::Device>);',
            'void verifyIndirectOptionalStride(Phase3IndirectStrideRenderPass &pass, GVM::RHI::BufferRange colors, GVM::RHI::BufferRange indexBuf, GVM::RHI::BufferRange indirectBuf)',
            '{',
            '    (void)pass.drawIndirect(colors, indirectBuf, 1u);',
            '    (void)pass.drawIndexedIndirect(colors, indexBuf, GVM::RHI::IndexFormat::Uint32, indirectBuf, 1u);',
            '}',
            'int main() { return 0; }',
            ''
          ].join('\n'),
          expectedExitCode: 0
        }],
        verify: async (t) => {
          const host = await t.readArtifact('generate_result.hpp');
          const bgLayoutMsl = await t.readArtifact('msl/Phase3BindGroupAndLayoutCompute.msl');
          const bgLayoutRawSpv = await t.readArtifact('spv/Phase3BindGroupAndLayoutCompute.raw.spvasm');
          const aliasRawSpv = await t.readArtifact('spv/Phase3BranchBufferAliasCompute.raw.spvasm');
          const getSideEffectMsl = await t.readArtifact('msl/Phase3GetSideEffectCompute.msl');
          const argsTex3DMsl = await t.readArtifact('msl/Phase3ArgsTexture3DCompute.msl');

          t.recordCheck('SPIR-V emits ArrayStride 16 for float3[4] in Phase3Float3ArrayRecord.',
            bgLayoutRawSpv.includes('ArrayStride 16') && !bgLayoutRawSpv.includes('ArrayStride 12'),
            'Expected std430 ArrayStride 16 for float3[4] without invalid ArrayStride 12.');
          t.recordCheck('MSL prelude DeviceMemoryBarrier and DeviceMemoryBarrierWithGroupSync include mem_flags::mem_texture.',
            bgLayoutMsl.includes('mem_flags::mem_device | mem_flags::mem_texture'),
            'Expected mem_flags::mem_texture in MSL DeviceMemoryBarrier helpers.');
          t.recordCheck('BindGroup specialization keys distinguish rs->textures->get(0u, 0u) vs get(0u, 1u).',
            (bgLayoutMsl.match(/phase3SampleSpecializedSlot__R_/g) || []).length >= 4,
            'Expected two distinct specialized definitions + two call sites for slots 0 and 1.');
          t.recordCheck('for (;;) keeps int x = phase3StepCounter(acc) inside the loop body rather than init.',
            bgLayoutMsl.includes('for (; ; )') && !bgLayoutMsl.includes('for (int x ='),
            'Expected infinite for-loop without promoting body VarDecl into init.');
          const runtimeArrStructMatch = aliasRawSpv.match(/^\s*(%\S+)\s*=\s*OpTypeStruct\s+%_runtimearr_uint\s*$/m);
          const runtimeArrStructId = runtimeArrStructMatch ? runtimeArrStructMatch[1] : '';
          t.recordCheck('Branch-rebound buffers bufA and bufB are both treated as writable in Host and SPIR-V.',
            host.includes('PassResourceAccess::buffer(bufA, true)') &&
            host.includes('PassResourceAccess::buffer(bufB, true)') &&
            runtimeArrStructId !== '' &&
            !aliasRawSpv.includes(`OpMemberDecorate ${runtimeArrStructId} 0 NonWritable`),
            'Expected neither bufA nor bufB to be misclassified as provenReadOnly.');
          t.recordCheck('RenderSetView .get(idx++, 0u) evaluates idx++ strictly once via a hoisted temp.',
            (getSideEffectMsl.match(/idx\+\+/g) || []).length === 1,
            'Expected exactly one occurrence of idx++ in Phase3GetSideEffectCompute.msl.');
          t.recordCheck('Args MSL emits RWTexture3D::read without LOD, Texture3D::sampleGrad with gradient3d, and texture/sampler params without thread&.',
            argsTex3DMsl.includes('.read(uint3(') &&
            !argsTex3DMsl.includes('.read(uint3(uint3(0u, 0u, 0u)), 0)') &&
            argsTex3DMsl.includes('gradient3d(') &&
            !argsTex3DMsl.includes('thread texture2d<') &&
            !argsTex3DMsl.includes('thread sampler&'),
            'Expected unified MSL texture emission and valid parameter qualifiers.');
        }
      }),
      createFixtureCase({
        id: 'phase3-invalid-bindgroup-branch-texture-rebind',
        title: 'Phase 3 Regression: BindGroup rejects rebinding outer texture alias inside a branch',
        group: 'uglir',
        labels: ['uglir', 'negative', 'diagnostics', 'spirv'],
        fixtureDir: 'phase3-compiler-regressions',
        sourceFile: 'InvalidBindGroupBranchTextureRebind.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        description: 'Ensures BindGroup mode emits a clear diagnostic instead of invalid non-dominating SPIR-V SSA IDs when rebinding an outer texture alias inside a branch.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'rebinding opaque texture or sampler alias', 'Expected clear BindGroup branch texture rebind diagnostic.');
        }
      }),
      createFixtureCase({
        id: 'phase3-invalid-bindgroup-local-texture-helper-arg',
        title: 'Phase 3 Regression: BindGroup rejects passing a local texture variable to a helper',
        group: 'uglir',
        labels: ['uglir', 'negative', 'diagnostics'],
        fixtureDir: 'phase3-compiler-regressions',
        sourceFile: 'InvalidBindGroupLocalTextureHelperArg.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        description: 'Ensures BindGroup mode diagnoses passing an unspecializable local texture variable to a helper function.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'passing local resource variable', 'Expected clear BindGroup local texture helper diagnostic.');
        }
      }),
      createFixtureCase({
        id: 'phase3-invalid-eastl-array-buffer-layout',
        title: 'Phase 3 Regression: ShaderBufferLayoutValidator recurses into eastl::array<StructuredBuffer<T>, N>',
        group: 'uglir',
        labels: ['uglir', 'negative', 'diagnostics', 'layout'],
        fixtureDir: 'phase3-compiler-regressions',
        sourceFile: 'InvalidEastlArrayBufferLayout.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 1,
        description: 'Ensures eastl::array-wrapped Args structured buffers undergo full Host/shader layout validation.',
        verify: async (t) => {
          await t.expectStepOutputContains('uglc', 'MSL/Metal', 'Expected ShaderBufferLayoutValidator layout diagnostic on eastl::array element.');
          await t.expectStepOutputContains('uglc', 'Phase3BadArrayBufferElement', 'Expected layout validation failure on eastl::array<StructuredBuffer<Phase3BadArrayBufferElement>, 2>.');
        }
      }),
      createFixtureCase({
        id: 'stage1-compiler-regressions',
        title: 'Stage 1 Regression: MSL Args shadowing, specialization key collision hash, and SPIR-V plain-block texture alias rebinding',
        group: 'uglir',
        labels: ['uglir', 'regression', 'msl', 'spirv'],
        fixtureDir: 'phase3-compiler-regressions',
        sourceFile: 'Stage1CompilerRegressions.hpp',
        uglcArgs: ['--shader-pipeline=uglir'],
        expectedExitCode: 0,
        description: 'End-to-end verification of Stage 1 UGLC MSL shadowing, specialization key collision resistance, and SPIR-V plain-block alias persistence.',
        verify: async (t) => {
          const shadowMsl = await t.readArtifact('msl/Stage1ArgsShadowingCompute.msl');
          const specKeyMsl = await t.readArtifact('msl/Stage1SpecKeyCollisionCompute.msl');
          const blockAliasSpv = await t.readArtifact('spv/Stage1PlainBlockTextureAliasCompute.raw.spvasm');

          const helperMatch = shadowMsl.match(/stage1ShadowHelper\([^\n]*\)\n\{\n[\s\S]*?\n\}/u);
          const helperBody = helperMatch ? helperMatch[0] : '';
          t.recordCheck('MSL helper parameters shadowing shader Args names do not rewrite into __ugl_read_* or resource reads.',
            helperBody !== '' &&
            !helperBody.includes('__ugl_read_scale') &&
            !helperBody.includes('__ugl_read_data') &&
            !helperBody.includes('__ugl_args->r0') &&
            /return \(\(scale(?:__\d+)? \* 3\.0f\) \+ data(?:__\d+)?\);/u.test(helperBody),
            'Expected helper body to reference its own local scale/data parameters.');
          t.recordCheck('MSL for-loop local shadowing shader Args name uses local count in condition and increment.',
            /for \(uint (count(?:__\d+)?) = 0u; \(\1 < 2u\); \(\+\+\1\)\)/u.test(shadowMsl),
            'Expected for-loop condition and increment to reference local count rather than __ugl_read_count(__ugl_args).');
          t.recordCheck('MSL shadowing local initialized from this->scale reads outer __ugl_read_scale in initializer and local scale afterwards.',
            /float (scale(?:__\d+)?) = \(__ugl_read_scale\(__ugl_args\) \* 2\.0f\);[\s\S]*?\(acc \+= \1\);/u.test(shadowMsl) &&
            shadowMsl.includes('__ugl_read_scale(__ugl_args)) + float(__ugl_read_count(__ugl_args))'),
            'Expected outer Args scale read in initializer followed by local scale usage inside block.');

          const specNames = new Set((specKeyMsl.match(/stage1SampleSlot__R_[A-Za-z0-9_]+/gu) || []));
          t.recordCheck('Specialization keys with distinct operators (+ vs *) produce two distinct hashed helper definitions.',
            specNames.size === 2 && [...specNames].every((name) => name.includes('_h')),
            `Expected 2 distinct hashed specialization names, found: ${[...specNames].join(', ')}`);

          const texBVarMatch = blockAliasSpv.match(/OpName\s+(%\S+)\s+"bg_texB"/u);
          const texBVar = texBVarMatch ? texBVarMatch[1] : '';
          const escapedTexBVar = texBVar.replace(/[.*+?^${}()|[\]\\]/gu, '\\$&');
          const loadsTexB = texBVar !== '' && new RegExp(`OpLoad\\s+%\\S+\\s+${escapedTexBVar}\\b`, 'u').test(blockAliasSpv);
          const samplesTexB = loadsTexB && new RegExp(`OpSampledImage\\s+%\\S+\\s+%\\S+\\s+%\\S+`, 'u').test(blockAliasSpv);
          t.recordCheck('SPIR-V plain { ... } block texture alias rebinding persists after block exit and loads bg_texB.',
            samplesTexB,
            'Expected Stage1PlainBlockTextureAliasCompute SPIR-V to load and sample bg_texB after the plain lexical block.');
        }
      })
    ]
  ].map((entry) => {
    entry = { ...entry, requiresLegacy: false, skipReason: '' };
    if (entry.kind === 'uglc-fixture') {
      return {
        ...entry,
        absoluteSourcePath: buildFixturePath(sourceDir, entry.fixtureDir, entry.sourceFile),
        uglHeadersDir: profile.uglHeadersDir
      };
    }
    return {
      ...entry,
      absoluteSourcePath: buildHarnessPath(sourceDir, entry.sourceFile),
      extraSourcesAbsolutePaths: (entry.extraSources ?? []).map((relativePath) => path.join(sourceDir, relativePath))
    };
  });
}

export function getTestSelection(registry, group = 'all', caseId = '') {
  const allCases = [...registry];
  if (caseId) {
    return allCases.filter((entry) => entry.id === caseId);
  }

  if (group === 'all') {
    const groupOrder = new Map([
      ['smoke', 0],
      ['render-feature', 1],
      ['regressions', 2],
      ['diagnostics', 3],
      ['whitebox', 4],
      ['uglir', 5]
    ]);
    return allCases.sort((left, right) => {
      const leftOrder = groupOrder.get(left.group) ?? 99;
      const rightOrder = groupOrder.get(right.group) ?? 99;
      if (leftOrder !== rightOrder) {
        return leftOrder - rightOrder;
      }
      return left.id.localeCompare(right.id);
    });
  }

  const directMatches = allCases.filter((entry) => entry.group === group);
  if (directMatches.length > 0) {
    return directMatches;
  }
  return allCases.filter((entry) => entry.labels.includes(group));
}
