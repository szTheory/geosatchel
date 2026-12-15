import createLibFuturoWebPlayer from "./player-wasm.mjs";

import { commitSave, readSave, saveKey, verifySave } from "./saves.mjs";

const FIRMWARE_BYTES = 65_536;
const CART_SIZES = new Set([524_288, 1_048_576, 2_097_152, 4_194_304]);
const FRAME_MS = (1000 * 102_485) / 6_144_000;
const MAX_QUEUED_AUDIO_NODES = 8;
const MAX_AUDIO_LOOKAHEAD_SECONDS = 0.16;
const KEY_BITS = new Map([
  ["ArrowUp", 1 << 0],
  ["ArrowDown", 1 << 1],
  ["ArrowLeft", 1 << 2],
  ["ArrowRight", 1 << 3],
  ["KeyZ", 1 << 4],
  ["KeyX", 1 << 5],
  ["Enter", 1 << 6],
]);

const elements = {
  status: document.querySelector("#player-status"),
  sessionHeading: document.querySelector("#session-heading"),
  firmware: document.querySelector("#firmware-file"),
  file: document.querySelector("#content-file"),
  fileError: document.querySelector("#file-error"),
  fileReplacementHelp: document.querySelector("#file-replacement-help"),
  canvas: document.querySelector("#playfield"),
  start: document.querySelector("#start-session"),
  resume: document.querySelector("#resume-session"),
  pause: document.querySelector("#pause-session"),
  stop: document.querySelector("#stop-session"),
  save: document.querySelector("#save-progress"),
  saveStatus: document.querySelector("#save-status"),
  audioCopy: document.querySelector("#audio-copy"),
  resumeAudio: document.querySelector("#resume-audio"),
};

const canvasContext = elements.canvas.getContext("2d", { alpha: false });
const rgbaPixels = new Uint8ClampedArray(160 * 152 * 4);
const image = new ImageData(rgbaPixels, 160, 152);

let module = null;
let runtimeReady = false;
let hasLoadedContent = false;
let sessionState = "empty";
let generation = 0;
let selectionGeneration = 0;
let fatalError = false;
let animationFrame = 0;
let nextFrameAt = 0;
let saveSession = null;
let saving = false;
let audioContext = null;
let audioGain = null;
let audioStateListener = null;
let audioUnavailable = false;
let audioCursor = 0;
let pendingStart = false;
const heldKeys = new Map();
const activeAudioNodes = new Set();

function setStatus(message) {
  elements.status.textContent = message;
}

function setFileError(message) {
  elements.fileError.textContent = message;
  elements.fileError.hidden = message.length === 0;
}

function updateControls() {
  const running = sessionState === "running";
  const resumable = sessionState === "paused" || sessionState === "hidden";
  const hasContent = hasLoadedContent;
  const hasBothFiles = elements.firmware.files.length && elements.file.files.length;
  elements.sessionHeading.textContent = sessionState === "failed"
    ? "Player unavailable"
    : hasContent
      ? running ? "Session running" : resumable ? "Session paused" : "Cartridge ready"
      : hasBothFiles ? "Boot files selected" : "Choose boot files";
  elements.fileReplacementHelp.hidden = !hasContent;
  elements.file.disabled = elements.firmware.disabled = !runtimeReady || fatalError || saving;
  elements.start.hidden = !hasContent || running || resumable;
  elements.start.disabled = !runtimeReady || !hasContent || pendingStart;
  elements.pause.hidden = !running;
  elements.pause.classList.toggle("button-primary", running);
  elements.resume.hidden = !resumable;
  elements.resume.classList.toggle("button-primary", resumable);
  elements.stop.hidden = !hasContent;
  elements.stop.disabled = saving;
  elements.save.hidden = !running && !resumable;
  elements.save.disabled = !saveSession || saveSession.refused || saving;
  elements.resume.textContent = "Resume session";
}

function clearCanvas() {
  canvasContext.fillStyle = "#05090c";
  canvasContext.fillRect(0, 0, elements.canvas.width, elements.canvas.height);
}

