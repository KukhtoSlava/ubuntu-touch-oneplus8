// deskstream web client: log in with the phone PIN, decode the H.264
// stream with WebCodecs onto a canvas, send mouse and keyboard back.
"use strict";

const $ = (id) => document.getElementById(id);
const MSG = { MOVE: 1, BUTTON: 2, WHEEL: 3, KEY: 4, KEYFRAME: 5, CLIPBOARD: 6 };

const canvas = $("screen");
const ctx2d = canvas.getContext("2d", { alpha: false, desynchronized: true });
let ws = null;
let decoder = null;
let configured = false;
let deskW = 1920;
let deskH = 1080;
let latest = null;
let drawScheduled = false;
let reconnectTimer = null;
const stats = { frames: 0, bytes: 0, since: performance.now() };
const heldKeys = new Set();

function show(id) {
  for (const s of ["login", "desk", "unsupported"]) $(s).hidden = s !== id;
}

// A message from the phone about the desktop itself (restarted, starting),
// shown over the picture for a while; it outlives the reconnect.
let noticeTimer = null;
function showNotice(text) {
  const n = $("notice");
  n.textContent = text;
  n.hidden = false;
  clearTimeout(noticeTimer);
  noticeTimer = setTimeout(() => { n.hidden = true; }, 8000);
}

function setStatus(text) {
  $("status").textContent = text;
}

// --- pairing ------------------------------------------------------------

let pairPoll = null;

function guessName() {
  const ua = navigator.userAgent;
  const browser = /Edg\//.test(ua) ? "Edge" : /Firefox\//.test(ua) ? "Firefox" :
    /Chrome\//.test(ua) ? "Chrome" : /Safari\//.test(ua) ? "Safari" : "Browser";
  const os = /Android/.test(ua) ? "Android" : /iPad/.test(ua) ? "iPad" :
    /Macintosh/.test(ua) && navigator.maxTouchPoints > 1 ? "iPad" :
    /Mac OS X/.test(ua) ? "Mac" : /Windows/.test(ua) ? "Windows" :
    /CrOS/.test(ua) ? "ChromeOS" : /Linux/.test(ua) ? "Linux" : "computer";
  return `${browser} on ${os}`;
}

function showLogin(message) {
  disconnect();
  clearTimeout(pairPoll);
  show("login");
  $("pair-start").hidden = false;
  $("pair-wait").hidden = true;
  $("login-error").textContent = message || "";
  const name = $("device-name");
  if (!name.value) {
    let saved = null;
    try { saved = localStorage.getItem("deviceName"); } catch (err) { /* private mode */ }
    name.value = saved || guessName();
  }
  $("pair-button").focus();
}

async function pollPairing(id) {
  try {
    const r = await fetch(`/api/pair?id=${id}`, { cache: "no-store" });
    if (r.status === 200) return connect();
    if (r.status === 403) return showLogin("The phone said no.");
    if (r.status === 404) return showLogin("The request expired. Ask again.");
  } catch (err) {
    /* phone briefly unreachable: keep waiting */
  }
  pairPoll = setTimeout(() => pollPairing(id), 1000);
}

$("pair-button").addEventListener("click", async () => {
  const name = $("device-name").value.trim().slice(0, 40) || guessName();
  try { localStorage.setItem("deviceName", name); } catch (err) { /* ignore */ }
  $("pair-button").disabled = true;
  $("login-error").textContent = "";
  try {
    const r = await fetch("/api/pair", {
      method: "POST",
      body: name,
      headers: { "Content-Type": "text/plain" },
      cache: "no-store",
    });
    if (r.status === 202) {
      const { id, code } = await r.json();
      $("pair-code").textContent = code;
      $("pair-start").hidden = true;
      $("pair-wait").hidden = false;
      pollPairing(id);
    } else if (r.status === 429) {
      const { retryAfter } = await r.json();
      showLogin(`Another request is open. Try again in ${retryAfter} s.`);
    } else if (r.status === 503) {
      showLogin("Remote desktop is turned off on the phone.");
    } else {
      showLogin("The phone refused the request.");
    }
  } catch (err) {
    showLogin("The phone does not answer.");
  } finally {
    $("pair-button").disabled = false;
  }
});

