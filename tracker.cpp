// Dwell background tracker (Windows). No window; an icon in the notification area opens the
// viewer, and its menu sets starting at sign-in or quits. A hidden window receives the foreground-change
// hook, lock/unlock and suspend/resume events; one 15s timer handles idle detection and
// flushing. Finished sessions (exe, start, end) are buffered and written to SQLite in batches.
// The running session is written too, at each flush, and its end moved along, so the viewer and
// the browser popup count time as it passes rather than only after you switch apps.
// Failed flushes, dropped sessions and unsaved sessions at exit go to tracker.log next to the db.
// When daily limits are set (from the viewer), each flush also adds up today and sends one
// Windows notification a day for each limit passed.

#include <windows.h>
#include <wtsapi32.h>
#include <time.h>
#include <stdio.h>
#include <stdarg.h>
#include "sqlite3.h"
#include "dwell.h"
#include <windowsx.h>

// TODO: idle threshold is a guess, tune it
static const int IDLE_SEC = 180;
// TODO: timer period and flush interval (TICK_MS * FLUSH_TICKS = ~60s) are guesses
static const int TICK_MS = 15000;
static const int FLUSH_TICKS = 4;
static const int FLUSH_N = 32;
static const int MAXBUF = 128;
static const int NAMELEN = 256;

struct sess {
	char name[NAMELEN];
	long long st;
	long long en;
	long long wen; // end already in the db, written while it ran; 0 = not in the db yet
};

static sess buf[MAXBUF];
static int n;
static char cur[NAMELEN];
static long long cur_st;
static long long cur_wen; // end of the running session already in the db, 0 = not yet
static bool active;
static bool idle;
static bool locked;
static bool asleep;
static int ticks;
static wchar_t dbpath[MAX_PATH];
static wchar_t logpath[MAX_PATH];
static wchar_t logold[MAX_PATH];
static int fails; // flushes failed in a row
static long long fail_logged; // when the last failure was logged
static int dropped; // sessions lost to a full buffer since the last successful flush

static const long long FAIL_LOG_SEC = 3600; // while failing, repeat the log line at most hourly
static const LONGLONG LOG_MAX = 1 << 20; // then tracker.log moves to tracker.log.1

