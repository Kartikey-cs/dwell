// Shared by the viewer, the tracker and the browser helper: where dwell.db lives, starting at
// sign-in and opening the viewer, and so that the viewer and tracker see an app the same way: its
// key, name and kind, the user's own settings (kinds they set, apps they hid, daily limits) and
// browser sessions cut into sites. Static functions in a header: each program is one translation unit, and inline so a
// program that uses only some of them builds without warnings.

#pragma once
#include <windows.h>
#include <shellapi.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <wchar.h>
#include "sqlite3.h"

enum { K_WORK, K_BROWSING, K_MEDIA, K_CHAT, NK };

// %LOCALAPPDATA%\Dwell\<file>: the tracker, the viewer and the browser helper all keep dwell.db
// there. Makes the folder if it is missing.
static inline bool dwell_path(wchar_t *out, const wchar_t *file)
{
	if (GetEnvironmentVariableW(L"LOCALAPPDATA", out, MAX_PATH) == 0) {
		return false;
	}
	wcscat_s(out, MAX_PATH, L"\\Dwell");
	CreateDirectoryW(out, 0); // already there is fine
	wcscat_s(out, MAX_PATH, L"\\");
	wcscat_s(out, MAX_PATH, file);
	return true;
}

// ---- starting ----

// `exe` in the same folder as the running program; false when it isn't there.
static inline bool dwell_sibling(wchar_t *p, DWORD n, const wchar_t *exe)
{
	DWORD l = GetModuleFileNameW(NULL, p, n);
	if (l == 0 || l >= n) {
		return false;
	}
	wchar_t *s = wcsrchr(p, L'\\');
	if (!s || (DWORD)(s + 1 - p) + wcslen(exe) + 1 > n) {
		return false;
	}
	wcscpy_s(s + 1, n - (DWORD)(s + 1 - p), exe);
	return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

// The tracker's file name: the installer, the tray menu and the viewer all look for it.
#define DWELL_TRACKER L"Dwell-Tracker.exe"

// Start tracking when I sign in: Dwell-Tracker.exe, beside the program that sets it, in the user's
// Run key (no admin needed). That entry stays once made, so Dwell is always listed in Task
// Manager's Startup apps; on and off are Task Manager's own Enabled and Disabled, stored in
// StartupApproved. Either switch, here or there, changes the same setting.
#define DWELL_RUN L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define DWELL_RUN_OK L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"

static inline bool starts_at_signin(void)
{
	if (RegGetValueW(HKEY_CURRENT_USER, DWELL_RUN, L"Dwell", RRF_RT_REG_SZ, NULL, NULL, NULL) != ERROR_SUCCESS) {
		return false;
	}
	BYTE b[12];
	DWORD sz = sizeof(b);
	if (RegGetValueW(HKEY_CURRENT_USER, DWELL_RUN_OK, L"Dwell", RRF_RT_REG_BINARY, NULL, b, &sz) == ERROR_SUCCESS
		&& sz > 0 && (b[0] & 1)) {
		return false; // switched off in Task Manager
	}
	return true;
}

static inline void set_signin(bool on)
{
	if (!on) {
		// Disabled the way Task Manager writes it: 3, then when, as a FILETIME.
		BYTE b[12] = { 3 };
		FILETIME ft;
		GetSystemTimeAsFileTime(&ft);
		memcpy(b + 4, &ft, sizeof(ft));
		RegSetKeyValueW(HKEY_CURRENT_USER, DWELL_RUN_OK, L"Dwell", REG_BINARY, b, sizeof(b));
		return;
	}
	wchar_t p[MAX_PATH], q[MAX_PATH + 4];
	if (!dwell_sibling(p, MAX_PATH, DWELL_TRACKER)) {
		return;
	}
	swprintf(q, MAX_PATH + 4, L"\"%ls\"", p);
	RegSetKeyValueW(HKEY_CURRENT_USER, DWELL_RUN, L"Dwell", REG_SZ, q, (DWORD)((wcslen(q) + 1) * sizeof(wchar_t)));
	BYTE b[12] = { 2 }; // enabled
	RegSetKeyValueW(HKEY_CURRENT_USER, DWELL_RUN_OK, L"Dwell", REG_BINARY, b, sizeof(b));
}

// Bring the viewer to the front, or start it: from where it last ran (it writes its path to
// HKCU\Software\Dwell\Viewer), else viewer.exe beside this program. False when neither works.
static inline bool open_viewer(void)
{
	HWND w = FindWindowW(L"DwellViewer", NULL);
	if (w) {
		if (IsIconic(w)) {
			ShowWindow(w, SW_RESTORE);
		}
		SetForegroundWindow(w);
		return true;
	}
	wchar_t p[MAX_PATH];
	DWORD sz = sizeof(p);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Viewer", RRF_RT_REG_SZ, NULL, p, &sz) == ERROR_SUCCESS
		&& (INT_PTR)ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL) > 32) {
		return true;
	}
	return dwell_sibling(p, MAX_PATH, L"viewer.exe")
		&& (INT_PTR)ShellExecuteW(NULL, L"open", p, NULL, NULL, SW_SHOWNORMAL) > 32;
}