$("pair-cancel").addEventListener("click", () => showLogin());

// --- video ----------------------------------------------------------------

// "avc1.PPCCLL" from the first SPS of an Annex-B access unit.
function codecFromSps(data) {
  for (let i = 0; i + 7 < data.length; i++) {
    if (data[i] === 0 && data[i + 1] === 0 && data[i + 2] === 1 &&
        (data[i + 3] & 0x1f) === 7) {
      const hex = (b) => b.toString(16).padStart(2, "0");
      return "avc1." + hex(data[i + 4]) + hex(data[i + 5]) + hex(data[i + 6]);
    }
  }
  return null;
}

function requestKeyframe() {
  if (ws && ws.readyState === WebSocket.OPEN) ws.send(new Uint8Array([MSG.KEYFRAME]));
}

function draw() {
  drawScheduled = false;
  if (!latest) return;
  ctx2d.drawImage(latest, 0, 0, canvas.width, canvas.height);
  latest.close();
  latest = null;
}

function newDecoder() {
  if (decoder && decoder.state !== "closed") decoder.close();
  configured = false;
  decoder = new VideoDecoder({
    output: (frame) => {
      if (latest) latest.close(); // only the newest frame matters
      latest = frame;
      stats.frames++;
      if (!drawScheduled) {
        drawScheduled = true;
        requestAnimationFrame(draw);
      }
    },
    error: (err) => {
      console.warn("decoder error", err);
      newDecoder();
      requestKeyframe();
    },
  });
}

function onVideo(buf) {
  const bytes = new Uint8Array(buf);
  const key = (bytes[1] & 1) === 1;
  const ts = Number(new DataView(buf).getBigUint64(2, true));
  const data = bytes.subarray(10);
  stats.bytes += data.length;
  if (!configured) {
    if (!key) return;
    const codec = codecFromSps(data);
    if (!codec) return;
    decoder.configure({ codec, optimizeForLatency: true });
    configured = true;
  }
  if (decoder.decodeQueueSize > 8) {
    // Falling behind: start over from the next keyframe.
    newDecoder();
    requestKeyframe();
    return;
  }
  decoder.decode(new EncodedVideoChunk({ type: key ? "key" : "delta", timestamp: ts, data }));
}

function onMessage(e) {
  if (typeof e.data === "string") {
    const m = JSON.parse(e.data);
    if (m.type === "hello") {
      deskW = m.width;
      deskH = m.height;
      canvas.width = deskW;
      canvas.height = deskH;
    } else if (m.type === "notice") {
      showNotice(m.text);
    } else if (m.type === "cursor") {
      // The desktop's pointer shape, shown as the browser's own pointer.
      canvas.style.cursor = m.css;
    }
    return;
  }
  const kind = new Uint8Array(e.data, 0, 1)[0];
  if (kind === 1) onVideo(e.data);
  else if (kind === 2) onClipboard(new TextDecoder().decode(new Uint8Array(e.data, 1)));
  else if (kind === 3) onAudio(new Uint8Array(e.data, 1));
}

// --- sound -------------------------------------------------------------------
// The apps' sound: Opus packets of 20 ms (48 kHz stereo), none while silent.
// Played back to back with a little slack; when they stop coming (silence)
// or fall too far behind, playback starts afresh.

let soundOn = true;
try {
  soundOn = localStorage.getItem("sound") !== "off";
} catch (err) {
  /* no storage: sound on */
}
let audioCtx = null;
let audioDec = null;
let audioTs = 0;
let playAt = 0;
const audioQueued = new Set(); // sources scheduled, not yet played