// Append one timestamped line to tracker.log. Opened per line (shared, so it can be read or
// deleted while the tracker runs); over LOG_MAX the file is moved to tracker.log.1 first.
static void logf(const char *fmt, ...)
{
	HANDLE h = CreateFileW(logpath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
		OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
	if (h == INVALID_HANDLE_VALUE) {
		return;
	}
	LARGE_INTEGER sz;
	if (GetFileSizeEx(h, &sz) && sz.QuadPart > LOG_MAX) {
		CloseHandle(h);
		MoveFileExW(logpath, logold, MOVEFILE_REPLACE_EXISTING);
		h = CreateFileW(logpath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
			OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
		if (h == INVALID_HANDLE_VALUE) {
			return;
		}
	}
	char line[600];
	time_t now = time(NULL);
	tm t;
	localtime_s(&t, &now);
	int k = (int)strftime(line, sizeof(line), "%Y-%m-%d %H:%M:%S  ", &t);
	va_list ap;
	va_start(ap, fmt);
	int m = vsnprintf(line + k, sizeof(line) - k - 2, fmt, ap);
	va_end(ap);
	if (m < 0 || m > (int)sizeof(line) - k - 3) {
		m = (int)sizeof(line) - k - 3; // truncated
	}
	k += m;
	line[k++] = '\r';
	line[k++] = '\n';
	DWORD wr;
	WriteFile(h, line, k, &wr, 0);
	CloseHandle(h);
}

// Record a failed flush: the first one at once, then at most once an hour while it keeps failing.
static void flush_failed(sqlite3 *db, const char *stage)
{
	fails++;
	long long now = time(NULL);
	if (fails == 1 || now - fail_logged >= FAIL_LOG_SEC) {
		fail_logged = now;
		logf("flush failed at %s: %s (code %d); %d sessions waiting, %d failed flushes in a row", stage,
			db ? sqlite3_errmsg(db) : "out of memory", db ? sqlite3_extended_errcode(db) : SQLITE_NOMEM, n, fails);
	}
	sqlite3_close(db); // also rolls back an open transaction
}

// Write one session: a new row, or the row written while it ran moved to its end (removed when
// it came to nothing). A row that is gone is written again. Statements: insert, move, remove.
static bool put_row(sqlite3_stmt **q, const char *name, long long st, long long wen, long long en)
{
	if (wen) {
		sqlite3_stmt *u = en > st ? q[1] : q[2];
		sqlite3_bind_text(u, 1, name, -1, SQLITE_STATIC);
		sqlite3_bind_int64(u, 2, st);
		sqlite3_bind_int64(u, 3, wen);
		if (en > st) {
			sqlite3_bind_int64(u, 4, en);
		}
		bool ok = sqlite3_step(u) == SQLITE_DONE;
		int moved = sqlite3_changes(sqlite3_db_handle(u));
		sqlite3_reset(u);
		if (!ok || en <= st || moved > 0) {
			return ok;
		}
	}
	if (en <= st) {
		return true;
	}
	sqlite3_bind_text(q[0], 1, name, -1, SQLITE_STATIC);
	sqlite3_bind_int64(q[0], 2, st);
	sqlite3_bind_int64(q[0], 3, en);
	bool ok = sqlite3_step(q[0]) == SQLITE_DONE;
	sqlite3_reset(q[0]);
	return ok;
}

// Write buffered sessions, and the running one so far, in one transaction. The db is opened per
// flush so no cache stays resident. Nothing buffered and nothing running: the db is not opened.
static void flush()
{
	long long now = time(NULL);
	bool live = active && now > cur_st;
	if (n == 0 && !live) {
		return;
	}
	sqlite3 *db;
	if (sqlite3_open16(dbpath, &db) != SQLITE_OK) {
		flush_failed(db, "open");
		return;
	}
	sqlite3_busy_timeout(db, 2000);
	// the index keeps "today so far" (limits) and the viewer's date ranges from reading every row
	if (sqlite3_exec(db,
			"CREATE TABLE IF NOT EXISTS sessions(exe TEXT NOT NULL, start_time INTEGER NOT NULL, end_time INTEGER NOT NULL);"
			"CREATE INDEX IF NOT EXISTS sessions_end ON sessions(end_time); BEGIN",
			0, 0, 0) != SQLITE_OK) {
		flush_failed(db, "begin");
		return;
	}
	static const char *SQL[3] = {
		"INSERT INTO sessions VALUES(?1,?2,?3)",
		"UPDATE sessions SET end_time = ?4 WHERE end_time = ?3 AND start_time = ?2 AND exe = ?1",
		"DELETE FROM sessions WHERE end_time = ?3 AND start_time = ?2 AND exe = ?1",
	};
	sqlite3_stmt *q[3] = {};
	bool ok = true;
	for (int i = 0; i < 3 && ok; i++) {
		ok = sqlite3_prepare_v2(db, SQL[i], -1, &q[i], 0) == SQLITE_OK;
	}
	if (!ok) {
		for (int i = 0; i < 3; i++) {
			sqlite3_finalize(q[i]);
		}
		flush_failed(db, "prepare");
		return;
	}
	for (int i = 0; i < n && ok; i++) {
		ok = put_row(q, buf[i].name, buf[i].st, buf[i].wen, buf[i].en);
	}
	if (ok && live) {
		ok = put_row(q, cur, cur_st, cur_wen, now);
	}
	for (int i = 0; i < 3; i++) {
		sqlite3_finalize(q[i]); // errmsg stays set for the log line
	}
	if (!ok) {
		flush_failed(db, "insert");
		return;
	}
	if (sqlite3_exec(db, "COMMIT", 0, 0, 0) != SQLITE_OK) {
		flush_failed(db, "commit");
		return;
	}
	sqlite3_close(db);
	if (fails > 0) {
		logf("flush ok again after %d failed flushes; wrote %d sessions", fails, n);
	}
	if (dropped > 0) {
		logf("%d sessions were dropped while the buffer was full", dropped);
	}
	if (live) {
		cur_wen = now;
	}
	n = 0;
	fails = 0;
	dropped = 0;
}

// End the running session at `end` and buffer it.
static void close_cur(long long end)
{
	if (!active) {
		return;
	}
	active = false;
	long long wen = cur_wen;
	cur_wen = 0;
	if (end <= cur_st && !wen) {
		return; // nothing to keep; a row written while it ran is removed at the next flush
	}
	if (n == MAXBUF) { // flush keeps failing, drop rather than grow
		if (dropped == 0) {
			logf("buffer full (%d sessions): dropping new sessions until a flush succeeds", MAXBUF);
		}
		dropped++;
		return;
	}
	strcpy_s(buf[n].name, NAMELEN, cur);
	buf[n].st = cur_st;
	buf[n].en = end;
	buf[n].wen = wen;
	n++;
	// early flush only while flushes work: when the db is locked, each try blocks for the busy
	// timeout, and retrying on every app switch would stall the hook; the timer keeps retrying
	if (n >= FLUSH_N && fails == 0) {
		flush();
	}
}

// Fill name with the exe name of pid.
static void exe_name(DWORD pid, char *name)
{
	strcpy_s(name, NAMELEN, "unknown"); // TODO: protected/elevated processes can't be queried, recorded as "unknown"
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (h) {
		wchar_t p[MAX_PATH];
		DWORD len = MAX_PATH;
		if (QueryFullProcessImageNameW(h, 0, p, &len)) {
			wchar_t *base = wcsrchr(p, L'\\');
			if (base) {
				base++;
			} else {
				base = p;
			}
			WideCharToMultiByte(CP_UTF8, 0, base, -1, name, NAMELEN, 0, 0);
		}
		CloseHandle(h);
	}
}

// ---- tray icon ----
// Always there while the tracker runs (in the notification area's overflow until you drag it out):
// click to open the viewer, right-click for the menu. Limit notifications come from it too. If
// Explorer restarts, "TaskbarCreated" says to add it again; if it isn't up yet at sign-in, the
// timer tries again.

static HWND wnd;
static bool tray; // the icon is up
static const UINT WM_TRAY = WM_APP + 1;
static UINT wm_taskbar;
static HICON ico_s, ico_l; // dwell.rc, in the tray and in notifications
enum { TM_OPEN = 1, TM_SIGNIN, TM_QUIT };

static void tray_data(NOTIFYICONDATAW *nd)
{
	memset(nd, 0, sizeof(*nd));
	nd->cbSize = sizeof(*nd);
	nd->hWnd = wnd;
	nd->uID = 1;
}

static void tray_add(void)
{
	if (!ico_s) {
		HINSTANCE me = GetModuleHandleW(NULL);
		ico_s = (HICON)LoadImageW(me, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
			GetSystemMetrics(SM_CYSMICON), 0);
		ico_l = (HICON)LoadImageW(me, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
			GetSystemMetrics(SM_CYICON), 0);
	}
	NOTIFYICONDATAW nd;
	tray_data(&nd);
	nd.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
	nd.uCallbackMessage = WM_TRAY;
	nd.hIcon = ico_s ? ico_s : LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
	wcscpy_s(nd.szTip, 128, L"Dwell is tracking");
	if (!Shell_NotifyIconW(NIM_ADD, &nd)) {
		return;
	}
	nd.uVersion = NOTIFYICON_VERSION_4;
	Shell_NotifyIconW(NIM_SETVERSION, &nd);
	tray = true;
}

static void tray_off(void)
{
	if (tray) {
		NOTIFYICONDATAW nd;
		tray_data(&nd);
		Shell_NotifyIconW(NIM_DELETE, &nd);
		tray = false;
	}
}

static void tray_menu(int x, int y)
{
	HMENU m = CreatePopupMenu();
	if (!m) {
		return;
	}
	wchar_t me[MAX_PATH];
	AppendMenuW(m, MF_STRING, TM_OPEN, L"Open Dwell");
	SetMenuDefaultItem(m, TM_OPEN, FALSE);
	AppendMenuW(m, MF_SEPARATOR, 0, NULL);
	AppendMenuW(m, MF_STRING | (starts_at_signin() ? MF_CHECKED : 0)
		| (dwell_sibling(me, MAX_PATH, DWELL_TRACKER) ? 0 : MF_GRAYED), TM_SIGNIN, L"Start when I sign in");
	AppendMenuW(m, MF_SEPARATOR, 0, NULL);
	AppendMenuW(m, MF_STRING, TM_QUIT, L"Stop tracking and quit");
	SetForegroundWindow(wnd); // so the menu closes when you click elsewhere
	UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
	int c = (int)TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | align, x, y, wnd, NULL);
	PostMessageW(wnd, WM_NULL, 0, 0);
	DestroyMenu(m);
	if (c == TM_OPEN) {
		open_viewer();
	} else if (c == TM_SIGNIN) {
		set_signin(!starts_at_signin());
	} else if (c == TM_QUIT) {
		DestroyWindow(wnd);
	}
}

// ---- daily limits ----
// Limits live in HKCU\Software\Dwell\Limits (dwell.h). Once a minute, after the flush, today's
// time toward each is added up the way the viewer does it (sites split out, hidden apps left out)
// from the db, plus what of the buffer and the running session is not in it yet. A limit passed gets one notification a day,
// remembered in HKCU\Software\Dwell\Notified. No limits set: one registry read, nothing else.

static long long day0;
static double lim_s[32];

static void lim_row(const char *exe, long long st, long long en)
{
	long long lo = st > day0 ? st : day0;
	if (en <= lo) {
		return;
	}
	char key[48];
	bool dx;
	app_key(exe, key, &dx);
	int kind = kind_of(key);
	for (int i = 0; i < npl; i++) {
		if (limit_counts(pl[i].key, key, row_browser, kind)) {
			lim_s[i] += (double)(en - lo);
		}
	}
}

// "31m", "1h 05m"
static void mins(wchar_t *o, double sec)
{
	int m = (int)((sec + 30) / 60);
	if (m >= 60) {
		swprintf(o, 16, L"%dh %02dm", m / 60, m % 60);
	} else {
		swprintf(o, 16, L"%dm", m);
	}
}

static void notify(const char *key, double used, DWORD lim)
{
	static const wchar_t *KN[NK] = { L"Work", L"Browsing", L"Media", L"Chat" };
	wchar_t nm[48], u[16], l[40];
	if (strncmp(key, "kind:", 5) == 0) {
		int c = atoi(key + 5);
		wcscpy_s(nm, 48, KN[c >= 0 && c < NK ? c : 0]);
	} else {
		wchar_t n32[32];
		app_name(key, key, (int)strlen(key), false, n32);
		wcscpy_s(nm, 48, n32);
	}
	mins(u, used);
	if (lim < 60) {
		swprintf(l, 40, L"%lu minutes", lim);
	} else if (lim % 60 == 0) {
		swprintf(l, 40, lim == 60 ? L"%lu hour" : L"%lu hours", lim / 60);
	} else {
		swprintf(l, 40, L"%lu hour%ls %lu minutes", lim / 60, lim >= 120 ? L"s" : L"", lim % 60);
	}
	if (!tray) {
		tray_add();
	}
	NOTIFYICONDATAW nd;
	tray_data(&nd);
	nd.uFlags = NIF_INFO;
	nd.hBalloonIcon = ico_l;
	wcscpy_s(nd.szInfoTitle, 64, L"Dwell");
	swprintf(nd.szInfo, 256, L"%ls: %ls today. You set %ls.", nm, u, l);
	nd.dwInfoFlags = (ico_l ? NIIF_USER | NIIF_LARGE_ICON : NIIF_INFO) | NIIF_RESPECT_QUIET_TIME;
	Shell_NotifyIconW(NIM_MODIFY, &nd);
	logf("limit passed: %s, %d of %lu minutes", key, (int)((used + 30) / 60), lim);
}

static void check_limits(long long now)
{
	load_prefs();
	if (npl == 0) {
		return;
	}
	time_t tn = (time_t)now;
	tm t;
	localtime_s(&t, &tn);
	int stamp = (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
	t.tm_hour = t.tm_min = t.tm_sec = 0;
	t.tm_isdst = -1;
	day0 = mktime(&t);
	memset(lim_s, 0, sizeof(lim_s));

	char path[MAX_PATH * 3];
	WideCharToMultiByte(CP_UTF8, 0, dbpath, -1, path, sizeof(path), 0, 0);
	sqlite3 *db = NULL;
	if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) {
		sqlite3_close(db);
		return; // no db yet; the next minute tries again
	}
	sqlite3_busy_timeout(db, 500);
	web_load(db, day0, now + 1);
	sqlite3_stmt *q;
	if (sqlite3_prepare_v2(db, "SELECT exe, start_time, end_time FROM sessions WHERE end_time > ?1", -1, &q, 0) == SQLITE_OK) {
		sqlite3_bind_int64(q, 1, day0);
		while (sqlite3_step(q) == SQLITE_ROW) {
			const char *exe = (const char *)sqlite3_column_text(q, 0);
			if (exe) {
				split(exe, sqlite3_column_int64(q, 1), sqlite3_column_int64(q, 2), lim_row);
			}
		}
		sqlite3_finalize(q);
	}
	// not written yet: a session written while it ran is in the db up to wen, and only its rest counts
	// here; a flush that failed left that row as it was. A buffered session that ended before wen
	// overlaps its row; its shorter end is not in the db yet, so the row alone counts.
	for (int i = 0; i < n; i++) {
		long long from = buf[i].wen ? buf[i].wen : buf[i].st;
		if (buf[i].en > day0 && buf[i].en > from) {
			split(buf[i].name, from, buf[i].en, lim_row);
		}
	}
	long long from = cur_wen ? cur_wen : cur_st;
	if (active && now > from) {
		split(cur, from, now, lim_row);
	}
	web_free();
	sqlite3_close(db);

	for (int i = 0; i < npl; i++) {
		if (pl[i].v == 0 || lim_s[i] < pl[i].v * 60.0) {
			continue;
		}
		wchar_t nm[64];
		if (MultiByteToWideChar(CP_UTF8, 0, pl[i].key, -1, nm, 64) <= 0) {
			continue;
		}
		DWORD last = 0, sz = sizeof(last);
		RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dwell\\Notified", nm, RRF_RT_REG_DWORD, NULL, &last, &sz);
		if (last == (DWORD)stamp) {
			continue;
		}
		DWORD v = (DWORD)stamp;
		RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Dwell\\Notified", nm, REG_DWORD, &v, sizeof(v));
		notify(pl[i].key, lim_s[i], pl[i].v);
	}
}

// Start a session for whatever window is in front now. Same exe as the running one: keep it going.
static void enter(long long ts)
{
	HWND w = GetForegroundWindow();
	DWORD pid = 0;
	if (w) {
		GetWindowThreadProcessId(w, &pid);
	}
	if (pid == 0) {
		close_cur(ts); // no foreground window (desktop switch)
		return;
	}
	wchar_t cls[64];
	GetClassNameW(w, cls, 64);
	if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0) {
		close_cur(ts); // desktop in front: not using an app
		return;
	}

	// Only windows with a taskbar button count (the Alt-Tab test); others are transient, keep the session
	LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
	if (ex & WS_EX_TOOLWINDOW) {
		return;
	}
	if (GetWindow(w, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) {
		return;
	}
	if (wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
		return;
	}

	char name[NAMELEN];
	exe_name(pid, name);

	// UWP apps live in an ApplicationFrameWindow, the real app owns the CoreWindow child
	if (wcscmp(cls, L"ApplicationFrameWindow") == 0) {
		HWND c = FindWindowExW(w, 0, L"Windows.UI.Core.CoreWindow", 0);
		if (!c) {
			return;
		}
		GetWindowThreadProcessId(c, &pid);
		exe_name(pid, name);
	}

	if (active && strcmp(name, cur) == 0) {
		return;
	}
	close_cur(ts);
	strcpy_s(cur, NAMELEN, name);
	cur_st = ts;
	active = true;
}

// Close the session where idle began, or restart it where input resumed.
static void idle_check(long long now)
{
	LASTINPUTINFO li = { sizeof(li), 0 };
	if (!GetLastInputInfo(&li)) {
		return;
	}
	long long ms = GetTickCount() - li.dwTime; // unsigned subtract survives tick wraparound
	if (ms >= IDLE_SEC * 1000LL) {
		if (!idle) {
			idle = true;
			close_cur(now - ms / 1000);
		}
	} else if (idle) {
		idle = false;
		if (!locked && !asleep) {
			enter(now - ms / 1000);
		}
	}
}

// Call after locked/asleep changed.
static void sync(long long now)
{
	if (locked || asleep) {
		close_cur(now);
		return;
	}
	idle_check(now);
	if (!idle) {
		enter(now);
	}
}

static void CALLBACK on_fg(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD)
{
	if (locked || asleep) {
		return;
	}
	long long now = time(NULL);
	idle_check(now); // a foreground change while idle must not start a session
	if (!idle) {
		enter(now);
	}
}

static LRESULT CALLBACK wndproc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
	long long now = time(NULL);
	if (msg == wm_taskbar && wm_taskbar) { // Explorer restarted: its icons are gone
		tray = false;
		tray_add();
		return 0;
	}
	switch (msg) {
	case WM_TRAY:
		switch (LOWORD(lp)) {
		case NIN_SELECT:
		case NIN_KEYSELECT:
			open_viewer();
			break;
		case WM_CONTEXTMENU:
			tray_menu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp));
			break;
		}
		return 0;
	case WM_TIMER:
		if (!tray) {
			tray_add(); // the taskbar wasn't ready yet
		}
		idle_check(now);
		ticks++;
		if (ticks >= FLUSH_TICKS) {
			ticks = 0;
			flush();
			check_limits(now);
		}
		return 0;
	case WM_WTSSESSION_CHANGE:
		if (wp == WTS_SESSION_LOCK) {
			locked = true;
			sync(now);
		} else if (wp == WTS_SESSION_UNLOCK) {
			locked = false;
			sync(now);
		}
		return 0;
	case WM_POWERBROADCAST:
		if (wp == PBT_APMSUSPEND) {
			asleep = true;
			sync(now);
		} else if (wp == PBT_APMRESUMEAUTOMATIC) {
			asleep = false;
			sync(now);
		}
		return TRUE;
	case WM_ENDSESSION:
		if (wp) {
			close_cur(now);
			flush();
			if (n > 0) {
				logf("windows is ending the session: %d sessions could not be saved", n);
			}
		}
		return 0;
	case WM_CLOSE:
		DestroyWindow(w);
		return 0;
	case WM_DESTROY:
		tray_off();
		close_cur(now);
		flush();
		if (n > 0) {
			logf("exiting: %d sessions could not be saved", n);
		}
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(w, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int)
{
	// Dwell-Tracker.exe --quit: ask the running tracker to save and stop, the way its tray menu
	// does, and wait for it. The installer uses it before replacing or removing the programs.
	if (wcsstr(GetCommandLineW(), L" --quit")) {
		HWND t = FindWindowW(L"DwellTracker", NULL);
		if (t) {
			DWORD pid = 0;
			GetWindowThreadProcessId(t, &pid);
			HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
			PostMessageW(t, WM_CLOSE, 0, 0);
			if (h) {
				WaitForSingleObject(h, 10000);
				CloseHandle(h);
			}
		}
		return 0;
	}

	CreateMutexW(0, FALSE, L"Local\\DwellTracker"); // held until exit
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		return 0;
	}

	// a folder that cannot be made shows up at the first flush
	if (!dwell_path(dbpath, L"dwell.db") || !dwell_path(logpath, L"tracker.log")
		|| !dwell_path(logold, L"tracker.log.1")) {
		return 1;
	}
	logf("started, pid %lu", GetCurrentProcessId());

	WNDCLASSW wc = {};
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.lpszClassName = L"DwellTracker";
	if (!RegisterClassW(&wc)) {
		return 1;
	}
	// Top-level but never shown: message-only windows don't get power broadcasts.
	HWND w = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, 0, 0, inst, 0);
	if (!w) {
		return 1;
	}
	wnd = w;
	wm_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
	tray_add();
	if (!WTSRegisterSessionNotification(w, NOTIFY_FOR_THIS_SESSION)) {
		return 1;
	}
	if (!SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, 0, on_fg, 0, 0,
			WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS)) {
		return 1;
	}
	if (!SetTimer(w, 1, TICK_MS, 0)) {
		return 1;
	}

	sync(time(NULL)); // start with whatever is in front now

	MSG m;
	while (GetMessageW(&m, 0, 0, 0) > 0) {
		DispatchMessageW(&m);
	}
	return 0;
}
