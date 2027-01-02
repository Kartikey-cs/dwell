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
let turn = 0; // counts focus() calls: an answer that arrives after a newer call is dropped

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

// A tab opened from a link (a question in a new tab) becomes active before its page commits: its
// url is still empty then, and pendingUrl holds the page it is opening. Chrome may never report the
// commit as a url change, so the pending page counts from the start.
function host(tab) {
  const url = tab && (tab.url || tab.pendingUrl);
  if (!url || tab.incognito) return null;
  try {
    const u = new URL(url);
    if (u.protocol !== 'http:' && u.protocol !== 'https:') return null; // new tab, settings, files
    return u.hostname.replace(/^www\./, '') || null;
  } catch {
    return null;
  }
}

// Focus moved to window `id` of this profile, or away from it (NONE).
// Chrome also reports NONE when focus leaves the page for a moment inside a window that stays in
// front (a tab opening, a bubble closing), often with no event when it comes back. So NONE is
// checked against the window itself: only a window that is really no longer active means away.
async function focus(id) {
  const my = ++turn;
  if (id === NONE) {
    let w;
    try {
      w = await chrome.windows.getLastFocused();
    } catch {}
    if (my !== turn) return;
    if (!w || !w.focused) {
      focusWin = NONE;
      return send(AWAY);
    }
    id = w.id;
  }
  focusWin = id;
  let tab;
  try {
    [tab] = await chrome.tabs.query({ active: true, windowId: id });
  } catch {}
  if (my === turn) send(host(tab)); // focus may have moved on while we waited
}

chrome.windows.onFocusChanged.addListener(focus);
// A tab event while this profile thinks it is away: focus(NONE) looks again, in case the away was
// one of Chrome's momentary ones. If it really is away, send() skips the repeated "away".
chrome.tabs.onActivated.addListener(({ windowId }) => {
  if (windowId === focusWin || focusWin === NONE) focus(focusWin);
});
// The front tab changed its address, or started or finished loading: look again. send() skips a
// site that is already reported, so this writes nothing new while the site stays the same.
chrome.tabs.onUpdated.addListener((id, change, tab) => {
  if ((change.url || change.status) && tab.active && (tab.windowId === focusWin || focusWin === NONE)) focus(focusWin);
});

// On start (browser start, install, reload, or the service worker waking): find the focused window.
async function start() {
  try {
    const w = await chrome.windows.getLastFocused();
    if (w.focused && focusWin === NONE && turn === 0) focus(w.id);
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