// Known exes: display name and kind. Anything else shows its exe name and counts as work.
// TODO: this list is a guess, extend it as needed (or right-click an app in the viewer)
struct known {
	const char *stem;
	const wchar_t *name;
	int cat;
};

static const known tbl[] = {
	{ "code", L"VS Code", 0 }, { "devenv", L"Visual Studio", 0 }, { "windowsterminal", L"Terminal", 0 },
	{ "cmd", L"Terminal", 0 }, { "powershell", L"Terminal", 0 }, { "pwsh", L"Terminal", 0 },
	{ "explorer", L"Explorer", 0 }, { "notion", L"Notion", 0 }, { "obsidian", L"Obsidian", 0 },
	{ "chrome", L"Chrome", 1 }, { "msedge", L"Edge", 1 }, { "firefox", L"Firefox", 1 },
	{ "brave", L"Brave", 1 }, { "opera", L"Opera", 1 },
	{ "spotify", L"Spotify", 2 }, { "vlc", L"VLC", 2 }, { "wmplayer", L"Media Player", 2 },
	{ "mpv", L"mpv", 2 }, { "netflix", L"Netflix", 2 },
	{ "discord", L"Discord", 3 }, { "slack", L"Slack", 3 }, { "ms-teams", L"Teams", 3 },
	{ "teams", L"Teams", 3 }, { "whatsapp", L"WhatsApp", 3 }, { "telegram", L"Telegram", 3 },
	{ "signal", L"Signal", 3 }, { "zoom", L"Zoom", 3 },
};

// Sites (from the browser extension): kind by host, matching the host or any subdomain of it.
// Sites not listed count as browsing. TODO: also a guess, extend it as needed
struct ksite {
	const char *host;
	int cat;
};

static const ksite stbl[] = {
	{ "github.com", 0 }, { "gitlab.com", 0 }, { "stackoverflow.com", 0 }, { "docs.google.com", 0 },
	{ "notion.so", 0 }, { "claude.ai", 0 }, { "chatgpt.com", 0 }, { "localhost", 0 },
	{ "youtube.com", 2 }, { "netflix.com", 2 }, { "twitch.tv", 2 }, { "primevideo.com", 2 },
	{ "hotstar.com", 2 }, { "open.spotify.com", 2 },
	{ "web.whatsapp.com", 3 }, { "discord.com", 3 }, { "mail.google.com", 3 }, { "outlook.live.com", 3 },
	{ "web.telegram.org", 3 }, { "app.slack.com", 3 }, { "teams.microsoft.com", 3 },
};

// Lowercase exe name without ".exe": the key that groups an app's sessions. Sites are "/host".
static inline int app_key(const char *exe, char *key, bool *dotexe)
{
	int n = 0;
	while (exe[n] && n < 47) {
		char c = exe[n];
		if (c >= 'A' && c <= 'Z') {
			c += 32;
		}
		key[n] = c;
		n++;
	}
	key[n] = 0;
	*dotexe = n > 4 && strcmp(key + n - 4, ".exe") == 0;
	if (*dotexe) {
		key[n - 4] = 0;
	}
	return n;
}