function showSound() {
  $("sound").textContent = soundOn ? "🔊" : "🔇";
  $("sound").title = soundOn ? "Sound on (click to mute)" : "Sound off (click to unmute)";
}
// Browsers let a page start sound only after a click or key: the context is
// made (or woken) on those.
function resumeAudio() {
  if (!soundOn || !("AudioDecoder" in window)) return;
  try {
    if (!audioCtx) audioCtx = new AudioContext({ sampleRate: 48000, latencyHint: "interactive" });
    if (audioCtx.state === "suspended") audioCtx.resume().catch(() => {});
  } catch (err) {
    audioCtx = null;
  }
}
function onAudio(packet) {
  if (!soundOn || !audioCtx) return;
  try {
    if (!audioDec || audioDec.state === "closed") {
      audioDec = new AudioDecoder({ output: playAudio, error: () => { audioDec = null; } });
      audioDec.configure({ codec: "opus", sampleRate: 48000, numberOfChannels: 2 });
    }
    audioDec.decode(new EncodedAudioChunk({ type: "key", timestamp: audioTs, data: packet }));
    audioTs += 20000;
  } catch (err) {
    audioDec = null;
  }
}
function playAudio(data) {
  try {
    if (!audioCtx || audioCtx.state !== "running") return; // waits for a click or key
    const n = data.numberOfFrames;
    const buf = audioCtx.createBuffer(2, n, data.sampleRate);
    for (let c = 0; c < 2; c++) {
      const plane = new Float32Array(n);
      data.copyTo(plane, { planeIndex: Math.min(c, data.numberOfChannels - 1), format: "f32-planar" });
      buf.copyToChannel(plane, c);
    }
    const now = audioCtx.currentTime;
    if (playAt > now + 0.25) {
      // Too far behind (a burst): drop what is queued and start afresh.
      for (const s of audioQueued) s.stop();
      audioQueued.clear();
    }
    if (playAt < now + 0.01 || playAt > now + 0.25) playAt = now + 0.06;
    const src = audioCtx.createBufferSource();
    src.buffer = buf;
    src.connect(audioCtx.destination);
    src.onended = () => audioQueued.delete(src);
    audioQueued.add(src);
    src.start(playAt);
    playAt += buf.duration;
  } finally {
    data.close();
  }
}


// --- connection -------------------------------------------------------------

function disconnect() {
  clearTimeout(reconnectTimer);
  if (ws) {
    ws.onclose = null;
    ws.close();
    ws = null;
  }
  if (decoder && decoder.state !== "closed") decoder.close();
  decoder = null;
}

function connect() {
  disconnect();
  show("desk");
  setStatus("connecting…");
  newDecoder();
  let opened = false;
  ws = new WebSocket(`wss://${location.host}/ws`);
  ws.binaryType = "arraybuffer";
  ws.onopen = () => {
    opened = true;
    setStatus("connected");
    canvas.focus();
  };
  ws.onmessage = onMessage;
  ws.onclose = async () => {
    ws = null;
    releaseKeys();
    setStatus("disconnected");
    // The upgrade is refused without a valid session: back to the PIN.
    try {
      const r = await fetch("/api/session", { cache: "no-store" });
      if (r.status === 401) return showLogin(opened ? "This browser is no longer trusted." : "");
      if (r.status === 503) return showLogin("Remote desktop is turned off on the phone.");
    } catch (err) {
      /* phone unreachable: keep retrying */
    }
    reconnectTimer = setTimeout(connect, 2000);
  };
}

setInterval(() => {
  if (!ws || ws.readyState !== WebSocket.OPEN) return;
  const now = performance.now();
  const secs = (now - stats.since) / 1000;
  setStatus(`${Math.round(stats.frames / secs)} fps · ${(stats.bytes * 8 / secs / 1e6).toFixed(1)} Mbit/s`);
  stats.frames = 0;
  stats.bytes = 0;
  stats.since = now;
}, 1000);

// --- input -------------------------------------------------------------------

function send(bytes) {
  if (ws && ws.readyState === WebSocket.OPEN) ws.send(bytes);
}

function desktopPoint(e) {
  const r = canvas.getBoundingClientRect();
  const x = Math.round(((e.clientX - r.left) / r.width) * deskW);
  const y = Math.round(((e.clientY - r.top) / r.height) * deskH);
  return [Math.min(Math.max(x, 0), deskW - 1), Math.min(Math.max(y, 0), deskH - 1)];
}

