#!/usr/bin/env node
import { constants, realpathSync } from "node:fs";
import {
  access,
  chmod,
  copyFile,
  lstat,
  mkdir,
  mkdtemp,
  open,
  readFile,
  readdir,
  realpath,
  rename,
  rm,
  writeFile,
} from "node:fs/promises";
import { createHash, randomUUID } from "node:crypto";
import { spawn } from "node:child_process";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

const CONTROLLER = fileURLToPath(import.meta.url);
const CONTROLLER_DIR = path.dirname(CONTROLLER);
const PROJECT_ROOT = path.resolve(CONTROLLER_DIR, "../..");
const VERSION = 1;
const DEFAULT_PORT = 4173;
const DEFAULT_ROOT = path.join(process.env.HOME || process.env.USERPROFILE || osHome(), "Applications", "Geosatchel Pocket Color");
const DEFAULT_DATA_ROOT = path.join(process.env.HOME || process.env.USERPROFILE || osHome(), "Library", "Application Support", "Geosatchel", "Pocket Color");
const ASSET_NAMES = [
  "index.html",
  "player.mjs",
  "player.css",
  "player-wasm.mjs",
  "player-wasm.wasm",
  "saves.mjs",
];
const PAYLOAD_FILES = [...ASSET_NAMES.map(name => `assets/${name}`), "serve.mjs"].sort();
const BUNDLE_FILES = ["LICENSE", "Play Pocket Color.command", "README.md", "install-macos.mjs", "manifest.json", "payload"].sort();

function osHome() {
  return process.env.HOME || process.cwd();
}

function digest(bytes) {
  return createHash("sha256").update(bytes).digest("hex");
}

function canonicalManifest(label, files) {
  return JSON.stringify({ label, files });
}

function buildIdFor(label, files) {
  return digest(Buffer.from(canonicalManifest(label, files), "utf8"));
}

function validLabel(value) {
  return typeof value === "string" && /^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$/.test(value);
}

function assertBuildId(value) {
  if (typeof value !== "string" || !/^[a-f0-9]{64}$/.test(value)) {
    throw new Error("Build identity is invalid.");
  }
}

