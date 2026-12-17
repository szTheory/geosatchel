import assert from "node:assert/strict";
import { chmod, cp, lstat, mkdtemp, mkdir, readFile, readdir, rm, writeFile } from "node:fs/promises";
import { createServer as createNetServer } from "node:net";
import { createServer as createHttpServer, request as httpRequest } from "node:http";
import { once } from "node:events";
import os from "node:os";
import path from "node:path";
import { spawn, spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { fileURLToPath, pathToFileURL } from "node:url";
import test from "node:test";

const projectRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const sourceController = path.join(projectRoot, "sdk/web-player/install-macos.mjs");
const controller = process.env.GEOSATCHEL_PLAYER_CONTROLLER || sourceController;
const smokeMode = process.env.GEOSATCHEL_INSTALLED_SMOKE === "1";
const testFull = (name, fn) => test(name, { skip: smokeMode }, fn);
const allowlisted = [
  "index.html",
  "player.mjs",
  "player.css",
  "player-wasm.mjs",
  "player-wasm.wasm",
  "saves.mjs",
];
const hash = value => createHash("sha256").update(value).digest("hex");
let taskRoot;
const ownedHosts = new Set();

test.before(async () => {
  if (process.env.PHASE23_WORK) {
    await mkdir(process.env.PHASE23_WORK, { recursive: true });
    taskRoot = await mkdtemp(path.join(process.env.PHASE23_WORK, "installed-player-test-"));
  } else {
    taskRoot = await mkdtemp(path.join(os.tmpdir(), "geosatchel-installed-player-"));
  }
});

test.after(async () => {
  await Promise.all([...ownedHosts].map(stopHost));
  if (taskRoot) await rm(taskRoot, { recursive: true, force: true });
});

function runCli(args, { controllerPath = controller, env = {}, cwd = taskRoot } = {}) {
  return spawnSync(process.execPath, [controllerPath, ...args], {
    cwd,
    env: { ...process.env, ...env },
    encoding: "utf8",
    timeout: 10000,
  });
}

async function makeBundleFromAssets(label, suffix, assets) {
  const base = path.join(taskRoot, `build ${suffix}`);
  const bundle = path.join(base, "Geosatchel Pocket Color bundle");
  await mkdir(base, { recursive: true });
  const result = runCli(["package", "--assets", assets, "--output", bundle, "--label", label]);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  return { bundle, manifest: JSON.parse(await readFile(path.join(bundle, "manifest.json"), "utf8")), assets };
}

async function makeBundle(label, suffix = label) {
  const assets = path.join(taskRoot, `fixture assets ${suffix}`);
  await mkdir(assets, { recursive: true });
  await writeFile(path.join(assets, "index.html"), "<!doctype html><html><head><title>Pocket Color</title></head><body>player</body></html>\n");
  for (const name of allowlisted.slice(1)) await writeFile(path.join(assets, name), `fixture:${label}:${name}\n`);
  return makeBundleFromAssets(label, suffix, assets);
}

async function freePort() {
  const server = createNetServer();
  await new Promise((resolve, reject) => server.once("error", reject).listen(0, "127.0.0.1", resolve));
  const port = server.address().port;
  await new Promise(resolve => server.close(resolve));
  return port;
}

async function makeFakeChrome(name, exitCode = 0) {
  const file = path.join(taskRoot, name);
  const marker = path.join(taskRoot, `${name}.started`);
  const quoted = marker.replaceAll("'", "'\\''");
  await writeFile(file, `#!/bin/sh\n: > '${quoted}'\nexit ${exitCode}\n`);
  await chmod(file, 0o700);
  return { file, marker };
}

async function install({ bundle, rootName = "installed player", dataName = "player data", port, chrome }) {
  const root = path.join(taskRoot, rootName);
  const dataRoot = path.join(taskRoot, dataName);
  const result = runCli(["install", "--bundle", bundle, "--root", root, "--data-root", dataRoot, "--port", String(port)], {
    env: { CHROME_BIN: chrome.file },
  });
  assert.equal(result.status, 0, result.stderr || result.stdout);
  return { root, dataRoot, profile: path.join(dataRoot, "Chrome"), controllerPath: path.join(root, "install-macos.mjs") };
}

async function startHost(controllerPath) {
  const child = spawn(process.execPath, [controllerPath, "serve"], { cwd: taskRoot, stdio: ["ignore", "pipe", "pipe"] });
  ownedHosts.add(child);
  let output = "";
  let readyResolve;
  let readyReject;
  const readyPromise = new Promise((resolve, reject) => { readyResolve = resolve; readyReject = reject; });
  const timer = setTimeout(() => readyReject(new Error(`Host did not report readiness: ${output}`)), 5000);
  child.stdout.setEncoding("utf8");
  child.stderr.setEncoding("utf8");
  child.stdout.on("data", chunk => {
    output += chunk;
    for (const line of output.split("\n")) {
      if (!line.trim()) continue;
      try {
        const value = JSON.parse(line);
        if (value.event === "ready") readyResolve(value);
      } catch { /* Keep waiting for a complete JSON line. */ }
    }
  });
  child.stderr.on("data", chunk => { output += chunk; });
  child.once("error", readyReject);
  child.once("exit", (code, signal) => readyReject(new Error(`Host exited before readiness (${code ?? signal}): ${output}`)));
  try {
    const ready = await readyPromise;
    assert.match(ready.origin, /^http:\/\/127\.0\.0\.1:[0-9]+$/);
    return { child, ...ready };
  } catch (error) {
    await stopHost(child);
    throw error;
  } finally {
    clearTimeout(timer);
  }
}

async function stopHost(host) {
  const child = host?.child ?? host;
  if (!child || !ownedHosts.has(child)) return;
  if (child.exitCode === null && child.signalCode === null) child.kill("SIGTERM");
  if (child.exitCode === null && child.signalCode === null) await once(child, "exit");
  ownedHosts.delete(child);
}

async function assertServesManifest(origin, bundle, manifest) {
  const responseDigests = {};
  for (const entry of manifest.files.filter(file => file.path.startsWith("assets/"))) {
    const name = entry.path.slice("assets/".length);
    const response = await fetch(`${origin}/${name}`);
    assert.equal(response.status, 200, name);
    const body = Buffer.from(await response.arrayBuffer());
    assert.equal(hash(body), entry.sha256, name);
    assert.deepEqual(body, await readFile(path.join(bundle, "payload", ...entry.path.split("/"))));
    responseDigests[`/${name}`] = hash(body);
  }
  assert.equal((await fetch(`${origin}/not-allowlisted`)).status, 404);
  assert.equal((await fetch(`${origin}/serve.mjs`)).status, 404);
  const head = await fetch(`${origin}/player.css`, { method: "HEAD" });
  assert.equal(head.status, 200);
  assert.equal(Buffer.from(await head.arrayBuffer()).length, 0);
  const port = new URL(origin).port;
  const wrongHostStatus = await new Promise((resolve, reject) => {
    const request = httpRequest({ hostname: "127.0.0.1", port: Number(port), path: "/index.html", headers: { Host: `localhost:${port}` } }, response => {
      response.resume();
      response.once("end", () => resolve(response.statusCode));
    });
    request.once("error", reject);
    request.end();
  });
  assert.equal(wrongHostStatus, 403);
  return responseDigests;
}

async function cloneBundle(source, target) {
  await cp(source, target, { recursive: true });
  return target;
}

testFull("packages the allowlisted assets with a build identity", async t => {
  const { bundle, manifest } = await makeBundle("phase23-a");
  assert.equal(manifest.label, "phase23-a");
  assert.deepEqual(manifest.files.map(entry => entry.path), [
    ...allowlisted.map(name => `assets/${name}`), "serve.mjs",
  ].sort());
  assert.equal(manifest.buildId, hash(JSON.stringify({ label: manifest.label, files: manifest.files })));
  const html = await readFile(path.join(bundle, "payload", "assets", "index.html"), "utf8");
  assert.match(html, /<meta name="geosatchel-build" content="phase23-a">/);
  for (const item of manifest.files) assert.equal(item.sha256, hash(await readFile(path.join(bundle, "payload", ...item.path.split("/")))));
});

test("packages and serves real relocated SDK assets as distinct A and B builds", {
  skip: smokeMode || !process.env.GEOSATCHEL_PLAYER_ASSETS,
}, async t => {
  const assets = path.resolve(process.env.GEOSATCHEL_PLAYER_ASSETS);
  const a = await makeBundleFromAssets("relocated-a", "relocated-a", assets);
  const b = await makeBundleFromAssets("relocated-b", "relocated-b", assets);
  assert.notEqual(a.manifest.buildId, b.manifest.buildId);
  const aHtml = await readFile(path.join(a.bundle, "payload", "assets", "index.html"), "utf8");
  const bHtml = await readFile(path.join(b.bundle, "payload", "assets", "index.html"), "utf8");
  assert.notEqual(hash(aHtml), hash(bHtml));
  const chrome = await makeFakeChrome("relocated-assets-chrome");
  const installInfo = await install({ bundle: a.bundle, port: await freePort(), chrome, rootName: "relocated install", dataName: "relocated data" });
  t.after(() => Promise.all([...ownedHosts].map(stopHost)));
  const hostA = await startHost(installInfo.controllerPath);
  const aDigests = await assertServesManifest(hostA.origin, a.bundle, a.manifest);
  const update = runCli(["update", "--bundle", b.bundle], { controllerPath: installInfo.controllerPath });
  assert.equal(update.status, 0, update.stderr || update.stdout);
  const stillADigests = await assertServesManifest(hostA.origin, a.bundle, a.manifest);
  assert.deepEqual(stillADigests, aDigests);
  await stopHost(hostA);
  const hostB = await startHost(installInfo.controllerPath);
  const bDigests = await assertServesManifest(hostB.origin, b.bundle, b.manifest);
  assert.notDeepEqual(bDigests, aDigests);
  console.log("Relocated SDK A/B build response digests", JSON.stringify({ origin: hostA.origin,
    a: { buildId: a.manifest.buildId, responses: aDigests }, b: { buildId: b.manifest.buildId, responses: bDigests } }));
  await stopHost(hostB);
});

test("smokes copied player bundles without checkout access", { skip: !smokeMode }, async t => {
  const bundleA = path.resolve(process.env.GEOSATCHEL_PLAYER_BUNDLE_A);
  const bundleB = path.resolve(process.env.GEOSATCHEL_PLAYER_BUNDLE_B);
  const manifestA = JSON.parse(await readFile(path.join(bundleA, "manifest.json"), "utf8"));
  const manifestB = JSON.parse(await readFile(path.join(bundleB, "manifest.json"), "utf8"));
  assert.notEqual(manifestA.buildId, manifestB.buildId);
  const chrome = await makeFakeChrome("off-checkout-smoke-chrome");
  const installInfo = await install({ bundle: bundleA, port: await freePort(), chrome, rootName: "off-checkout install", dataName: "off-checkout data" });
  t.after(() => Promise.all([...ownedHosts].map(stopHost)));
  const hostA = await startHost(installInfo.controllerPath);
  const aDigests = await assertServesManifest(hostA.origin, bundleA, manifestA);
  const update = runCli(["update", "--bundle", bundleB], { controllerPath: installInfo.controllerPath });
  assert.equal(update.status, 0, update.stderr || update.stdout);
  assert.deepEqual(await assertServesManifest(hostA.origin, bundleA, manifestA), aDigests);
  await stopHost(hostA);
  const hostB = await startHost(installInfo.controllerPath);
  const bDigests = await assertServesManifest(hostB.origin, bundleB, manifestB);
  assert.notDeepEqual(bDigests, aDigests);
  console.log("Checkout-independent A/B response digests", JSON.stringify({
    origin: hostA.origin, a: { buildId: manifestA.buildId, responses: aDigests },
    b: { buildId: manifestB.buildId, responses: bDigests },
  }));
  await stopHost(hostB);
});

testFull("installs, pins each live host to one build, updates and rolls back atomically", async t => {
  const a = await makeBundle("player-a");
  const b = await makeBundle("player-b");
  assert.notEqual(a.manifest.buildId, b.manifest.buildId);
  const chrome = await makeFakeChrome("host-test-chrome");
  const installInfo = await install({ bundle: a.bundle, port: await freePort(), chrome });
  t.after(() => Promise.all([...ownedHosts].map(stopHost)));
  const sentinel = path.join(installInfo.profile, "profile-sentinel");
  await writeFile(sentinel, "keep this profile across build switches\n");
  const hostA = await startHost(installInfo.controllerPath);
  assert.equal(hostA.buildId, a.manifest.buildId);
  await assertServesManifest(hostA.origin, a.bundle, a.manifest);

  const update = runCli(["update", "--bundle", b.bundle], { controllerPath: installInfo.controllerPath });
  assert.equal(update.status, 0, update.stderr || update.stdout);
  assert.equal(JSON.parse(await readFile(path.join(installInfo.root, "state.json"), "utf8")).current, b.manifest.buildId);
  await assertServesManifest(hostA.origin, a.bundle, a.manifest);
  await stopHost(hostA);

  const hostB = await startHost(installInfo.controllerPath);
  assert.equal(hostB.buildId, b.manifest.buildId);
  await assertServesManifest(hostB.origin, b.bundle, b.manifest);
  const beforeDuplicate = await readFile(path.join(installInfo.root, "state.json"), "utf8");
  const duplicate = runCli(["update", "--bundle", b.bundle], { controllerPath: installInfo.controllerPath });
  assert.equal(duplicate.status, 0, duplicate.stderr || duplicate.stdout);
  assert.equal(await readFile(path.join(installInfo.root, "state.json"), "utf8"), beforeDuplicate);
  await stopHost(hostB);

  const rollback = runCli(["rollback"], { controllerPath: installInfo.controllerPath });
  assert.equal(rollback.status, 0, rollback.stderr || rollback.stdout);
  const hostRolledBack = await startHost(installInfo.controllerPath);
  assert.equal(hostRolledBack.buildId, a.manifest.buildId);
  await assertServesManifest(hostRolledBack.origin, a.bundle, a.manifest);
  assert.equal(await readFile(sentinel, "utf8"), "keep this profile across build switches\n");
  assert.equal((await lstat(path.join(installInfo.root, "versions", b.manifest.buildId))).isDirectory(), true);
  await stopHost(hostRolledBack);
});

testFull("rejects corrupted bundle variants without changing the selected build", async t => {
  const a = await makeBundle("stable-a");
  const b = await makeBundle("stable-b");
  const chrome = await makeFakeChrome("corruption-test-chrome");
  const installInfo = await install({ bundle: a.bundle, port: await freePort(), chrome, rootName: "corruption install", dataName: "corruption data" });
  const stateFile = path.join(installInfo.root, "state.json");
  const originalState = await readFile(stateFile, "utf8");
  const cases = [
    ["missing", async root => rm(path.join(root, "payload", "assets", "player.css"))],
    ["altered", async root => writeFile(path.join(root, "payload", "assets", "player.css"), "altered bytes")],
    ["extra", async root => writeFile(path.join(root, "payload", "extra.txt"), "extra")],
    ["symlinked", async root => {
      await rm(path.join(root, "payload", "assets", "player.css"));
      await import("node:fs/promises").then(({ symlink }) => symlink(path.join(root, "payload", "assets", "player.mjs"), path.join(root, "payload", "assets", "player.css")));
    }],
    ["invalid identity", async root => {
      const file = path.join(root, "manifest.json");
      const manifest = JSON.parse(await readFile(file, "utf8"));
      manifest.label = "../outside";
      await writeFile(file, JSON.stringify(manifest));
    }],
    ["invalid path", async root => {
      const file = path.join(root, "manifest.json");
      const manifest = JSON.parse(await readFile(file, "utf8"));
      manifest.files[0].path = "../outside";
      await writeFile(file, JSON.stringify(manifest));
    }],
  ];
  for (const [name, mutate] of cases) {
    const badBundle = await cloneBundle(b.bundle, path.join(taskRoot, `bad ${name}`));
    await mutate(badBundle);
    const result = runCli(["update", "--bundle", badBundle], { controllerPath: installInfo.controllerPath });
    assert.notEqual(result.status, 0, name);
    assert.equal(await readFile(stateFile, "utf8"), originalState, name);
  }
  const host = await startHost(installInfo.controllerPath);
  assert.equal(host.buildId, a.manifest.buildId);
  await assertServesManifest(host.origin, a.bundle, a.manifest);
  await stopHost(host);
});

testFull("keeps the selected build launchable after selector rename failure", async t => {
  const a = await makeBundle("selector-a");
  const b = await makeBundle("selector-b");
  const chrome = await makeFakeChrome("selector-test-chrome");
  const installInfo = await install({ bundle: a.bundle, port: await freePort(), chrome, rootName: "selector install", dataName: "selector data" });
  const stateFile = path.join(installInfo.root, "state.json");
  const original = await readFile(stateFile, "utf8");
  const { __test, publishSelector } = await import(pathToFileURL(controller).href);
  const selectorPublish = (file, next) => publishSelector(file, next, {
    renameFile: async () => { throw new Error("controlled selector rename failure"); },
  });
  await assert.rejects(__test.updateInstall(b.bundle, installInfo.root, { selectorPublish }), /controlled selector rename failure/);
  assert.equal(await readFile(stateFile, "utf8"), original);
  assert.equal(await readdir(installInfo.root).then(entries => entries.includes(".operation-lock")), false);
  assert.equal((await lstat(path.join(installInfo.root, "versions", b.manifest.buildId))).isDirectory(), true);
  await __test.verifyVersion(path.join(installInfo.root, "versions", b.manifest.buildId), b.manifest.buildId);
  const host = await startHost(installInfo.controllerPath);
  assert.equal(host.buildId, a.manifest.buildId);
  await assertServesManifest(host.origin, a.bundle, a.manifest);
  await stopHost(host);
  t.after(() => Promise.all([...ownedHosts].map(stopHost)));
});

testFull("refuses path overlap and unrelated Chrome profiles without replacing existing data", async () => {
  const bundle = await makeBundle("safe-install");
  const chrome = await makeFakeChrome("path-test-chrome");
  const overlappingRoot = path.join(taskRoot, "overlap root");
  const overlap = runCli(["install", "--bundle", bundle.bundle, "--root", overlappingRoot, "--data-root", overlappingRoot, "--port", String(await freePort())], { env: { CHROME_BIN: chrome.file } });
  assert.notEqual(overlap.status, 0);
  await assert.rejects(lstat(overlappingRoot), { code: "ENOENT" });

  const unrelatedData = path.join(taskRoot, "unrelated data");
  const unrelatedProfile = path.join(unrelatedData, "Chrome");
  await mkdir(unrelatedProfile, { recursive: true });
  await writeFile(path.join(unrelatedProfile, "Preferences"), "owned by another Chrome profile\n");
  const unrelatedRoot = path.join(taskRoot, "must not install");
  const result = runCli(["install", "--bundle", bundle.bundle, "--root", unrelatedRoot, "--data-root", unrelatedData, "--port", String(await freePort())], { env: { CHROME_BIN: chrome.file } });
  assert.notEqual(result.status, 0);
  assert.match(result.stderr, /unrelated Chrome profile/);
  assert.equal(await readFile(path.join(unrelatedProfile, "Preferences"), "utf8"), "owned by another Chrome profile\n");
  await assert.rejects(lstat(unrelatedRoot), { code: "ENOENT" });
});

testFull("an occupied origin leaves Chrome and its profile untouched", async t => {
  const bundle = await makeBundle("port-conflict");
  const chrome = await makeFakeChrome("port-conflict-chrome");
  const port = await freePort();
  const installInfo = await install({ bundle: bundle.bundle, port, chrome, rootName: "occupied install", dataName: "occupied data" });
  const sentinel = path.join(installInfo.profile, "existing-sentinel");
  await writeFile(sentinel, "unchanged\n");
  const before = await readFile(sentinel, "utf8");
  const listener = createHttpServer((request, response) => response.end("owner of port\n"));
  await new Promise((resolve, reject) => listener.once("error", reject).listen(port, "127.0.0.1", resolve));
  t.after(() => new Promise(resolve => {
    listener.closeAllConnections();
    listener.close(resolve);
  }));
  const result = runCli(["launch"], { controllerPath: installInfo.controllerPath });
  assert.notEqual(result.status, 0);
  assert.match(result.stderr, new RegExp(`http://127\\.0\\.0\\.1:${port}`));
  assert.match(result.stderr, /selected build and Chrome profile were not changed/);
  assert.equal(await readFile(sentinel, "utf8"), before);
  await assert.rejects(lstat(chrome.marker), { code: "ENOENT" });
  const response = await fetch(`http://127.0.0.1:${port}/`);
  assert.equal(await response.text(), "owner of port\n");
});

testFull("preserves another launch lock and reports a nonzero Chrome exit", async t => {
  const bundle = await makeBundle("launch-cleanup");
  const lockChrome = await makeFakeChrome("launch-lock-chrome");
  const lockedInstall = await install({ bundle: bundle.bundle, port: await freePort(), chrome: lockChrome, rootName: "locked install", dataName: "locked data" });
  const launchLock = path.join(lockedInstall.dataRoot, ".player-launch.lock");
  await writeFile(launchLock, "owned by another launch\n", { flag: "wx" });
  const refused = runCli(["launch"], { controllerPath: lockedInstall.controllerPath });
  assert.notEqual(refused.status, 0);
  assert.match(refused.stderr, /already running/);
  assert.equal(await readFile(launchLock, "utf8"), "owned by another launch\n");
  await assert.rejects(lstat(lockChrome.marker), { code: "ENOENT" });
  const lockedHost = await startHost(lockedInstall.controllerPath);
  assert.equal(lockedHost.buildId, bundle.manifest.buildId);
  await stopHost(lockedHost);

  const failingChrome = await makeFakeChrome("nonzero-exit-chrome", 7);
  const failedInstall = await install({ bundle: bundle.bundle, port: await freePort(), chrome: failingChrome, rootName: "failed launch install", dataName: "failed launch data" });
  const failed = runCli(["launch"], { controllerPath: failedInstall.controllerPath });
  assert.notEqual(failed.status, 0);
  assert.match(failed.stderr, /Google Chrome exited with status 7/);
  assert.equal(await lstat(failingChrome.marker).then(() => true), true);
  await assert.rejects(lstat(path.join(failedInstall.dataRoot, ".player-launch.lock")), { code: "ENOENT" });
  const recoveredHost = await startHost(failedInstall.controllerPath);
  assert.equal(recoveredHost.buildId, bundle.manifest.buildId);
  await stopHost(recoveredHost);
  t.after(() => Promise.all([...ownedHosts].map(stopHost)));
});