function clearHeldKeys() {
  heldKeys.clear();
}

function collectButtons() {
  let buttons = 0;
  for (const bit of heldKeys.values()) buttons |= bit;
  return buttons;
}

function stopAudioNodes() {
  for (const node of activeAudioNodes) {
    node.onended = null;
    try {
      node.stop();
    } catch {
      // A node may already have ended between the scheduler and this cleanup.
    }
    try {
      node.disconnect();
    } catch {
      // Disconnect is idempotent for the browser-owned node.
    }
  }
  activeAudioNodes.clear();
  audioCursor = 0;
}

function disableAudioOutput() {
  const failedContext = audioContext;
  if (failedContext && audioStateListener) {
    failedContext.removeEventListener("statechange", audioStateListener);
  }
  audioContext = null;
  audioGain = null;
  audioStateListener = null;
  audioUnavailable = true;
  stopAudioNodes();
  if (failedContext && failedContext.state !== "closed") {
    void failedContext.close().catch(() => {});
  }
  reflectAudioState();
}

function closeAudioOutput() {
  const context = audioContext;
  if (context && audioStateListener) {
    context.removeEventListener("statechange", audioStateListener);
  }
  audioContext = null;
  audioGain = null;
  audioStateListener = null;
  audioUnavailable = false;
  stopAudioNodes();
  if (context && context.state !== "closed") {
    void context.close().catch(() => {});
  }
}

function failCurrentSession(status) {
  selectionGeneration += 1;
  retireScheduledWork();
  hasLoadedContent = false;
  let destroyed = true;
  if (module) {
    try {
      destroyed = module._lfweb_player_destroy() === 0;
    } catch {
      destroyed = false;
    }
  }
  if (!destroyed) fatalError = true;
  sessionState = destroyed ? "empty" : "failed";
  saveSession = null;
  setFileError(destroyed
    ? "The game could not continue. Select boot files and try again."
    : "The game could not stop safely. Reload this page before choosing another file.");
  clearCanvas();
  closeAudioOutput();
  updateControls();
  setStatus(destroyed ? status : "The emulator could not stop safely. Reload this page to continue.");
  return destroyed;
}

function reflectAudioState() {
  if (!audioContext) {
    elements.audioCopy.textContent = audioUnavailable
      ? "Audio output is unavailable in this browser tab."
      : "Audio starts when you start a session.";
    elements.resumeAudio.hidden = true;
    return;
  }
  if (audioContext.state === "running") {
    elements.audioCopy.textContent = "Audio is active in the browser.";
    elements.resumeAudio.hidden = true;
  } else if (audioContext.state === "suspended" || audioContext.state === "interrupted") {
    elements.audioCopy.textContent = `Audio is ${audioContext.state}. Select Resume audio to try again.`;
    elements.resumeAudio.hidden = sessionState !== "running";
  } else {
    elements.audioCopy.textContent = "Audio output is unavailable in this browser tab.";
    elements.resumeAudio.hidden = true;
  }
}

function retireScheduledWork() {
  generation += 1;
  pendingStart = false;
  if (animationFrame !== 0) {
    cancelAnimationFrame(animationFrame);
    animationFrame = 0;
  }
  clearHeldKeys();
  stopAudioNodes();
  return generation;
}

function renderGuestFrame() {
  const videoPointer = module._lfweb_player_video_buffer();
  const video = module.HEAPU8.subarray(videoPointer, videoPointer + rgbaPixels.length);
  rgbaPixels.set(video);
  canvasContext.putImageData(image, 0, 0);
}

