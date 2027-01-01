// Dwell popup: time on the site in front, and its settings. It asks the helper (dwell-web.exe) on a
// connection of its own, one question and one answer; the helper reads dwell.db the way the viewer
// does, so both show the same minutes. The only thing kept here is the theme, so the popup opens in
// Dwell's colours before the answer comes.

const $ = (id) => document.getElementById(id);
const app = $('app');
const DAY = ['M', 'T', 'W', 'T', 'F', 'S', 'S'];
const DAYNAME = ['Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday', 'Sunday'];
const LIMITS = [0, 15, 30, 60, 120]; // minutes; a limit set to something else in Dwell gets its own segment
let host = null;

if (localStorage.getItem('dusk') === '1') document.documentElement.classList.add('dusk');

// As the viewer writes it: whole minutes, "1h 05m" from an hour on.
function dur(s) {
  const m = Math.floor((s + 30) / 60);
  if (m === 0 && s > 0) return '<1m';
  if (m >= 60) return `${Math.floor(m / 60)}h ${String(m % 60).padStart(2, '0')}m`;
  return `${m}m`;
}

// A limit as a short label: "Off", "45m", "1h", "1h 30m".
function mins(m) {
  if (!m) return 'Off';
  if (m < 60) return `${m}m`;
  return m % 60 ? `${Math.floor(m / 60)}h ${m % 60}m` : `${m / 60}h`;
}

function ask(msg) {
  return new Promise((done) => {
    chrome.runtime.sendNativeMessage('dwell.web', msg, (r) => {
      void chrome.runtime.lastError; // no helper: r is undefined
      done(r || null);
    });
  });
}

// The same host the background script reports: http(s) only, without "www.".
function hostOf(tab) {
  if (!tab || tab.incognito || !tab.url) return null;
  try {
    const u = new URL(tab.url);
    if (u.protocol !== 'http:' && u.protocol !== 'https:') return null;
    return u.hostname.replace(/^www\./, '') || null;
  } catch {
    return null;
  }
}

function say(text) {
  $('status').textContent = text;
}

// A page Dwell doesn't track, or no helper; without the helper, "Open Dwell" can't work either.
function message(text, canOpen = true) {
  if (!host) $('host').textContent = 'Dwell';
  $('msgtext').textContent = text;
  $('msgrows').hidden = !canOpen;
  app.dataset.state = 'message';
}

// A clock face filled from twelve o'clock, as beside app names in Dwell.
function pie(f) {
  if (f <= 0) return 'M8 8 L8 3';
  if (f >= 1) return 'M8 1.5 A6.5 6.5 0 1 1 7.99 1.5 Z'; // used up: the whole face, not a dot in a ring
  const a = f * 2 * Math.PI;
  const x = 8 + 5 * Math.sin(a), y = 8 - 5 * Math.cos(a);
  return `M8 8 L8 3 A5 5 0 ${f > 0.5 ? 1 : 0} 1 ${x.toFixed(2)} ${y.toFixed(2)} Z`;
}

