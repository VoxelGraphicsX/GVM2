#!/usr/bin/env node
import { execFileSync } from 'node:child_process';
import { existsSync, readdirSync, readFileSync, statSync } from 'node:fs';
import path from 'node:path';

const files = execFileSync('git', ['ls-files', '-z'], { encoding: 'utf8' }).split('\0').filter(Boolean);
const roots = new Set(['GVM', 'UGLC', 'cmake', 'tests', 'GVMRHI_Samples', 'GVMRuntime_Samples',
  'GVMRuntime_ThreeSamples', 'licenses', '.github']);
const rootFiles = new Set(['.gitignore', '.gitattributes', 'CMakeLists.txt', 'main.cpp',
  'LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md', 'README.md', 'CHANGELOG.md']);
const failures = [];
const privatePaths = /(?:^|\/)(?:GVMRuntime_AdvancedSamples|\.claude|\.codex_backups|\.vscode|\.idea|\.cache|\.local|node_modules|UGLBin|aibackup|build(?:[-_][^/]*)?)\//u;
const localArtifacts = /(?:^|\/)(?:\.DS_Store|imgui\.ini|AGENTS\.md|CLAUDE\.md)$|\.(?:zip|7z|bak|orig|log|o|a|dylib|dll|exe)$/iu;
const personalDirectory = /(?:\/Users|\/home)\/[A-Za-z0-9_.-]+\/|[A-Za-z]:[\\/]Users[\\/][A-Za-z0-9_.-]+[\\/]/u;
const credential = /-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----|\bAKIA[0-9A-Z]{16}\b|\bgh[pousr]_[A-Za-z0-9]{30,}\b|\bsk-(?:proj-|ant-)?[A-Za-z0-9_-]{32,}\b/u;

for (const file of files) {
  if (!existsSync(file)) continue;
  const root = file.split('/')[0];
  const basename = path.basename(file);
  const legal = file.startsWith('licenses/') || /^(?:LICENSE|NOTICE)(?:\.|$)/u.test(basename) || file === 'THIRD_PARTY_NOTICES.md';
  if ((!roots.has(root) && !rootFiles.has(file)) || privatePaths.test(file) || localArtifacts.test(file) ||
      (!legal && file !== 'README.md' && file !== 'CHANGELOG.md' && /\.(?:md|rst|adoc)$/iu.test(file))) failures.push(`${file}: excluded distribution input`);
  const content = readFileSync(file).toString('utf8');
  if (personalDirectory.test(content)) failures.push(`${file}: personal directory`);
  if (credential.test(content)) failures.push(`${file}: credential signature`);
}
for (const file of ['LICENSE', 'NOTICE', 'THIRD_PARTY_NOTICES.md', 'README.md', 'CHANGELOG.md', '.gitignore', '.gitattributes']) {
  if (!files.includes(file)) failures.push(`${file}: required distribution file is not tracked`);
}
const installCmake = readFileSync('cmake/GVMInstall.cmake', 'utf8');
const collectInstalledHeaders = (cmakeSource) => {
  const headers = new Set();
  const walkHeaders = (dirPath) => {
    if (!existsSync(dirPath)) return;
    for (const entry of readdirSync(dirPath, { withFileTypes: true })) {
      const fullPath = path.posix.join(dirPath, entry.name);
      if (entry.isDirectory()) {
        walkHeaders(fullPath);
      } else if (/\.(?:h|hpp)$/iu.test(entry.name)) {
        headers.add(fullPath);
      }
    }
  };
  for (const block of cmakeSource.matchAll(/install\s*\(([\s\S]*?)\)/gu)) {
    const body = block[1];
    if (/\bFILES\b/u.test(body)) {
      for (const m of body.matchAll(/"\$\{GVM_INSTALL_PROJECT_ROOT\}\/([^"]+\.(?:h|hpp))"/giu)) {
        headers.add(path.posix.normalize(m[1]));
      }
    }
    if (/\bDIRECTORY\b/u.test(body) && /\bDESTINATION\s+"\$\{CMAKE_INSTALL_INCLUDEDIR\}/u.test(body)) {
      for (const m of body.matchAll(/"\$\{GVM_INSTALL_PROJECT_ROOT\}\/([^"]+)"/gu)) {
        const dir = path.posix.normalize(m[1].replace(/\/+$/u, ''));
        if (existsSync(dir) && statSync(dir).isDirectory()) walkHeaders(dir);
      }
    }
  }
  return headers;
};