// The kind the lists above give a key, before the user's own choice.
static inline int builtin_kind(const char *key)
{
	if (key[0] == '/') {
		int hl = (int)strlen(key + 1);
		for (int i = 0; i < (int)(sizeof(stbl) / sizeof(stbl[0])); i++) {
			int sl = (int)strlen(stbl[i].host);
			if (hl >= sl && strcmp(key + 1 + hl - sl, stbl[i].host) == 0 && (hl == sl || key[hl - sl] == '.')) {
				return stbl[i].cat;
			}
		}
		return K_BROWSING;
	}
	for (int i = 0; i < (int)(sizeof(tbl) / sizeof(tbl[0])); i++) {
		if (strcmp(tbl[i].stem, key) == 0) {
			return tbl[i].cat;
		}
	}
	return K_WORK;
}

// Display name: from the known list, else the exe's own casing ("DB Browser for SQLite"); a site
// is its host in lower case.
static inline void app_name(const char *exe, const char *key, int n, bool dotexe, wchar_t *name)
{
	if (key[0] == '/') {
		MultiByteToWideChar(CP_UTF8, 0, key + 1, -1, name, 32);
		name[31] = 0;
		return;
	}
	for (int i = 0; i < (int)(sizeof(tbl) / sizeof(tbl[0])); i++) {
		if (strcmp(tbl[i].stem, key) == 0) {
			wcscpy_s(name, 32, tbl[i].name);
			return;
		}
	}
	char nm[48];
	memcpy(nm, exe, n);
	nm[dotexe ? n - 4 : n] = 0;
	MultiByteToWideChar(CP_UTF8, 0, nm, -1, name, 32);
	name[31] = 0;
	name[0] = towupper(name[0]);
}

// ---- the user's settings ----
// HKCU\Software\Dwell\Kinds   app key = kind 0..3, overriding the lists above
// HKCU\Software\Dwell\Hidden  app key = 1: the viewer leaves the app out, limits ignore it
// HKCU\Software\Dwell\Limits  app key or "kind:N" = minutes a day
// Value names are the keys, UTF-8 stored as UTF-16.

struct pref {
	char key[48];
	DWORD v;
};

static pref pk[64], ph[64], pl[32];
static int npk, nph, npl;

static inline void load_group(const wchar_t *sub, pref *out, int max, int *n)
{
	*n = 0;
	wchar_t path[64] = L"Software\\Dwell\\";
	wcscat_s(path, 64, sub);
	HKEY k;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_READ, &k) != ERROR_SUCCESS) {
		return;
	}
	for (DWORD i = 0; *n < max; i++) {
		wchar_t nm[64];
		DWORD nl = 64, ty, v = 0, vl = sizeof(v);
		LONG r = RegEnumValueW(k, i, nm, &nl, NULL, &ty, (BYTE *)&v, &vl);
		if (r == ERROR_NO_MORE_ITEMS) {
			break;
		}
		if (r != ERROR_SUCCESS || ty != REG_DWORD) {
			continue;
		}
		pref *p = &out[*n];
		if (WideCharToMultiByte(CP_UTF8, 0, nm, -1, p->key, 48, 0, 0) > 0) {
			p->v = v;
			(*n)++;
		}
	}
	RegCloseKey(k);
}

static inline void load_prefs(void)
{
	load_group(L"Kinds", pk, 64, &npk);
	load_group(L"Hidden", ph, 64, &nph);
	load_group(L"Limits", pl, 32, &npl);
}

static inline int pref_at(const pref *p, int n, const char *key)
{
	for (int i = 0; i < n; i++) {
		if (strcmp(p[i].key, key) == 0) {
			return i;
		}
	}
	return -1;
}