function scheduleGuestAudio(sampleCount, frameGeneration) {
  if (!audioContext || audioContext.state !== "running" || !audioGain || sampleCount <= 0) return;
  if (frameGeneration !== generation) return;

  const startAt = Math.max(audioContext.currentTime + 0.004, audioCursor);
  const frames = sampleCount / 2;
  const endAt = startAt + frames / 48_000;
  if (activeAudioNodes.size >= MAX_QUEUED_AUDIO_NODES ||
      endAt - audioContext.currentTime > MAX_AUDIO_LOOKAHEAD_SECONDS) return;

  const audioPointer = module._lfweb_player_audio_buffer();
  const sampleOffset = audioPointer >>> 1;
  const pcm = module.HEAP16.subarray(sampleOffset, sampleOffset + sampleCount);
  const buffer = audioContext.createBuffer(2, frames, 48_000);
  const left = buffer.getChannelData(0);
  const right = buffer.getChannelData(1);
  for (let index = 0; index < frames; index += 1) {
    left[index] = pcm[index * 2] / 32_768;
    right[index] = pcm[index * 2 + 1] / 32_768;
  }

  const source = audioContext.createBufferSource();
  source.buffer = buffer;
  source.connect(audioGain);
  audioCursor = startAt + buffer.duration;
  activeAudioNodes.add(source);
  source.onended = () => {
    activeAudioNodes.delete(source);
    source.disconnect();
  };
  source.start(startAt);
}

function advanceOneFrame(frameGeneration) {
  if (sessionState !== "running" || frameGeneration !== generation || !module) return;
  let sampleCount;
  try {
    sampleCount = module._lfweb_player_advance(collectButtons());
    if (sampleCount <= 0 || sampleCount > 1602 || sampleCount % 2 !== 0) {
      failCurrentSession("The game stopped advancing safely. Choose another file to restart.");
      return;
    }
    renderGuestFrame();
  } catch {
    failCurrentSession("The game stopped advancing safely. Choose another file to restart.");
    return;
  }
  try {
    scheduleGuestAudio(sampleCount, frameGeneration);
  } catch {
    disableAudioOutput();
  }
}

function scheduleFrame(frameGeneration) {
  if (sessionState !== "running" || frameGeneration !== generation) return;
  animationFrame = requestAnimationFrame((now) => {
    if (sessionState !== "running" || frameGeneration !== generation) return;
    // Follow guest time across display refreshes, with bounded catch-up.
    nextFrameAt = Math.max(nextFrameAt, now - 2 * FRAME_MS);
    while (now >= nextFrameAt && sessionState === "running") {
      advanceOneFrame(frameGeneration);
      nextFrameAt += FRAME_MS;
    }
    scheduleFrame(frameGeneration);
  });
}

function pauseSession(message = "Session paused.", hidden = false) {
  const wasStarting = pendingStart;
  if (sessionState !== "running" && !wasStarting) return;
  retireScheduledWork();
  sessionState = hidden ? "hidden" : "paused";
  if (wasStarting) {
    closeAudioOutput();
  } else if (audioContext?.state === "running") {
    void audioContext.suspend().catch(() => {});
  }
  updateControls();
  reflectAudioState();
  setStatus(message);
}

async function resumeAudioFromGesture() {
  if (sessionState !== "running") return;
  const resumeContext = audioContext;
  if (!resumeContext) return;
  const resumeGeneration = generation;
  try {
    await resumeContext.resume();
  } catch {
    // The visible state below comes from AudioContext.state, not the request.
  }
  if (resumeGeneration !== generation || sessionState !== "running") {
    if (audioContext === resumeContext && !pendingStart &&
        (sessionState === "paused" || sessionState === "hidden") && resumeContext.state === "running") {
      try { await resumeContext.suspend(); } catch {}
    }
    reflectAudioState();
    return;
  }
  reflectAudioState();
}

