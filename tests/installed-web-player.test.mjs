import assert from "node:assert/strict";
import { mkdtemp, mkdir, readFile, rm, writeFile } from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import test from "node:test";

const projectRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const controller = path.join(projectRoot, "sdk/web-player/install-macos.mjs");
const allowlisted = [
  "index.html",
  "player.mjs",
  "player.css",
  "player-wasm.mjs",
  "player-wasm.wasm",
  "saves.mjs",
];

test("packages the allowlisted assets with a build identity", async t => {
  const work = await mkdtemp(path.join(os.tmpdir(), "geosatchel-player-red-"));
  t.after(() => rm(work, { recursive: true, force: true }));
  const assets = path.join(work, "built assets");
  await mkdir(assets);
  await writeFile(path.join(assets, "index.html"), "<!doctype html><html><body>test</body></html>\n");
  for (const name of allowlisted.slice(1)) await writeFile(path.join(assets, name), `fixture:${name}\n`);
  const result = spawnSync(process.execPath, [controller, "package", "--assets", assets,
    "--output", path.join(work, "package output"), "--label", "phase23-a"], { encoding: "utf8" });
  assert.equal(result.status, 0, result.stderr || result.stdout);
  const manifest = JSON.parse(await readFile(path.join(work, "package output", "manifest.json"), "utf8"));
  assert.equal(manifest.label, "phase23-a");
  assert.deepEqual(manifest.files.map(entry => entry.path), [
    ...allowlisted.map(name => `assets/${name}`), "assets/serve.mjs",
  ].sort());
});