// Set (or with del, remove) one setting.
static inline void save_pref(const wchar_t *sub, const char *key, DWORD v, bool del)
{
	wchar_t path[64] = L"Software\\Dwell\\";
	wcscat_s(path, 64, sub);
	wchar_t nm[64];
	if (MultiByteToWideChar(CP_UTF8, 0, key, -1, nm, 64) <= 0) {
		return;
	}
	if (del) {
		RegDeleteKeyValueW(HKEY_CURRENT_USER, path, nm);
	} else {
		RegSetKeyValueW(HKEY_CURRENT_USER, path, nm, REG_DWORD, &v, sizeof(v));
	}
}

static inline int kind_of(const char *key)
{
	int i = pref_at(pk, npk, key);
	return i >= 0 && pk[i].v < NK ? (int)pk[i].v : builtin_kind(key);
}

static inline bool is_hidden(const char *key)
{
	return nph > 0 && pref_at(ph, nph, key) >= 0;
}

// Whether time in app `key` counts toward limit `lk`. A site also counts toward its browser's
// limit (`bkey`, or NULL), so a limit on Chrome covers every site in it.
static inline bool limit_counts(const char *lk, const char *key, const char *bkey, int kind)
{
	if (strncmp(lk, "kind:", 5) == 0) {
		return kind == atoi(lk + 5);
	}
	return strcmp(lk, key) == 0 || (bkey && strcmp(lk, bkey) == 0);
}

// ---- sites ----
// The extension's helper (web.cpp) logs web(browser, host, time): from `time` on, the active tab
// of the browser's focused window showed `host`, or no site when NULL. A tracker session of that
// browser is split at these rows, so a site only gets time while its browser was the app in front
// (and you were not idle) and it was the tab on screen. Stretches with no site stay the browser's.
// Sites reach row_fn as "/host": '/' never occurs in an exe name. While a site is passed on,
// row_browser is its browser's key, else NULL.

typedef void (*row_fn)(const char *exe, long long st, long long en);

struct wev {
	long long t;
	int h; // offset of "/host" in wtxt, or -1 for no site
};

struct wlist {
	char key[48]; // browser, as app_key gives it
	wev *v;
	int n, cap;
};

static const int WSLACK = 2; // the extension reports a focus change a moment after the tracker sees it
static wlist wbr[8];
static int nwb;
static char *wtxt;
static int wtn, wtcap;
static const char *row_browser;

static inline void web_add(const char *browser, const char *host, long long t)
{
	if (!browser) {
		return;
	}
	char key[48];
	bool dx;
	app_key(browser, key, &dx);
	int b = 0;
	while (b < nwb && strcmp(wbr[b].key, key) != 0) {
		b++;
	}
	if (b == nwb) {
		if (nwb == 8) {
			return;
		}
		memset(&wbr[b], 0, sizeof(wbr[b]));
		strcpy_s(wbr[b].key, 48, key);
		nwb++;
	}
	wlist *l = &wbr[b];
	if (l->n == l->cap) {
		int c = l->cap ? l->cap * 2 : 256;
		wev *p = (wev *)realloc(l->v, c * sizeof(wev));
		if (!p) {
			return;
		}
		l->v = p;
		l->cap = c;
	}
	int h = -1;
	if (host && host[0]) {
		int len = (int)strlen(host) + 2;
		if (wtn + len > wtcap) {
			int c = wtcap * 2 > wtn + len + 4096 ? wtcap * 2 : wtn + len + 4096;
			char *p = (char *)realloc(wtxt, c);
			if (!p) {
				return;
			}
			wtxt = p;
			wtcap = c;
		}
		wtxt[wtn] = '/';
		memcpy(wtxt + wtn + 1, host, len - 1);
		h = wtn;
		wtn += len;
	}
	l->v[l->n].t = t;
	l->v[l->n].h = h;
	l->n++;
}