const installedHeaders = collectInstalledHeaders(installCmake);
const includeSearchRoots = [
  'GVM',
  'GVM/GVMCore',
  'GVM/GVMRHI',
  'GVM/UGLHeaders',
  'GVM/Utils',
  'GVM/third_party/EASTL_Helper',
  'GVM/third_party',
];
const resolveLocalInclude = (fromFile, includeTarget) => {
  const candidates = [
    path.posix.normalize(path.posix.join(path.posix.dirname(fromFile), includeTarget)),
    ...includeSearchRoots.map((root) => path.posix.normalize(path.posix.join(root, includeTarget))),
  ];
  for (const candidate of candidates) {
    if (!candidate.startsWith('..') && existsSync(candidate) && statSync(candidate).isFile()) {
      return candidate;
    }
  }
  return null;
};

const trackedFiles = new Set(files.filter((file) => existsSync(file)));
const visitedHeaders = new Set();
const headerQueue = [...installedHeaders];
while (headerQueue.length > 0) {
  const header = headerQueue.shift();
  if (visitedHeaders.has(header)) continue;
  visitedHeaders.add(header);
  if (!existsSync(header)) {
    failures.push(`${header}: listed in cmake/GVMInstall.cmake but does not exist on disk`);
    continue;
  }
  if (!trackedFiles.has(header)) {
    failures.push(`${header}: installed header is not tracked in Git`);
  }
  const content = readFileSync(header, 'utf8');
  for (const match of content.matchAll(/^\s*#\s*include\s+["<]([^">]+)[">]/gmu)) {
    const resolved = resolveLocalInclude(header, match[1]);
    if (resolved === null) continue;
    if (!installedHeaders.has(resolved)) {
      failures.push(`${header}: includes uninstalled header ${resolved}`);
    } else if (!visitedHeaders.has(resolved)) {
      headerQueue.push(resolved);
    }
  }
}

const runtimeCmakeFiles = [
  'GVM/GVMCore/CMakeLists.txt',
  'GVM/GVMRHI/CMakeLists.txt',
  'GVM/GVMRHI/Private/CMakeLists.txt',
  'GVM/GVMRHI/GVMRHI.Metal/CMakeLists.txt',
  'GVM/GVMRHI/GVMRHI.Vulkan/CMakeLists.txt',
];
for (const cmakeFile of runtimeCmakeFiles) {
  if (!existsSync(cmakeFile)) continue;
  const dir = path.posix.dirname(cmakeFile);
  const content = readFileSync(cmakeFile, 'utf8').replace(/\$\{CMAKE_CURRENT_SOURCE_DIR\}\//gu, '');
  for (const match of content.matchAll(/(?:^|[\s"(])([A-Za-z0-9_./-]+\.(?:cpp|mm|h|hpp))(?=$|[\s")])/gmu)) {
    const rel = match[1];
    if (rel.includes('$') || rel.startsWith('/') || rel.endsWith('GBackendAvailability.hpp')) continue;
    const resolved = path.posix.normalize(path.posix.join(dir, rel));
    if (!existsSync(resolved)) {
      failures.push(`${cmakeFile}: references missing source file ${resolved}`);
    } else if (!trackedFiles.has(resolved)) {
      failures.push(`${cmakeFile}: references untracked source file ${resolved}`);
    }
  }
}
if (!files.length) failures.push('The Git index contains no distribution files.');
if (failures.length) {
  console.error(failures.join('\n'));
  process.exitCode = 1;
} else {
  console.log(`Verified ${files.length} tracked distribution files.`);
}