function sendMove(e) {
  const [x, y] = desktopPoint(e);
  send(new Uint8Array([MSG.MOVE, x & 0xff, x >> 8, y & 0xff, y >> 8]));
}

function sendKey(code, down) {
  send(new Uint8Array([MSG.KEY, code & 0xff, code >> 8, down ? 1 : 0]));
}

canvas.addEventListener("pointermove", (e) => {
  const events = e.getCoalescedEvents ? e.getCoalescedEvents() : [];
  sendMove(events.length ? events[events.length - 1] : e);
});
canvas.addEventListener("pointerdown", (e) => {
  canvas.focus();
  canvas.setPointerCapture(e.pointerId);
  sendMove(e);
  send(new Uint8Array([MSG.BUTTON, e.button < 0 ? 0 : e.button, 1]));
  e.preventDefault();
});
canvas.addEventListener("pointerup", (e) => {
  sendMove(e);
  send(new Uint8Array([MSG.BUTTON, e.button < 0 ? 0 : e.button, 0]));
  e.preventDefault();
});
canvas.addEventListener("pointercancel", () => {
  for (let b = 0; b < 5; b++) send(new Uint8Array([MSG.BUTTON, b, 0]));
});
canvas.addEventListener("contextmenu", (e) => e.preventDefault());

let wheelX = 0;
let wheelY = 0;
canvas.addEventListener("wheel", (e) => {
  e.preventDefault();
  const scale = e.deltaMode === 1 ? 40 : e.deltaMode === 2 ? 800 : 1;
  wheelX += e.deltaX * scale;
  wheelY += e.deltaY * scale;
  const notchX = Math.trunc(wheelX / 100);
  const notchY = Math.trunc(wheelY / 100);
  if (!notchX && !notchY) return;
  wheelX -= notchX * 100;
  wheelY -= notchY * 100;
  const clamp = (v) => Math.max(-127, Math.min(127, v)) & 0xff;
  send(new Uint8Array([MSG.WHEEL, clamp(notchX), clamp(notchY)]));
}, { passive: false });

function deskActive() {
  return !$("desk").hidden && document.activeElement !== $("ime");
}

// --- clipboard ---------------------------------------------------------------
// Desktop -> this computer: an app copied text, put it on our clipboard
// (browsers allow that while the page has focus; otherwise on the next
// click or key). This computer -> desktop: on Ctrl+V / Shift+Insert the
// browser's own paste event gives us the text without a permission prompt;
// it goes to the desktop first, then the key press, so the app pastes it.

let clipKnown = null;   // the text both sides have
let clipToWrite = null; // desktop text not yet written here
let pasteKey = null;    // a paste key press waiting for the paste event

function writeClipboard() {
  if (clipToWrite === null || !navigator.clipboard) return;
  const text = clipToWrite;
  navigator.clipboard.writeText(text).then(() => {
    if (clipToWrite === text) clipToWrite = null;
  }, () => {});
}
function onClipboard(text) {
  clipKnown = text;
  clipToWrite = text;
  writeClipboard();
}
window.addEventListener("pointerdown", () => { writeClipboard(); resumeAudio(); }, true);

function isPaste(e) {
  return (e.code === "KeyV" && (e.ctrlKey || e.metaKey)) || (e.code === "Insert" && e.shiftKey);
}
function flushPaste() {
  if (!pasteKey) return;
  clearTimeout(pasteKey.timer);
  sendKey(pasteKey.code, true);
  pasteKey = null;
}
document.addEventListener("paste", (e) => {
  if (!deskActive()) return;
  e.preventDefault();
  const text = e.clipboardData ? e.clipboardData.getData("text/plain") : "";
  if (text !== clipKnown) {
    const bytes = new TextEncoder().encode(text);
    if (bytes.length > 60000) {
      showNotice("Too much text to paste on the phone's desktop.");
    } else {
      const m = new Uint8Array(bytes.length + 1);
      m[0] = MSG.CLIPBOARD;
      m.set(bytes, 1);
      send(m);
      clipKnown = text;
    }
  }
  flushPaste();
});

