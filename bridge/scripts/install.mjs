#!/usr/bin/env node
/**
 * Clean-host installer / uninstaller for the claw-nx OpenClaw adapter plugin.
 * Copies only public runtime files and explicitly excludes secrets, env files, and databases.
 */

import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const BRIDGE_ROOT = path.resolve(HERE, "..");
const RUNTIME_ENTRIES = ["package.json", "openclaw.plugin.json", "README.md", "src", "console"];
const FORBIDDEN_PATTERNS = [/^\.env(\.|$)/i, /secrets/i, /credentials/i, /keyring/i, /\.sqlite/i, /\.db$/i, /\.key$/i, /\.pem$/i];

function isForbidden(name) {
  return FORBIDDEN_PATTERNS.some((rx) => rx.test(name));
}

function copyFiltered(src, dst) {
  const stat = fs.lstatSync(src);
  if (stat.isSymbolicLink()) throw new Error("Refusing to package a symlink");
  if (stat.isDirectory()) {
    fs.mkdirSync(dst, { recursive: true });
    for (const entry of fs.readdirSync(src)) {
      if (isForbidden(entry)) {
        continue;
      }
      copyFiltered(path.join(src, entry), path.join(dst, entry));
    }
    return;
  }
  if (!isForbidden(path.basename(src))) {
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    fs.copyFileSync(src, dst);
  }
}

function checkDestination(dest) {
  if (!fs.existsSync(dest)) return;
  if (!fs.lstatSync(dest).isDirectory() || dest === BRIDGE_ROOT) {
    throw new Error("Expected a separate plugin directory");
  }
  if (!fs.readdirSync(dest).length) return;
  const manifest = path.join(dest, "openclaw.plugin.json");
  if (!fs.existsSync(manifest) || JSON.parse(fs.readFileSync(manifest, "utf8")).id !== "claw-nx-adapter") {
    throw new Error("Refusing to replace an unrelated directory");
  }
}

export function installPlugin({ targetDir }) {
  if (!targetDir) {
    throw new Error("targetDir is required");
  }
  const dest = path.resolve(targetDir);
  checkDestination(dest);
  fs.mkdirSync(path.dirname(dest), { recursive: true });
  const work = fs.mkdtempSync(dest + ".install-");
  const staged = path.join(work, "new");
  const backup = path.join(work, "previous");
  try {
    copyRuntime(staged);
    if (fs.existsSync(dest)) fs.renameSync(dest, backup);
    try {
      fs.renameSync(staged, dest);
    } catch (error) {
      if (fs.existsSync(backup)) fs.renameSync(backup, dest);
      throw error;
    }
    fs.rmSync(backup, { recursive: true, force: true });
  } finally {
    // Keep the backup if the restore itself failed.
    if (!fs.existsSync(backup)) fs.rmSync(work, { recursive: true, force: true });
  }
  return { installedDir: dest, entries: [...RUNTIME_ENTRIES, "hub-docs"] };
}

function copyRuntime(dest) {
  for (const rel of RUNTIME_ENTRIES) {
    const src = path.join(BRIDGE_ROOT, rel);
    copyFiltered(src, path.join(dest, rel));
  }
  // Ship only the offline pages linked from the console, never the entire docs tree.
  const pages = ["overview.html", "storyboard.md", "codelab-qnx-slow-fetch-vs-rule.md",
    "qnx-technologies.md", "fault-matrix-report.md", "readiness-review.md"];
  for (const page of pages) {
    copyFiltered(path.resolve(BRIDGE_ROOT, "../docs", page), path.join(dest, "hub-docs", page));
  }
}

export function uninstallPlugin({ targetDir, dbPath = null }) {
  if (!targetDir) {
    throw new Error("targetDir is required");
  }
  const dest = path.resolve(targetDir);
  checkDestination(dest);
  const removed = fs.existsSync(dest);
  fs.rmSync(dest, { recursive: true, force: true });

  if (dbPath) {
    for (const suffix of ["", "-wal", "-shm"]) {
      fs.rmSync(`${dbPath}${suffix}`, { force: true });
    }
  }
  return { removed, targetDir: dest };
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const mode = process.argv[2];
  const targetDir = process.argv[3];
  const dbPath = process.argv[4] || null;
  if (mode === "--install" && targetDir) {
    const res = installPlugin({ targetDir });
    console.log(`Installed claw-nx-adapter to ${res.installedDir}`);
  } else if (mode === "--uninstall" && targetDir) {
    const res = uninstallPlugin({ targetDir, dbPath });
    console.log(`Uninstalled claw-nx-adapter from ${res.targetDir} (existed=${res.removed})`);
  } else {
    console.error("Usage: install.mjs --install <targetDir> | --uninstall <targetDir> [dbPath]");
    process.exit(2);
  }
}