function htmlWithBuildLabel(html, label) {
  const meta = `<meta name="geosatchel-build" content="${label}">`;
  const withoutPrior = html.replace(/\s*<meta\s+name=["']geosatchel-build["'][^>]*>/gi, "");
  if (/<head\b[^>]*>/i.test(withoutPrior)) {
    return withoutPrior.replace(/<head\b[^>]*>/i, match => `${match}\n  ${meta}`);
  }
  return `${meta}\n${withoutPrior}`;
}

async function requireRegularFile(file) {
  const info = await lstat(file);
  if (!info.isFile() || info.isSymbolicLink()) throw new Error(`Expected a regular file: ${path.basename(file)}`);
  return info;
}

async function inventoryFiles(root) {
  const files = [];
  async function visit(directory, prefix = "") {
    for (const entry of (await readdir(directory, { withFileTypes: true })).sort((a, b) => a.name.localeCompare(b.name))) {
      if (entry.isSymbolicLink()) throw new Error("Bundle contains a symbolic link.");
      const relative = prefix ? `${prefix}/${entry.name}` : entry.name;
      const absolute = path.join(directory, entry.name);
      if (entry.isDirectory()) await visit(absolute, relative);
      else if (entry.isFile()) files.push(relative);
      else throw new Error("Bundle contains an unsupported filesystem entry.");
    }
  }
  await visit(root);
  return files.sort();
}

function exactList(actual, expected, message) {
  if (actual.length !== expected.length || actual.some((item, index) => item !== expected[index])) {
    throw new Error(message);
  }
}

async function verifyPayload(payloadRoot, manifest, { installed = false } = {}) {
  const payloadInfo = await lstat(payloadRoot);
  if (!payloadInfo.isDirectory() || payloadInfo.isSymbolicLink()) throw new Error("Payload must be a real directory.");
  if (!manifest || Object.keys(manifest).sort().join(",") !== "buildId,files,label,schema" ||
      manifest.schema !== VERSION || !validLabel(manifest.label) || !Array.isArray(manifest.files)) {
    throw new Error("Bundle manifest is invalid.");
  }
  const paths = manifest.files.map(entry => entry?.path);
  exactList(paths, PAYLOAD_FILES, "Bundle manifest file list is not the exact player allowlist.");
  if (manifest.files.some(entry => !entry || Object.keys(entry).sort().join(",") !== "path,sha256" ||
      typeof entry.sha256 !== "string" || !/^[a-f0-9]{64}$/.test(entry.sha256))) {
    throw new Error("Bundle manifest digest is invalid.");
  }
  if (manifest.buildId !== buildIdFor(manifest.label, manifest.files)) throw new Error("Bundle build identity does not match its manifest.");
  const actual = await inventoryFiles(payloadRoot);
  if (installed) {
    const manifestIndex = actual.indexOf("manifest.json");
    if (manifestIndex < 0) throw new Error("Installed version is missing its manifest.");
    actual.splice(manifestIndex, 1);
  }
  exactList(actual, PAYLOAD_FILES, "Payload file inventory does not match the player allowlist.");
  for (const entry of manifest.files) {
    const file = path.join(payloadRoot, ...entry.path.split("/"));
    await requireRegularFile(file);
    if (digest(await readFile(file)) !== entry.sha256) throw new Error(`Payload digest mismatch: ${entry.path}`);
  }
  const directories = (await readdir(payloadRoot, { withFileTypes: true })).filter(entry => entry.isDirectory());
  exactList(directories.map(entry => entry.name).sort(), ["assets"], "Payload directory inventory is invalid.");
  return manifest;
}

async function readBundle(bundlePath) {
  const bundle = path.resolve(bundlePath);
  const info = await lstat(bundle);
  if (!info.isDirectory() || info.isSymbolicLink()) throw new Error("Bundle must be a real directory.");
  const rootEntries = (await readdir(bundle, { withFileTypes: true })).sort((a, b) => a.name < b.name ? -1 : a.name > b.name ? 1 : 0);
  if (rootEntries.some(entry => entry.isSymbolicLink() || (!entry.isFile() && !entry.isDirectory()))) {
    throw new Error("Bundle contains a symbolic link or unsupported entry.");
  }
  exactList(rootEntries.map(entry => entry.name), BUNDLE_FILES, "Bundle top-level inventory is invalid.");
  for (const name of BUNDLE_FILES.filter(name => name !== "payload")) await requireRegularFile(path.join(bundle, name));
  const manifest = JSON.parse(await readFile(path.join(bundle, "manifest.json"), "utf8"));
  await verifyPayload(path.join(bundle, "payload"), manifest);
  return { bundle, manifest };
}

async function writeManifest(file, manifest) {
  await writeFile(file, `${JSON.stringify(manifest, null, 2)}\n`, { flag: "wx", mode: 0o600 });
}

async function packageBundle({ assetsPath, outputPath, label }) {
  if (!validLabel(label)) throw new Error("Build label must use 1–64 letters, digits, dots, underscores or hyphens.");
  const assets = path.resolve(assetsPath);
  const assetInfo = await lstat(assets);
  if (!assetInfo.isDirectory() || assetInfo.isSymbolicLink()) throw new Error("Assets must be a real directory.");
  const actualAssets = await inventoryFiles(assets);
  exactList(actualAssets, [...ASSET_NAMES].sort(), "Assets must contain exactly the six allowlisted player files.");
  for (const name of ASSET_NAMES) await requireRegularFile(path.join(assets, name));

  const output = path.resolve(outputPath);
  const parent = path.dirname(output);
  await mkdir(parent, { recursive: true });
  try {
    await lstat(output);
    throw new Error("Output already exists; packaging never replaces an existing bundle.");
  } catch (error) {
    if (error.code !== "ENOENT") throw error;
  }
  const stage = await makeStage(parent, ".geosatchel-package-");
  try {
    const payload = path.join(stage, "payload");
    await mkdir(path.join(payload, "assets"), { recursive: true });
    for (const name of ASSET_NAMES) {
      let bytes = await readFile(path.join(assets, name));
      if (name === "index.html") bytes = Buffer.from(htmlWithBuildLabel(bytes.toString("utf8"), label));
      await writeFile(path.join(payload, "assets", name), bytes, { flag: "wx", mode: 0o600 });
    }
    await copyFile(path.join(CONTROLLER_DIR, "serve.mjs"), path.join(payload, "serve.mjs"), constants.COPYFILE_EXCL);
    const files = [];
    for (const relative of PAYLOAD_FILES) {
      files.push({ path: relative, sha256: digest(await readFile(path.join(payload, ...relative.split("/")))) });
    }
    const manifest = { schema: VERSION, label, files, buildId: buildIdFor(label, files) };
    await writeManifest(path.join(stage, "manifest.json"), manifest);
    await copyFile(CONTROLLER, path.join(stage, "install-macos.mjs"), constants.COPYFILE_EXCL);
    await copyFile(path.join(CONTROLLER_DIR, "Play Pocket Color.command"), path.join(stage, "Play Pocket Color.command"), constants.COPYFILE_EXCL);
    const readme = (await readFile(path.join(CONTROLLER_DIR, "README.md"), "utf8")).replaceAll("../../LICENSE", "LICENSE");
    await writeFile(path.join(stage, "README.md"), readme, { flag: "wx", mode: 0o600 });
    await copyFile(path.join(PROJECT_ROOT, "LICENSE"), path.join(stage, "LICENSE"), constants.COPYFILE_EXCL);
    await chmod(path.join(stage, "install-macos.mjs"), 0o755);
    await chmod(path.join(stage, "Play Pocket Color.command"), 0o755);
    await readBundle(stage);
    await rename(stage, output);
    return manifest;
  } catch (error) {
    await rm(stage, { recursive: true, force: true });
    throw error;
  }
}

async function makeStage(parent, prefix) {
  await mkdir(parent, { recursive: true });
  return mkdtemp(path.join(parent, prefix));
}

function shellQuote(value) {
  return `'${value.replaceAll("'", "'\\''")}'`;
}

function comparePath(a, b) {
  const relative = path.relative(a, b);
  return relative === "" || (!relative.startsWith(`..${path.sep}`) && relative !== ".." && !path.isAbsolute(relative));
}

async function canonicalCandidate(input) {
  const absolute = path.resolve(input);
  let ancestor = absolute;
  const tail = [];
  while (true) {
    try {
      const real = await realpath(ancestor);
      return path.join(real, ...tail.reverse());
    } catch (error) {
      if (error.code !== "ENOENT") throw error;
      const parent = path.dirname(ancestor);
      if (parent === ancestor) throw error;
      tail.push(path.basename(ancestor));
      ancestor = parent;
    }
  }
}

async function assertDisjointPaths(rootPath, profilePath) {
  const [root, profile] = await Promise.all([canonicalCandidate(rootPath), canonicalCandidate(profilePath)]);
  if (comparePath(root, profile) || comparePath(profile, root)) {
    throw new Error("Install and Chrome profile paths must not overlap.");
  }
}

async function chromeExecutable() {
  const choices = [
    process.env.CHROME_BIN,
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome for Testing",
  ].filter(Boolean);
  for (const candidate of choices) {
    try {
      const real = await realpath(candidate);
      await access(real, constants.X_OK);
      return real;
    } catch { /* Try the next known Chrome location. */ }
  }
  throw new Error("Google Chrome was not found. Set CHROME_BIN to the installed Google Chrome executable, then retry.");
}

async function resolvePrerequisites() {
  const [nodePath, chromePath] = await Promise.all([realpath(process.execPath), chromeExecutable()]);
  const major = Number(process.versions.node.split(".")[0]);
  if (major < 22) throw new Error(`Node.js 22 or later is required (found ${process.versions.node}).`);
  return { nodePath, chromePath };
}

async function profileMarkerState(profilePath) {
  try {
    const info = await lstat(profilePath);
    if (!info.isDirectory() || info.isSymbolicLink()) throw new Error("Chrome profile path must be a real directory.");
    const contents = await readdir(profilePath);
    const markerPath = path.join(profilePath, ".geosatchel-player-profile");
    if (contents.includes(".geosatchel-player-profile")) {
      const markerInfo = await lstat(markerPath);
      if (!markerInfo.isFile() || markerInfo.isSymbolicLink()) throw new Error("Existing Chrome profile has an invalid Geosatchel ownership marker.");
      const marker = JSON.parse(await readFile(markerPath, "utf8"));
      if (marker.schema === VERSION && marker.profile === profilePath) return { exists: true, owned: true };
      throw new Error("Existing Chrome profile has an invalid Geosatchel ownership marker.");
    }
    if (contents.length) throw new Error("Refusing to use an existing unrelated Chrome profile.");
    return { exists: true, owned: false };
  } catch (error) {
    if (error.code === "ENOENT") return { exists: false, owned: false };
    throw error;
  }
}

async function initializeProfile(profilePath) {
  const before = await profileMarkerState(profilePath);
  let madeDirectory = false;
  let madeMarker = false;
  if (!before.exists) {
    await mkdir(profilePath, { recursive: false, mode: 0o700 });
    madeDirectory = true;
  }
  if (!before.owned) {
    await writeFile(path.join(profilePath, ".geosatchel-player-profile"), `${JSON.stringify({ schema: VERSION, profile: profilePath })}\n`, { flag: "wx", mode: 0o600 });
    madeMarker = true;
  }
  return async () => {
    if (madeMarker) await rm(path.join(profilePath, ".geosatchel-player-profile"), { force: true });
    if (madeDirectory) await rm(profilePath, { recursive: false, force: true });
  };
}

async function writeSettings(file, settings) {
  await writeFile(file, `${JSON.stringify(settings, null, 2)}\n`, { flag: "wx", mode: 0o600 });
}

async function installBundle({ bundlePath, rootInput = DEFAULT_ROOT, dataInput = DEFAULT_DATA_ROOT, port = DEFAULT_PORT }) {
  if (!Number.isInteger(port) || port < 1 || port > 65535) throw new Error("Port must be from 1 through 65535.");
  const { bundle, manifest } = await readBundle(bundlePath);
  const root = path.resolve(rootInput);
  const dataRoot = path.resolve(dataInput);
  const profile = path.join(dataRoot, "Chrome");
  await assertDisjointPaths(root, profile);
  const profileBefore = await profileMarkerState(profile);
  const prerequisites = await resolvePrerequisites();
  const parent = path.dirname(root);
  await mkdir(parent, { recursive: true });
  try {
    await lstat(root);
    throw new Error("Install path already exists; use the installed update command instead of replacing it.");
  } catch (error) {
    if (error.code !== "ENOENT") throw error;
  }
  const installLock = path.join(parent, `.${path.basename(root)}.install-lock`);
  const lock = await open(installLock, "wx", 0o600).catch(error => {
    if (error.code === "EEXIST") throw new Error("Another installation is already using this path.");
    throw error;
  });
  await lock.close();
  let stage;
  let undoProfile = async () => {};
  try {
    stage = await makeStage(parent, `.${path.basename(root)}.stage-`);
    const settings = {
      schema: VERSION,
      port,
      origin: `http://127.0.0.1:${port}`,
      dataRoot,
      profile,
      nodePath: prerequisites.nodePath,
      chromePath: prerequisites.chromePath,
    };
    await writeSettings(path.join(stage, "settings.json"), settings);
    await mkdir(path.join(stage, "versions"), { mode: 0o700 });
    await copyStableBundle(bundle, stage, prerequisites.nodePath);
    const versionPath = path.join(stage, "versions", manifest.buildId);
    await mkdir(versionPath, { mode: 0o700 });
    await copyPayload(bundle, versionPath);
    await writeSelectorFile(path.join(stage, "state.json"), { schema: VERSION, current: manifest.buildId, previous: null });
    await verifyVersion(versionPath, manifest.buildId);
    await mkdir(dataRoot, { recursive: true, mode: 0o700 });
    undoProfile = await initializeProfile(profile);
    await rename(stage, root);
    return { manifest, settings };
  } catch (error) {
    if (stage) await rm(stage, { recursive: true, force: true });
    if (!profileBefore.owned) await undoProfile().catch(() => {});
    throw error;
  } finally {
    await rm(installLock, { force: true });
  }
}

async function copyStableBundle(bundle, destination, nodePath) {
  await copyFile(path.join(bundle, "install-macos.mjs"), path.join(destination, "install-macos.mjs"), constants.COPYFILE_EXCL);
  await chmod(path.join(destination, "install-macos.mjs"), 0o755);
  let command = await readFile(path.join(bundle, "Play Pocket Color.command"), "utf8");
  if (!command.includes("__GEOSATCHEL_NODE__")) throw new Error("Launcher template has no Node path slot.");
  command = command.replace("__GEOSATCHEL_NODE__", shellQuote(nodePath));
  await writeFile(path.join(destination, "Play Pocket Color.command"), command, { flag: "wx", mode: 0o700 });
  await copyFile(path.join(bundle, "README.md"), path.join(destination, "README.md"), constants.COPYFILE_EXCL);
  await copyFile(path.join(bundle, "LICENSE"), path.join(destination, "LICENSE"), constants.COPYFILE_EXCL);
}

async function copyPayload(bundle, destination) {
  const source = path.join(bundle, "payload");
  await mkdir(path.join(destination, "assets"), { recursive: false, mode: 0o700 });
  for (const name of ASSET_NAMES) await copyFile(path.join(source, "assets", name), path.join(destination, "assets", name), constants.COPYFILE_EXCL);
  await copyFile(path.join(source, "serve.mjs"), path.join(destination, "serve.mjs"), constants.COPYFILE_EXCL);
  await copyFile(path.join(bundle, "manifest.json"), path.join(destination, "manifest.json"), constants.COPYFILE_EXCL);
  await chmod(path.join(destination, "serve.mjs"), 0o600);
}

async function writeSelectorFile(file, state) {
  await writeFile(file, `${JSON.stringify(state, null, 2)}\n`, { flag: "wx", mode: 0o600 });
}

export async function publishSelector(stateFile, nextState, { renameFile = rename } = {}) {
  const file = path.resolve(stateFile);
  const directory = path.dirname(file);
  const current = await readSelector(file);
  validateSelector(nextState);
  if (!current) throw new Error("Install selector is missing.");
  const temporary = path.join(directory, `.state-${randomUUID()}.tmp`);
  try {
    await writeSelectorFile(temporary, nextState);
    const verified = await readSelector(temporary);
    if (JSON.stringify(verified) !== JSON.stringify(nextState)) throw new Error("Temporary selector did not verify.");
    await renameFile(temporary, file);
  } catch (error) {
    await rm(temporary, { force: true }).catch(() => {});
    throw error;
  }
}

function validateSelector(state) {
  if (!state || Object.keys(state).sort().join(",") !== "current,previous,schema" || state.schema !== VERSION) {
    throw new Error("Install selector is invalid.");
  }
  assertBuildId(state.current);
  if (state.previous !== null) assertBuildId(state.previous);
}

async function readSelector(file) {
  const raw = JSON.parse(await readFile(file, "utf8"));
  validateSelector(raw);
  return raw;
}

async function readSettings(root) {
  const file = path.join(root, "settings.json");
  const settings = JSON.parse(await readFile(file, "utf8"));
  const settingKeys = ["chromePath", "dataRoot", "nodePath", "origin", "port", "profile", "schema"].sort();
  if (!settings || Object.keys(settings).sort().join(",") !== settingKeys.join(",") ||
      settings.schema !== VERSION || !Number.isInteger(settings.port) || settings.port < 1 || settings.port > 65535 ||
      settings.origin !== `http://127.0.0.1:${settings.port}` || typeof settings.profile !== "string" ||
      typeof settings.dataRoot !== "string" || settings.profile !== path.join(settings.dataRoot, "Chrome") ||
      typeof settings.nodePath !== "string" || typeof settings.chromePath !== "string" ||
      ![settings.profile, settings.dataRoot, settings.nodePath, settings.chromePath].every(value => path.isAbsolute(value))) {
    throw new Error("Install settings are invalid.");
  }
  await assertDisjointPaths(root, settings.profile);
  return settings;
}

async function verifyVersion(directory, expectedBuildId) {
  const manifestFile = path.join(directory, "manifest.json");
  await requireRegularFile(manifestFile);
  const manifest = JSON.parse(await readFile(manifestFile, "utf8"));
  if (expectedBuildId && manifest.buildId !== expectedBuildId) throw new Error("Selected build identity changed.");
  await verifyPayload(directory, manifest, { installed: true });
  return manifest;
}

async function currentInstall(root = path.dirname(CONTROLLER)) {
  const installRoot = path.resolve(root);
  const settings = await readSettings(installRoot);
  const state = await readSelector(path.join(installRoot, "state.json"));
  const versionPath = path.join(installRoot, "versions", state.current);
  const manifest = await verifyVersion(versionPath, state.current);
  return { root: installRoot, settings, state, versionPath, manifest };
}

async function acquireOperationLock(root) {
  const lockPath = path.join(root, ".operation-lock");
  try {
    const file = await open(lockPath, "wx", 0o600);
    await file.writeFile(`${process.pid}\n`);
    await file.close();
    return async () => rm(lockPath, { force: true });
  } catch (error) {
    if (error.code === "EEXIST") throw new Error("Another install update or rollback is in progress.");
    throw error;
  }
}

async function updateInstall(bundlePath, root = path.dirname(CONTROLLER), { selectorPublish = publishSelector } = {}) {
  const installRoot = path.resolve(root);
  const bundle = await readBundle(bundlePath);
  const release = await acquireOperationLock(installRoot);
  let stage;
  try {
    const settings = await readSettings(installRoot);
    const statePath = path.join(installRoot, "state.json");
    const state = await readSelector(statePath);
    if (bundle.manifest.buildId === state.current) return { manifest: bundle.manifest, state, duplicate: true };
    const versions = path.join(installRoot, "versions");
    const target = path.join(versions, bundle.manifest.buildId);
    try {
      const info = await lstat(target);
      if (!info.isDirectory() || info.isSymbolicLink()) throw new Error("Existing version path is not a real directory.");
      await verifyVersion(target, bundle.manifest.buildId);
    } catch (error) {
      if (error.code !== "ENOENT") throw error;
      stage = await makeStage(versions, `.stage-${process.pid}-`);
      await copyPayload(bundle.bundle, stage);
      await verifyVersion(stage, bundle.manifest.buildId);
      await rename(stage, target);
      stage = undefined;
    }
    const nextState = { schema: VERSION, current: bundle.manifest.buildId, previous: state.current };
    await selectorPublish(statePath, nextState);
    return { manifest: bundle.manifest, state: nextState, duplicate: false, settings };
  } finally {
    if (stage) await rm(stage, { recursive: true, force: true }).catch(() => {});
    await release();
  }
}

async function rollbackInstall(root = path.dirname(CONTROLLER)) {
  const installRoot = path.resolve(root);
  const release = await acquireOperationLock(installRoot);
  try {
    const statePath = path.join(installRoot, "state.json");
    const state = await readSelector(statePath);
    if (!state.previous) throw new Error("No previous player build is available to roll back to.");
    await verifyVersion(path.join(installRoot, "versions", state.previous), state.previous);
    const nextState = { schema: VERSION, current: state.previous, previous: state.current };
    await publishSelector(statePath, nextState);
    return { state: nextState, manifest: await verifyVersion(path.join(installRoot, "versions", nextState.current)) };
  } finally {
    await release();
  }
}

function validateChromeProfile(profilePath) {
  return profileMarkerState(profilePath).then(state => {
    if (!state.exists || !state.owned) throw new Error("Dedicated Chrome profile is missing its Geosatchel ownership marker.");
    return state;
  });
}

async function startServer(root, port) {
  const { createPlayerServer } = await import(pathToFileURL(path.join(root, "serve.mjs")));
  return createPlayerServer({ root: path.join(root, "assets"), port });
}

async function serveInstalled(root = path.dirname(CONTROLLER)) {
  const selected = await currentInstall(root);
  let server;
  try {
    server = await startServer(selected.versionPath, selected.settings.port);
  } catch (error) {
    if (error.code === "EADDRINUSE") {
      throw new Error(`Port conflict at ${selected.settings.origin}. Close the app using this origin, then retry; the selected build and Chrome profile were not changed.`);
    }
    throw error;
  }
  const ready = { event: "ready", origin: selected.settings.origin, buildId: selected.manifest.buildId };
  process.stdout.write(`${JSON.stringify(ready)}\n`);
  await new Promise(resolveClose => {
    let closing = false;
    const close = () => {
      if (closing) return;
      closing = true;
      server.closeAllConnections?.();
      server.close(() => resolveClose());
    };
    process.once("SIGINT", close);
    process.once("SIGTERM", close);
  });
}

async function launchInstalled(root = path.dirname(CONTROLLER)) {
  const selected = await currentInstall(root);
  let server;
  try {
    server = await startServer(selected.versionPath, selected.settings.port);
  } catch (error) {
    if (error.code === "EADDRINUSE") {
      throw new Error(`Port conflict at ${selected.settings.origin}. Close the app using this origin, then retry; the selected build and Chrome profile were not changed.`);
    }
    throw error;
  }
  const lockPath = path.join(selected.settings.dataRoot, ".player-launch.lock");
  let lock;
  let ownsLock = false;
  let chrome;
  let closeServer = () => new Promise(resolveClose => {
    server.closeAllConnections?.();
    server.close(resolveClose);
  });
  try {
    lock = await open(lockPath, "wx", 0o600).catch(error => {
      if (error.code === "EEXIST") throw new Error("The dedicated player is already running. Quit its Chrome window before launching again.");
      throw error;
    });
    ownsLock = true;
    await lock.writeFile(`${process.pid}\n`);
    await lock.close();
    await validateChromeProfile(selected.settings.profile);
    for (const singleton of ["SingletonLock", "SingletonCookie", "SingletonSocket"]) {
      try {
        await lstat(path.join(selected.settings.profile, singleton));
        throw new Error("The dedicated Chrome profile is already open. Quit that Chrome session before launching again.");
      } catch (error) {
        if (error.code !== "ENOENT") throw error;
      }
    }
    process.stdout.write(`${JSON.stringify({ event: "ready", origin: selected.settings.origin, buildId: selected.manifest.buildId })}\n`);
    chrome = spawn(selected.settings.chromePath, [
      `--user-data-dir=${selected.settings.profile}`,
      `--app=${selected.settings.origin}/`,
      "--no-first-run",
      "--no-default-browser-check",
    ], { stdio: "ignore", detached: false });
    await new Promise((resolveSpawn, rejectSpawn) => {
      chrome.once("spawn", resolveSpawn);
      chrome.once("error", rejectSpawn);
    });
    const chromeExitCode = await new Promise((resolveExit, rejectExit) => {
      chrome.once("error", rejectExit);
      chrome.once("exit", (code, signal) => {
        if (signal) resolveExit(null);
        else resolveExit(code);
      });
      process.once("SIGINT", () => { if (chrome && chrome.exitCode === null) chrome.kill("SIGTERM"); });
      process.once("SIGTERM", () => { if (chrome && chrome.exitCode === null) chrome.kill("SIGTERM"); });
    });
    if (chromeExitCode !== null && chromeExitCode !== 0) {
      throw new Error(`Google Chrome exited with status ${chromeExitCode}. Check the dedicated player profile and Chrome installation.`);
    }
  } finally {
    if (chrome && chrome.exitCode === null && !chrome.killed) chrome.kill("SIGTERM");
    await closeServer();
    if (ownsLock) await rm(lockPath, { force: true }).catch(() => {});
  }
}

function parseFlags(args, allowed) {
  const values = new Map();
  for (let index = 0; index < args.length; index += 1) {
    const flag = args[index];
    if (!allowed.includes(flag) || values.has(flag) || index + 1 >= args.length || args[index + 1].startsWith("--")) {
      throw new Error(`Expected command arguments: ${allowed.join(" ")}`);
    }
    values.set(flag, args[++index]);
  }
  return values;
}

function requireFlag(values, key) {
  const value = values.get(key);
  if (!value) throw new Error(`Missing required argument ${key}.`);
  return value;
}

async function runCli() {
  try {
    const [command, ...args] = process.argv.slice(2);
    if (command === "package") {
      const flags = parseFlags(args, ["--assets", "--output", "--label"]);
      const manifest = await packageBundle({
        assetsPath: requireFlag(flags, "--assets"),
        outputPath: requireFlag(flags, "--output"),
        label: requireFlag(flags, "--label"),
      });
      process.stdout.write(`Packaged ${manifest.label} (${manifest.buildId})\n`);
      return;
    }
    if (command === "install") {
      const flags = parseFlags(args, ["--bundle", "--root", "--data-root", "--port"]);
      const portText = flags.get("--port") ?? String(DEFAULT_PORT);
      if (!/^[0-9]{1,5}$/.test(portText)) throw new Error("Port must be from 1 through 65535.");
      const result = await installBundle({
        bundlePath: requireFlag(flags, "--bundle"),
        rootInput: flags.get("--root") ?? DEFAULT_ROOT,
        dataInput: flags.get("--data-root") ?? DEFAULT_DATA_ROOT,
        port: Number(portText),
      });
      process.stdout.write(`Installed ${result.manifest.label} (${result.manifest.buildId})\n`);
      return;
    }
    if (command === "update") {
      const flags = parseFlags(args, ["--bundle"]);
      const result = await updateInstall(requireFlag(flags, "--bundle"));
      process.stdout.write(`${result.duplicate ? "Already selected" : "Updated to"} ${result.manifest.label} (${result.manifest.buildId})\n`);
      return;
    }
    if (command === "rollback" && args.length === 0) {
      const result = await rollbackInstall();
      process.stdout.write(`Rolled back to ${result.manifest.label} (${result.manifest.buildId})\n`);
      return;
    }
    if (command === "serve" && args.length === 0) return await serveInstalled();
    if (command === "launch" && args.length === 0) return await launchInstalled();
    throw new Error("Usage: package | install | update | rollback | serve | launch");
  } catch (error) {
    process.stderr.write(`${error?.message || "Player operation failed."}\n`);
    process.exitCode = 1;
  }
}

if (process.argv[1]) {
  try {
    if (realpathSync(process.argv[1]) === realpathSync(CONTROLLER)) void runCli();
  } catch { /* Imported for tests or a caller with a removed entry point. */ }
}

export const __test = { buildIdFor, canonicalManifest, digest, packageBundle, readBundle, updateInstall, verifyVersion };