window.addEventListener("keydown", (e) => {
  if (!deskActive()) return;
  writeClipboard();
  resumeAudio();
  const code = KEYMAP[e.code];
  if (!code) return;
  if (isPaste(e) && !e.repeat && document.activeElement !== $("ime")) {
    // Not prevented: the browser fires "paste" next (flushPaste); the
    // timer covers browsers that do not.
    flushPaste();
    heldKeys.add(code);
    pasteKey = { code, timer: setTimeout(flushPaste, 300) };
    return;
  }
  e.preventDefault();
  if (e.repeat) return; // the phone repeats held keys itself
  heldKeys.add(code);
  sendKey(code, true);
});
window.addEventListener("keyup", (e) => {
  if (!deskActive()) return;
  const code = KEYMAP[e.code];
  if (!code) return;
  e.preventDefault();
  if (pasteKey && pasteKey.code === code) flushPaste();
  heldKeys.delete(code);
  sendKey(code, false);
});

function releaseKeys() {
  if (pasteKey) {
    clearTimeout(pasteKey.timer);
    heldKeys.delete(pasteKey.code); // never sent down
    pasteKey = null;
  }
  for (const code of heldKeys) sendKey(code, false);
  heldKeys.clear();
}
window.addEventListener("blur", releaseKeys);
document.addEventListener("visibilitychange", () => {
  if (document.hidden) releaseKeys();
});

// Tablets: the system keyboard types into a hidden field; forward ASCII as
// key presses (the phone's US layout decides the result).
const ime = $("ime");
if (matchMedia("(pointer: coarse)").matches) $("kbd").hidden = false;
$("kbd").addEventListener("click", () => ime.focus());
function tapKey(code, shift) {
  if (shift) sendKey(42, true);
  sendKey(code, true);
  sendKey(code, false);
  if (shift) sendKey(42, false);
}
ime.addEventListener("beforeinput", (e) => {
  e.preventDefault();
  if (e.inputType === "deleteContentBackward") return tapKey(14, false);
  if (e.inputType === "insertLineBreak" || e.inputType === "insertParagraph")
    return tapKey(28, false);
  for (const ch of e.data || "") {
    const k = CHARKEYS[ch];
    if (k) tapKey(k.code, k.shift);
  }
});
ime.addEventListener("keydown", (e) => {
  const special = { Backspace: 14, Enter: 28, Tab: 15, Escape: 1,
    ArrowLeft: 105, ArrowRight: 106, ArrowUp: 103, ArrowDown: 108 };
  if (special[e.key]) {
    e.preventDefault();
    tapKey(special[e.key], false);
  }
});

showSound();
$("sound").addEventListener("click", () => {
  soundOn = !soundOn;
  try {
    localStorage.setItem("sound", soundOn ? "on" : "off");
  } catch (err) {
    /* remembered for this page only */
  }
  showSound();
  if (!soundOn && audioCtx) {
    audioCtx.close().catch(() => {});
    audioCtx = null;
  }
  resumeAudio();
  canvas.focus();
});

$("full").addEventListener("click", async () => {
  if (document.fullscreenElement) {
    await document.exitFullscreen();
    return;
  }
  await $("desk").requestFullscreen();
  // Lets Esc, Alt+Tab etc. reach the phone (Chromium).
  if (navigator.keyboard && navigator.keyboard.lock) navigator.keyboard.lock().catch(() => {});
  canvas.focus();
});

// --- start ---------------------------------------------------------------

(async () => {
  if (!("VideoDecoder" in window) || !window.isSecureContext) {
    show("unsupported");
    return;
  }
  try {
    const r = await fetch("/api/session", { cache: "no-store" });
    if (r.ok) connect();
    else if (r.status === 503) showLogin("Remote desktop is turned off on the phone.");
    else showLogin();
  } catch (err) {
    showLogin("The phone does not answer.");
  }
})();