async function startOrResumeSession() {
  if (pendingStart || !runtimeReady || !hasLoadedContent || (sessionState !== "ready" && sessionState !== "paused" && sessionState !== "hidden")) return;
  const isResume = sessionState === "paused" || sessionState === "hidden";
  const startGeneration = retireScheduledWork();
  pendingStart = true;
  updateControls();

  if (!audioContext) {
    let candidate = null;
    try {
      candidate = new AudioContext({ sampleRate: 48_000 });
      const gain = candidate.createGain();
      gain.connect(candidate.destination);
      audioStateListener = reflectAudioState;
      candidate.addEventListener("statechange", audioStateListener);
      audioContext = candidate;
      audioGain = gain;
      audioUnavailable = false;
    } catch {
      if (candidate && candidate.state !== "closed") {
        void candidate.close().catch(() => {});
      }
      audioContext = null;
      audioGain = null;
      audioStateListener = null;
      audioUnavailable = true;
    }
  }
  if (audioContext) {
    try {
      await audioContext.resume();
    } catch {
      // Video and input remain available while audio reports its real state.
    }
  }
  if (startGeneration !== generation || !pendingStart || !hasLoadedContent) return;

  pendingStart = false;
  sessionState = "running";
  reflectAudioState();
  updateControls();
  setStatus(isResume ? "Session resumed." : "Session started.");
  elements.canvas.focus();
  nextFrameAt = performance.now();
  audioCursor = audioContext?.state === "running" ? audioContext.currentTime + 0.01 : 0;
  scheduleFrame(startGeneration);
}

function stopSession(message = "Emulator ready.", clearSelection = true) {
  selectionGeneration += 1;
  retireScheduledWork();
  sessionState = "empty";
  hasLoadedContent = false;
  let destroyed = true;
  if (module) {
    try {
      destroyed = module._lfweb_player_destroy() === 0;
    } catch {
      destroyed = false;
    }
  }
  if (!destroyed) {
    fatalError = true;
    sessionState = "failed";
    message = "The emulator could not stop safely. Reload this page to continue.";
    setFileError("The emulator could not stop safely. Reload this page before choosing another file.");
  }
  if (clearSelection) {
    elements.file.value = "";
    elements.firmware.value = "";
  }
  saveSession = null;
  elements.saveStatus.textContent = "";
  if (destroyed) setFileError("");
  clearCanvas();
  closeAudioOutput();
  updateControls();
  reflectAudioState();
  setStatus(message);
  return destroyed;
}

function withWasmBuffer(bytes, use) {
  const pointer = module._malloc(bytes);
  if (!pointer) throw new Error("Emulator memory allocation failed.");
  try {
    return use(pointer);
  } finally {
    module.HEAPU8.fill(0, pointer, pointer + bytes);
    module._free(pointer);
  }
}

async function loadSelectedFiles() {
  const firmware = elements.firmware.files?.[0];
  const cartridge = elements.file.files?.[0];
  if (!stopSession("Choose a firmware and cartridge.", false) || !firmware || !cartridge) return;
  const selection = selectionGeneration;
  if (firmware.size !== FIRMWARE_BYTES || !CART_SIZES.has(cartridge.size)) {
    setFileError("Choose a 64 KiB firmware and a full 4, 8, 16 or 32 Mbit cartridge.");
    return;
  }

  const bytes = new Uint8Array(16 + firmware.size + cartridge.size);
  let key;
  try {
    setStatus("Loading boot files…");
    bytes.set([0x47, 0x53, 0x50, 0x4b]);
    const header = new DataView(bytes.buffer);
    header.setUint32(4, 1, true);
    header.setUint32(8, firmware.size, true);
    header.setUint32(12, cartridge.size, true);
    bytes.set(new Uint8Array(await firmware.arrayBuffer()), 16);
    bytes.set(new Uint8Array(await cartridge.arrayBuffer()), 16 + firmware.size);
    key = await saveKey(bytes);
    if (selection !== selectionGeneration) return;
    const loaded = withWasmBuffer(bytes.length, pointer => {
      module.HEAPU8.set(bytes, pointer);
      return module._lfweb_player_load(pointer, bytes.length) === 0;
    });
    if (!loaded) throw new Error("The Pocket Color profile refused the boot files.");
  } catch {
    if (selection === selectionGeneration) {
      stopSession("Boot files could not be loaded.", false);
      setFileError("Check the firmware and cartridge and select them again.");
    }
    return;
  } finally {
    bytes.fill(0);
  }

  const extent = module._lfweb_player_save_extent();
  const progress = { key, extent, revision: null, refused: false };
  let notice = "";
  try {
    const record = await readSave(key);
    if (record !== undefined) {
      await verifySave(record, key, extent);
      if (selection !== selectionGeneration) return;
      const imported = withWasmBuffer(extent, pointer => {
        module.HEAPU8.set(record.bytes, pointer);
        return module._lfweb_player_import_save(pointer, extent) === 0;
      });
      if (!imported) throw new Error("The emulator refused the stored save.");
      progress.revision = record.revision;
      notice = "Saved progress restored.";
    }
  } catch {
    progress.refused = true;
    notice = "Save could not be restored. This session can play, but saving is disabled. Reload to retry.";
  }
  if (selection !== selectionGeneration) return;
  saveSession = progress;
  hasLoadedContent = true;
  sessionState = "ready";
  elements.saveStatus.textContent = notice;
  setStatus("Boot files ready. Select Start session.");
  updateControls();
}