// Site rows for the sessions overlapping [lo, hi): the row in force when the first of them
// began, then every later row up to the end of the last one (or up to hi, for a session still
// running that is not in the db yet). No web table: nothing to split.
static inline void web_load(sqlite3 *db, long long lo, long long hi)
{
	long long from = lo, to = hi;
	sqlite3_stmt *q;
	if (sqlite3_prepare_v2(db, "SELECT MIN(start_time), MAX(end_time) FROM sessions WHERE end_time > ?1 AND start_time < ?2",
			-1, &q, 0) == SQLITE_OK) {
		sqlite3_bind_int64(q, 1, lo);
		sqlite3_bind_int64(q, 2, hi);
		if (sqlite3_step(q) == SQLITE_ROW && sqlite3_column_type(q, 0) != SQLITE_NULL) {
			from = sqlite3_column_int64(q, 0);
			to = sqlite3_column_int64(q, 1);
		}
		sqlite3_finalize(q);
	}
	if (from > lo && lo > LLONG_MIN) {
		from = lo; // a session of the caller's own may start before the db's first one
	}
	if (hi > to) {
		to = hi;
	}
	if (from > LLONG_MIN + WSLACK) {
		from += WSLACK;
	}
	// MAX() makes SQLite take the other columns from the row that has the max
	if (sqlite3_prepare_v2(db, "SELECT browser, host, MAX(time) FROM web WHERE time <= ?1 GROUP BY browser", -1, &q, 0)
		!= SQLITE_OK) {
		return;
	}
	sqlite3_bind_int64(q, 1, from);
	while (sqlite3_step(q) == SQLITE_ROW) {
		web_add((const char *)sqlite3_column_text(q, 0), (const char *)sqlite3_column_text(q, 1),
			sqlite3_column_int64(q, 2));
	}
	sqlite3_finalize(q);
	if (sqlite3_prepare_v2(db, "SELECT browser, host, time FROM web WHERE time > ?1 AND time < ?2 ORDER BY time, rowid",
			-1, &q, 0) != SQLITE_OK) {
		return;
	}
	sqlite3_bind_int64(q, 1, from);
	sqlite3_bind_int64(q, 2, to);
	while (sqlite3_step(q) == SQLITE_ROW) {
		web_add((const char *)sqlite3_column_text(q, 0), (const char *)sqlite3_column_text(q, 1),
			sqlite3_column_int64(q, 2));
	}
	sqlite3_finalize(q);
}

static inline void web_free(void)
{
	for (int i = 0; i < nwb; i++) {
		free(wbr[i].v);
	}
	nwb = 0;
	free(wtxt);
	wtxt = NULL;
	wtn = wtcap = 0;
}

static inline bool same_site(int a, int b)
{
	return a == b || (a >= 0 && b >= 0 && strcmp(wtxt + a, wtxt + b) == 0);
}

static row_fn user_fn;

// Pass a row on unless its app is hidden.
static inline void pass_row(const char *exe, long long st, long long en)
{
	if (nph > 0) {
		char key[48];
		bool dx;
		app_key(exe, key, &dx);
		if (is_hidden(key)) {
			return;
		}
	}
	user_fn(exe, st, en);
}

static inline void emit(const char *exe, const char *bkey, int h, long long a, long long b)
{
	if (b > a) {
		row_browser = h < 0 ? NULL : bkey;
		pass_row(h < 0 ? exe : wtxt + h, a, b);
		row_browser = NULL;
	}
}

// Pass one session to fn, cut into sites when it belongs to a browser with site rows. Rows of
// hidden apps are left out.
static inline void split(const char *exe, long long st, long long en, row_fn fn)
{
	user_fn = fn;
	char key[48];
	bool dx;
	app_key(exe, key, &dx);
	int b = 0;
	while (b < nwb && strcmp(wbr[b].key, key) != 0) {
		b++;
	}
	if (b == nwb) {
		pass_row(exe, st, en);
		return;
	}
	const wlist *l = &wbr[b];
	int i = 0, j = l->n; // first row after st + WSLACK
	while (i < j) {
		int m = (i + j) / 2;
		if (l->v[m].t <= st + WSLACK) {
			i = m + 1;
		} else {
			j = m;
		}
	}
	int h = i > 0 ? l->v[i - 1].h : -1;
	long long a = st;
	for (; i < l->n && l->v[i].t < en; i++) {
		if (same_site(l->v[i].h, h)) {
			continue;
		}
		emit(exe, l->key, h, a, l->v[i].t);
		a = l->v[i].t;
		h = l->v[i].h;
	}
	emit(exe, l->key, h, a, en);
}
