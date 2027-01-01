// Dwell: report the site on screen to dwell-web.exe, the native helper that writes it to dwell.db.
// "On screen" means the active tab of this profile's focused window. Background tabs, other
// windows and a browser that is not in front report nothing, so they never collect time.
// Each profile runs its own copy of this: a profile reports only while one of its windows has
// focus, and says "away" when focus leaves it; the helper merges the profiles into one timeline.
// Only the host name is sent ("youtube.com"), never the path, query or page title.
// Everything here is event driven: no timers, no content scripts. The popup (popup.js) asks the
// helper on its own connection; sites you stop tracking are left out by the helper itself.

const NONE = chrome.windows.WINDOW_ID_NONE;
const AWAY = {}; // marker: focus left this profile

let port = null;
let sent; // last value sent on this port; undefined = nothing yet
let focusWin = NONE; // this profile's focused window, or NONE

function connect() {
  const p = chrome.runtime.connectNative('dwell.web');
  p.onDisconnect.addListener(() => {
    void chrome.runtime.lastError; // helper missing or exited; the next event reconnects
    if (port !== p) return; // an old port: never drop the current one
    port = null;
    sent = undefined;
  });
  port = p;
}

function send(v) {
  if (v === sent) return;
  if (!port) {
    if (v === AWAY) return; // nothing reported on this connection, so nothing to end
    connect();
  }
  sent = v;
  port.postMessage(v === AWAY ? { away: 1 } : { h: v });
}

function host(tab) {
  if (!tab || tab.incognito || !tab.url) return null;
  try {
    const u = new URL(tab.url);
    if (u.protocol !== 'http:' && u.protocol !== 'https:') return null; // new tab, settings, files
    return u.hostname.replace(/^www\./, '') || null;
  } catch {
    return null;
  }
}

// Focus moved to window `id` of this profile, or away from it (NONE).
async function focus(id) {
  focusWin = id;
  if (id === NONE) return send(AWAY);
  let tab;
  try {
    [tab] = await chrome.tabs.query({ active: true, windowId: id });
  } catch {}
  if (focusWin === id) send(host(tab)); // focus may have moved on while we waited
}

chrome.windows.onFocusChanged.addListener(focus);
chrome.tabs.onActivated.addListener(({ windowId }) => {
  if (windowId === focusWin) focus(windowId);
});
chrome.tabs.onUpdated.addListener((id, change, tab) => {
  if (change.url && tab.active && tab.windowId === focusWin) focus(focusWin);
});

// On start (browser start, install, reload, or the service worker waking): find the focused window.
async function start() {
  try {
    const w = await chrome.windows.getLastFocused();
    if (w.focused && focusWin === NONE) focus(w.id);
  } catch {}
}
// The popup changed whether a site is tracked: report the site again, so the helper applies it now.
chrome.runtime.onMessage.addListener((m) => {
  if (m && m.resend && focusWin !== NONE) {
    sent = undefined;
    focus(focusWin);
  }
});

chrome.runtime.onStartup.addListener(start);
chrome.runtime.onInstalled.addListener(start);
start();