async function saveProgress() {
  const progress = saveSession;
  if (!progress || progress.refused || saving ||
      (sessionState !== "running" && sessionState !== "paused" && sessionState !== "hidden")) return;
  saving = true;
  updateControls();
  elements.saveStatus.textContent = "Saving progress…";
  try {
    const bytes = withWasmBuffer(progress.extent, pointer => {
      if (module._lfweb_player_copy_save(pointer, progress.extent) !== 0) {
        throw new Error("The emulator could not copy progress.");
      }
      return module.HEAPU8.slice(pointer, pointer + progress.extent);
    });
    progress.revision = await commitSave(progress.key, bytes, progress.revision);
    if (saveSession === progress) elements.saveStatus.textContent = "Progress saved.";
  } catch (error) {
    if (saveSession === progress) {
      elements.saveStatus.textContent = `Progress could not be saved. ${error.message}`;
    }
  } finally {
    saving = false;
    updateControls();
  }
}

function handleGameKeyDown(event) {
  if (event.target !== elements.canvas || sessionState !== "running" ||
      event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) return;
  const bit = KEY_BITS.get(event.code);
  if (bit === undefined) return;
  event.preventDefault();
  heldKeys.set(event.code, bit);
}

function handleGameKeyUp(event) {
  if (heldKeys.has(event.code)) {
    event.preventDefault();
    heldKeys.delete(event.code);
  }
}

elements.file.addEventListener("change", () => void loadSelectedFiles());
elements.firmware.addEventListener("change", () => void loadSelectedFiles());
elements.save.addEventListener("click", () => void saveProgress());
elements.start.addEventListener("click", () => void startOrResumeSession());
elements.resume.addEventListener("click", () => void startOrResumeSession());
elements.pause.addEventListener("click", () => pauseSession("Session paused."));
elements.stop.addEventListener("click", () => stopSession());
elements.resumeAudio.addEventListener("click", () => void resumeAudioFromGesture());
elements.canvas.addEventListener("keydown", handleGameKeyDown);
elements.canvas.addEventListener("keyup", handleGameKeyUp);
elements.canvas.addEventListener("blur", () => {
  clearHeldKeys();
});
window.addEventListener("blur", () => {
  clearHeldKeys();
});
document.addEventListener("visibilitychange", () => {
  if (document.hidden) pauseSession("Session paused while this tab was hidden. Resume to continue.", true);
});
window.addEventListener("pagehide", () => {
  if (sessionState === "running" || pendingStart) pauseSession("Session paused while this tab was hidden. Resume to continue.", true);
});

clearCanvas();
reflectAudioState();
updateControls();
try {
  module = await createLibFuturoWebPlayer({ noInitialRun: false });
  if (module._lfweb_player_create() !== 0) throw new Error("profile mismatch");
  runtimeReady = true;
  setStatus("Emulator ready. Choose a firmware and cartridge.");
  updateControls();
} catch {
  module = null;
  runtimeReady = false;
  fatalError = true;
  sessionState = "failed";
  setStatus("The emulator could not start. Reload the page and try again.");
  updateControls();
}
