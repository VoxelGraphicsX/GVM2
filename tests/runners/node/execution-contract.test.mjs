import test from 'node:test';
import { getTestRegistry, getTestSelection } from './test-registry.mjs';
import assert from 'node:assert/strict';
import {
  detectSanitizerDiagnostics,
  inspectGoogleTestReport,
  inspectReadbackReport,
  requiredUglirTargets,
  validateUglirSelection
} from './execution-contract.mjs';

test('UGLIR is required as the sole shader pipeline', () => {
  const registry = requiredUglirTargets.map(target => ({ target, group: 'uglir' }));
  assert.doesNotThrow(() => validateUglirSelection(false, registry, registry, true));
  assert.throws(() => validateUglirSelection(false, registry.slice(1), registry, true), /not registered/);
  assert.throws(() => validateUglirSelection(false, registry, registry.slice(1), true), /omits required/);
  assert.throws(() => validateUglirSelection(false, registry, [], true), /no executable/);
  assert.throws(() => validateUglirSelection(false, [...registry, registry[0]], registry), /duplicate/);
});

test('real test registry has unique targets and covers all required UGLIR targets for all and uglir groups', () => {
  const registry = getTestRegistry('/source', '/build', { backend: 'metal' });
  const allSelection = getTestSelection(registry, 'all');
  const uglirSelection = getTestSelection(registry, 'uglir');
  assert.doesNotThrow(() => validateUglirSelection(false, registry, allSelection, true));
  assert.doesNotThrow(() => validateUglirSelection(false, registry, uglirSelection, true));
});

test('sanitizer diagnostics are detected reliably and clean logs pass', () => {
  assert.equal(detectSanitizerDiagnostics('[  PASSED  ] 12 tests.\n').detected, false);
  for (const sample of [
    '==1234==ERROR: AddressSanitizer: heap-use-after-free on address 0x10',
    'WARNING: ThreadSanitizer: data race (pid=1234)',
    'GVM/GVMRHI/GVMRHI.hpp:42:9: runtime error: signed integer overflow',
    'SUMMARY: UndefinedBehaviorSanitizer: undefined-behavior foo.cpp:10:5'
  ]) {
    const result = detectSanitizerDiagnostics(sample);
    assert.equal(result.detected, true, sample);
    assert.equal(result.matches.length, 1, sample);
  }
});

test('missing, empty and incomplete GoogleTest reports cannot pass', () => {
  assert.throws(() => inspectGoogleTestReport(null), /did not report/);
  assert.throws(() => inspectGoogleTestReport({ tests: 0, testsuites: [] }), /did not report/);
  assert.throws(() => inspectGoogleTestReport({ tests: 1, testsuites: [] }), /count mismatch/);
});

test('execution counts distinguish passed, failed and skipped cases', () => {
  const report = { tests: 3, testsuites: [{ testsuite: [
    { status: 'RUN', result: 'COMPLETED' },
    { status: 'RUN', result: 'COMPLETED', failures: [{ failure: 'wrong value' }] },
    { status: 'RUN', result: 'SKIPPED' }
  ] }] };
  assert.deepEqual(inspectGoogleTestReport(report), { registered: 3, executed: 2, failures: 1, skipped: 1 });
});

test('sustained readback requires real duration, iterations, backend and correct values', () => {
  const valid = { status: 'RUN', result: 'COMPLETED', backend: 'metal', readback_duration_ms: '1800000', readback_iterations: '3000000' };
  const report = { tests: 1, testsuites: [{ testsuite: [valid] }] };
  assert.deepEqual(inspectReadbackReport(report, 'metal', 1800000), [valid]);
  for (const invalid of [
    { readback_duration_ms: undefined }, { readback_duration_ms: 'NaN' }, { readback_duration_ms: '1799999' },
    { readback_iterations: undefined }, { readback_iterations: 'NaN' }, { readback_iterations: '1' },
    { backend: 'vulkan' }, { result: 'SKIPPED' }, { failures: [{ failure: 'wrong result' }] }
  ]) {
    report.testsuites[0].testsuite = [{ ...valid, ...invalid }];
    assert.throws(() => inspectReadbackReport(report, 'metal', 1800000));
  }
});

/** Verifies that runtime backend selection reaches every backend-dependent executable as arguments. */
test('backend selection is passed explicitly to runtime executables', () => {
  for (const backend of ['metal', 'vulkan']) {
    const registry = getTestRegistry('/source', '/build', { backend });
    for (const entry of registry) {
      if (!entry.environment?.GVM_TEST_RHI_BACKEND) continue;
      const args = entry.args ?? [];
      const index = args.indexOf('--gvm-backend');
      assert.ok(index >= 0, entry.target);
      assert.equal(args[index + 1], backend, entry.target);
    }
  }
});