function show(r) {
  if (!r || !r.ok) {
    message("Dwell's helper isn't answering. In the Dwell folder, run ", false);
    const f = document.createElement('span');
    f.className = 'nowrap';
    f.textContent = 'install-web.ps1';
    $('msgtext').append(f, ', then open this again.');
    return;
  }
  document.documentElement.classList.toggle('dusk', !!r.dusk);
  localStorage.setItem('dusk', r.dusk ? '1' : '0');

  if (!r.tracked) {
    $('untext').textContent =
      `Dwell leaves ${host} out. Time here counts as ${r.bname}, without the site's name.`;
    $('forget-ask').hidden = r.visits === 0;
    $('confirm').hidden = true;
    $('confirmtext').textContent =
      `Forget every recorded visit to ${host}? That time stays in Dwell as ${r.bname}, without the site's name. This can't be undone.`;
    app.dataset.state = 'untracked';
    return;
  }

  const today = r.week[r.wd];
  $('today').textContent = dur(today);
  if (today <= 0) {
    $('lead').textContent = 'Nothing here yet.';
  } else {
    const pct = r.btoday > 0 ? (100 * today) / r.btoday : 0;
    const share = pct >= 1 ? `${Math.round(pct)}%` : 'Under 1%';
    $('lead').textContent = `${share} of your time in ${r.bname}`;
  }

  const max = Math.max(...r.week, r.limit * 60, 60);
  const week = $('week');
  week.replaceChildren();
  const spoken = [];
  r.week.forEach((v, i) => {
    const d = document.createElement('div');
    d.className = 'day' + (i === r.wd ? ' today' : '') + (i > r.wd ? ' future' : '');
    d.style.setProperty('--i', i);
    const col = document.createElement('div');
    col.className = 'col';
    if (i <= r.wd && v > 0) {
      const f = document.createElement('div');
      f.className = 'fill';
      f.style.height = `${Math.max(2, (30 * v) / max)}px`;
      col.append(f);
    }
    const lab = document.createElement('span');
    lab.textContent = DAY[i];
    d.title = i > r.wd ? DAYNAME[i] : `${DAYNAME[i]}: ${dur(v)}`;
    d.append(col, lab);
    week.append(d);
    if (i <= r.wd) spoken.push(`${DAYNAME[i]} ${dur(v)}`);
  });
  week.setAttribute('aria-label', `This week: ${spoken.join(', ')}`);
  $('weektot').textContent = dur(r.week.reduce((a, b) => a + b, 0));

  const seg = $('limit');
  const opts = LIMITS.includes(r.limit) ? LIMITS : [...LIMITS, r.limit].sort((a, b) => a - b);
  seg.replaceChildren(
    ...opts.map((m) => {
      const b = document.createElement('button');
      b.textContent = mins(m);
      b.dataset.m = m;
      b.setAttribute('aria-pressed', m === r.limit);
      if (m) b.title = `${mins(m)} a day`;
      return b;
    })
  );
  const note = $('limitnote');
  note.hidden = r.limit === 0;
  if (r.limit > 0) {
    const left = r.limit * 60 - today;
    note.classList.toggle('over', left < 0);
    $('limittext').textContent = left < 0 ? `Over by ${dur(-left)}` : `${dur(left)} left`;
    $('pie').setAttribute('d', pie(today / (r.limit * 60)));
  }
  app.dataset.state = 'tracked';
}

// The background script reports the site again, so a change of tracking applies at once.
function resend() {
  chrome.runtime.sendMessage({ resend: 1 }).catch(() => {});
}

$('limit').addEventListener('click', async (e) => {
  const b = e.target.closest('button');
  if (!b || b.getAttribute('aria-pressed') === 'true') return;
  const m = +b.dataset.m;
  show(await ask({ do: 'limit', h: host, m }));
  $('limit').querySelector('[aria-pressed="true"]')?.focus();
  say(m ? 'Saved. Dwell notifies you once on the day you pass it.' : 'Limit removed.');
});

$('untrack').addEventListener('click', async () => {
  show(await ask({ do: 'untrack', h: host }));
  resend();
  say('');
});

$('track').addEventListener('click', async () => {
  show(await ask({ do: 'track', h: host }));
  resend();
  say('Tracking again from now.');
});

$('forget-ask').addEventListener('click', () => {
  $('forget-ask').hidden = true;
  $('confirm').hidden = false;
  $('forget-no').focus();
});
$('forget-no').addEventListener('click', () => {
  $('confirm').hidden = true;
  $('forget-ask').hidden = false;
});
$('forget-yes').addEventListener('click', async () => {
  show(await ask({ do: 'forget', h: host }));
  say('Past visits forgotten.');
});

document.querySelectorAll('button.open').forEach((b) =>
  b.addEventListener('click', async () => {
    const r = await ask({ do: 'open' });
    if (r && r.ok) window.close();
    else say(r ? 'Open Dwell once from its folder, so the extension can find it.' : "Dwell's helper isn't answering.");
  })
);

(async () => {
  let tab;
  try {
    [tab] = await chrome.tabs.query({ active: true, currentWindow: true });
  } catch {}
  host = hostOf(tab);
  if (!host) {
    message("This page isn't a website, so Dwell doesn't track it.");
    return;
  }
  $('host').textContent = host;
  const fav = $('fav');
  fav.src = `/_favicon/?pageUrl=${encodeURIComponent(tab.url)}&size=32`; // from the browser's cache, no request
  fav.onload = () => (fav.hidden = false);
  show(await ask({ do: 'sum', h: host }));
})();
