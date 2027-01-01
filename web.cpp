// Dwell site helper (dwell-web.exe): the native-messaging host of the Dwell browser extension.
// The browser starts one per connection (one per browser profile that has the extension) and ends
// it when that connection closes. It blocks reading stdin, so it uses no CPU between messages.
//
// Messages, sent by the extension of one profile:
//   {"h":"example.com"}  a window of this profile has focus and its active tab shows this site
//   {"h":null}           ... and its active tab is not a web page (new tab, settings)
//   {"away":1}           focus left this profile (another app, another profile, or incognito)
// Rows in dwell.db: web(browser, host, time). From `time` on, the browser's window in front showed
// `host`, or no site when NULL. All profiles of one browser share one timeline: the profile that
// gains focus writes its state, and an "away" becomes a NULL row only while the newest row of the
// browser is still this helper's own, so a profile losing focus never overwrites the profile that
// just took it, whichever message lands first. A closing connection counts as "away".
// The viewer splits the tracker's browser sessions at these rows; the tracker still decides when
// the browser is in front and when you are idle.
//
// Sites the user chose not to track (HKCU\Software\Dwell\Untracked, one value per host) are
// written as no site: their time stays the browser's and their name never reaches dwell.db.
//
// The extension's popup asks questions on a connection of its own, one message and one answer:
//   {"do":"sum","h":"example.com"}            time on the site today and this week, and its settings
//   {"do":"untrack" | "track","h":"..."}      stop or start tracking it, then the same summary
//   {"do":"limit","h":"...","m":30}           its daily limit in minutes (0: none), then the summary
//   {"do":"forget","h":"..."}                 past rows of the site lose its name, then the summary
//   {"do":"open"}                             bring the viewer to the front, or start it

#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include "sqlite3.h"
#include "dwell.h"

static const int HOSTLEN = 254; // DNS names are at most 253 characters
static const int MSGMAX = 1024; // our messages are tiny; anything larger is skipped
static const int PEND = 64; // rows kept while the db is busy

struct row {
	char host[HOSTLEN]; // empty = no site
	bool away;
	long long t;
};

static wchar_t dbpath[MAX_PATH];
static wchar_t logpath[MAX_PATH];
static char browser[MAX_PATH] = "unknown";
static row pend[PEND];
static int np;
static row last; // last state noted, to drop repeats
static bool have_last;
static long long mine; // rowid of this helper's newest row, 0 = none yet
static bool made; // table exists
static bool failing;

static void logln(const char *s)
{
	HANDLE h = CreateFileW(logpath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
		OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
	if (h == INVALID_HANDLE_VALUE) {
		return;
	}
	LARGE_INTEGER sz;
	if (GetFileSizeEx(h, &sz) && sz.QuadPart > 256 * 1024) { // a log that grows this big is not read
		CloseHandle(h);
		return;
	}
	char line[400];
	time_t now = time(NULL);
	tm t;
	localtime_s(&t, &now);
	int k = (int)strftime(line, sizeof(line), "%Y-%m-%d %H:%M:%S  ", &t);
	k += _snprintf_s(line + k, sizeof(line) - k, _TRUNCATE, "%s (%s)\r\n", s, browser);
	DWORD wr;
	WriteFile(h, line, k, &wr, 0);
	CloseHandle(h);
}

// The browser that started us. Chrome starts hosts through cmd.exe, so walk up past it.
static void find_browser(void)
{
	HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (s == INVALID_HANDLE_VALUE) {
		return;
	}
	DWORD pid = GetCurrentProcessId();
	for (int depth = 0; depth < 4; depth++) {
		PROCESSENTRY32W e;
		e.dwSize = sizeof(e);
		DWORD parent = 0;
		for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e)) {
			if (e.th32ProcessID == pid) {
				parent = e.th32ParentProcessID;
				break;
			}
		}
		bool found = false;
		e.dwSize = sizeof(e);
		for (BOOL ok = parent ? Process32FirstW(s, &e) : FALSE; ok; ok = Process32NextW(s, &e)) {
			if (e.th32ProcessID == parent) {
				found = true;
				break;
			}
		}
		if (!found) {
			break;
		}
		pid = parent;
		if (_wcsicmp(e.szExeFile, L"cmd.exe") != 0 && _wcsicmp(e.szExeFile, L"conhost.exe") != 0) {
			WideCharToMultiByte(CP_UTF8, 0, e.szExeFile, -1, browser, sizeof(browser), 0, 0);
			break;
		}
	}
	CloseHandle(s);
}

// Write the pending rows in one transaction. The db is opened per write so nothing stays resident.
static bool write_pending(void)
{
	sqlite3 *db;
	if (sqlite3_open16(dbpath, &db) != SQLITE_OK) {
		sqlite3_close(db);
		return false;
	}
	sqlite3_busy_timeout(db, 2000);
	bool ok = true;
	if (!made) {
		ok = sqlite3_exec(db,
				 "CREATE TABLE IF NOT EXISTS web(browser TEXT NOT NULL, host TEXT, time INTEGER NOT NULL);"
				 "CREATE INDEX IF NOT EXISTS web_time ON web(time)",
				 0, 0, 0) == SQLITE_OK;
		made = ok;
	}
	sqlite3_stmt *put = 0, *away = 0;
	ok = ok && sqlite3_exec(db, "BEGIN IMMEDIATE", 0, 0, 0) == SQLITE_OK;
	ok = ok && sqlite3_prepare_v2(db, "INSERT INTO web VALUES(?1,?2,?3)", -1, &put, 0) == SQLITE_OK;
	// NULL row only while the browser's newest row is ours (rowid order: the scan stops at the first match)
	ok = ok && sqlite3_prepare_v2(db,
			 "INSERT INTO web SELECT ?1, NULL, ?2 WHERE "
			 "(SELECT rowid FROM web WHERE browser = ?1 ORDER BY rowid DESC LIMIT 1) = ?3",
			 -1, &away, 0) == SQLITE_OK;
	long long m = mine;
	for (int i = 0; ok && i < np; i++) {
		if (pend[i].away) {
			if (m == 0) {
				continue; // nothing of ours to end
			}
			sqlite3_bind_text(away, 1, browser, -1, SQLITE_STATIC);
			sqlite3_bind_int64(away, 2, pend[i].t);
			sqlite3_bind_int64(away, 3, m);
			ok = sqlite3_step(away) == SQLITE_DONE;
			if (ok && sqlite3_changes(db) > 0) {
				m = sqlite3_last_insert_rowid(db);
			}
			sqlite3_reset(away);
		} else {
			sqlite3_bind_text(put, 1, browser, -1, SQLITE_STATIC);
			if (pend[i].host[0]) {
				sqlite3_bind_text(put, 2, pend[i].host, -1, SQLITE_STATIC);
			} else {
				sqlite3_bind_null(put, 2);
			}
			sqlite3_bind_int64(put, 3, pend[i].t);
			ok = sqlite3_step(put) == SQLITE_DONE;
			m = sqlite3_last_insert_rowid(db);
			sqlite3_reset(put);
		}
	}
	sqlite3_finalize(put);
	sqlite3_finalize(away);
	ok = ok && sqlite3_exec(db, "COMMIT", 0, 0, 0) == SQLITE_OK;
	if (!ok && !failing) {
		char msg[300];
		_snprintf_s(msg, sizeof(msg), _TRUNCATE, "write failed: %s", sqlite3_errmsg(db));
		logln(msg);
	}
	sqlite3_close(db); // rolls back a failed transaction
	if (ok) {
		mine = m;
		if (failing) {
			logln("writing works again");
		}
	}
	failing = !ok;
	return ok;
}

// Record a new state. Repeats of the same state are dropped.
static void note(const char *host, bool away)
{
	if (have_last && last.away == away && strcmp(host, last.host) == 0) {
		return;
	}
	if (away && have_last && !last.host[0]) { // already no site: nothing to end
		return;
	}
	have_last = true;
	last.away = away;
	strcpy_s(last.host, HOSTLEN, host);
	if (np == PEND) { // the db has been busy for a long time: keep the newest rows
		memmove(pend, pend + 1, sizeof(row) * (PEND - 1));
		np--;
	}
	pend[np] = last;
	pend[np].t = time(NULL);
	np++;
	if (write_pending()) {
		np = 0;
	}
}

// A host as the extension sends it: URL.hostname, always ASCII (punycode). False for anything else.
static bool host_ok(const char *p, int n)
{
	if (n <= 0 || n >= HOSTLEN) {
		return false;
	}
	for (int i = 0; i < n; i++) {
		char c = p[i];
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':' || c == '[' || c == ']')) {
			return false;
		}
	}
	return true;
}

static bool untracked(const char *host)
{
	wchar_t nm[HOSTLEN];
	MultiByteToWideChar(CP_UTF8, 0, host, -1, nm, HOSTLEN);
	return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dwell\\Untracked", nm, RRF_RT_REG_DWORD, NULL, NULL, NULL)
		== ERROR_SUCCESS;
}

// Fill host and away from one message. The extension sends URL.hostname, which is always ASCII
// (punycode), so anything else is treated as no site. False: not a message we understand.
static bool parse(const char *m, char *host, bool *away)
{
	host[0] = 0;
	*away = strstr(m, "\"away\"") != NULL;
	if (*away) {
		return true;
	}
	const char *p = strstr(m, "\"h\":");
	if (!p) {
		return false;
	}
	p += 4;
	while (*p == ' ') {
		p++;
	}
	if (strncmp(p, "null", 4) == 0) {
		return true;
	}
	if (*p != '"') {
		return false;
	}
	p++;
	const char *e = strchr(p, '"');
	if (e && host_ok(p, (int)(e - p))) {
		memcpy(host, p, e - p);
		host[e - p] = 0;
	}
	if (host[0] && untracked(host)) {
		host[0] = 0; // time here stays the browser's, with no site name
	}
	return true;
}

// ---- the popup's questions ----

static void reply(const char *json)
{
	HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
	UINT32 n = (UINT32)strlen(json);
	DWORD w;
	WriteFile(out, &n, 4, &w, 0);
	WriteFile(out, json, n, &w, 0);
}

// Where the value of "name" starts in a flat JSON message, spaces skipped; NULL if it is not there.
static const char *field(const char *m, const char *name)
{
	char pat[16];
	_snprintf_s(pat, sizeof(pat), _TRUNCATE, "\"%s\"", name);
	const char *p = strstr(m, pat);
	if (!p) {
		return NULL;
	}
	p += strlen(pat);
	while (*p == ' ') {
		p++;
	}
	if (*p != ':') {
		return NULL;
	}
	p++;
	while (*p == ' ') {
		p++;
	}
	return p;
}

// The string value of "name", if it is a host.
static bool field_host(const char *m, const char *name, char *out)
{
	const char *p = field(m, name);
	if (!p || *p != '"') {
		return false;
	}
	p++;
	const char *e = strchr(p, '"');
	if (!e || !host_ok(p, (int)(e - p))) {
		return false;
	}
	memcpy(out, p, e - p);
	out[e - p] = 0;
	return true;
}

static bool field_is(const char *m, const char *name, const char *v)
{
	const char *p = field(m, name);
	size_t n = strlen(v);
	return p && *p == '"' && strncmp(p + 1, v, n) == 0 && p[1 + n] == '"';
}

static long long q_lo, q_day, q_now, q_mid[8]; // this week's Monday, today, now; the week's midnights
static char q_key[HOSTLEN + 1], q_bkey[48]; // "/host", and this browser's key
static double q_site[7], q_btoday; // the site on each day of the week; the browser today, sites included

static void sum_row(const char *exe, long long st, long long en)
{
	if (st < q_lo) {
		st = q_lo;
	}
	if (en > q_now) {
		en = q_now;
	}
	if (en <= st) {
		return;
	}
	char key[48];
	bool dx;
	app_key(exe, key, &dx);
	bool mine = strcmp(key, q_bkey) == 0 || (row_browser && strcmp(row_browser, q_bkey) == 0);
	if (mine) {
		long long a = st > q_day ? st : q_day;
		if (en > a) {
			q_btoday += (double)(en - a);
		}
	}
	if (strcmp(exe, q_key) != 0) {
		return;
	}
	for (int d = 0; d < 7; d++) { // cut at midnight
		long long a = st > q_mid[d] ? st : q_mid[d], b = en < q_mid[d + 1] ? en : q_mid[d + 1];
		if (b > a) {
			q_site[d] += (double)(b - a);
		}
	}
}

static sqlite3 *open_rw(void)
{
	sqlite3 *db;
	if (sqlite3_open16(dbpath, &db) != SQLITE_OK) {
		sqlite3_close(db);
		return NULL;
	}
	sqlite3_busy_timeout(db, 2000);
	return db;
}

// Time on `host` this week, and what the popup needs beside it.
static void summary(const char *host)
{
	time_t now = time(NULL);
	tm t;
	localtime_s(&t, &now);
	int wd = (t.tm_wday + 6) % 7; // Monday 0
	for (int d = 0; d < 8; d++) {
		tm m = t;
		m.tm_mday += d - wd;
		m.tm_hour = m.tm_min = m.tm_sec = 0;
		m.tm_isdst = -1;
		q_mid[d] = mktime(&m);
	}
	q_lo = q_mid[0];
	q_day = q_mid[wd];
	q_now = now;
	_snprintf_s(q_key, sizeof(q_key), _TRUNCATE, "/%s", host);
	bool dx;
	app_key(browser, q_bkey, &dx);
	memset(q_site, 0, sizeof(q_site));
	q_btoday = 0;

	load_prefs();
	nph = 0; // hidden in the viewer or not, the popup shows the site's time
	int visits = 0;
	sqlite3 *db = open_rw();
	if (db) {
		web_load(db, q_lo, q_now);
		sqlite3_stmt *q;
		if (sqlite3_prepare_v2(db, "SELECT exe, start_time, end_time FROM sessions WHERE end_time > ?1 AND start_time < ?2",
				-1, &q, 0) == SQLITE_OK) {
			sqlite3_bind_int64(q, 1, q_lo);
			sqlite3_bind_int64(q, 2, q_now);
			while (sqlite3_step(q) == SQLITE_ROW) {
				const char *exe = (const char *)sqlite3_column_text(q, 0);
				if (exe) {
					split(exe, sqlite3_column_int64(q, 1), sqlite3_column_int64(q, 2), sum_row);
				}
			}
			sqlite3_finalize(q);
		}
		web_free();
		if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM web WHERE host = ?1", -1, &q, 0) == SQLITE_OK) {
			sqlite3_bind_text(q, 1, host, -1, SQLITE_STATIC);
			if (sqlite3_step(q) == SQLITE_ROW) {
				visits = sqlite3_column_int(q, 0);
			}
			sqlite3_finalize(q);
		}
		sqlite3_close(db);
	}

	char lk[HOSTLEN + 1];
	_snprintf_s(lk, sizeof(lk), _TRUNCATE, "/%s", host);
	int li = pref_at(pl, npl, lk);
	DWORD dusk = 0, sz = sizeof(dusk);
	RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Dusk", RRF_RT_REG_DWORD, NULL, &dusk, &sz);
	wchar_t bw[32];
	char bn[96];
	app_name(browser, q_bkey, (int)strlen(browser), dx, bw);
	WideCharToMultiByte(CP_UTF8, 0, bw, -1, bn, sizeof(bn), 0, 0);
	for (char *c = bn; *c; c++) {
		if (*c == '"' || *c == '\\' || (unsigned char)*c < 32) {
			*c = ' ';
		}
	}
	char js[1024];
	_snprintf_s(js, sizeof(js), _TRUNCATE,
		"{\"ok\":1,\"h\":\"%s\",\"tracked\":%d,\"week\":[%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f],\"wd\":%d,"
		"\"btoday\":%.0f,\"bname\":\"%s\",\"limit\":%lu,\"dusk\":%lu,\"visits\":%d}",
		host, untracked(host) ? 0 : 1, q_site[0], q_site[1], q_site[2], q_site[3], q_site[4], q_site[5], q_site[6], wd,
		q_btoday, bn, li >= 0 ? (unsigned long)pl[li].v : 0ul, (unsigned long)dusk, visits);
	reply(js);
}

static void question(const char *m)
{
	if (field_is(m, "do", "open")) { // bring the viewer to the front, or start it (dwell.h)
		reply(open_viewer() ? "{\"ok\":1}" : "{\"ok\":0,\"err\":\"noviewer\"}");
		return;
	}
	char host[HOSTLEN];
	if (!field_host(m, "h", host)) {
		reply("{\"ok\":0,\"err\":\"nohost\"}");
		return;
	}
	if (field_is(m, "do", "untrack") || field_is(m, "do", "track")) {
		wchar_t nm[HOSTLEN];
		MultiByteToWideChar(CP_UTF8, 0, host, -1, nm, HOSTLEN);
		if (field_is(m, "do", "untrack")) {
			DWORD one = 1;
			RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Dwell\\Untracked", nm, REG_DWORD, &one, sizeof(one));
		} else {
			RegDeleteKeyValueW(HKEY_CURRENT_USER, L"Software\\Dwell\\Untracked", nm);
		}
	} else if (field_is(m, "do", "limit")) {
		const char *p = field(m, "m");
		long v = p ? strtol(p, NULL, 10) : 0;
		char key[HOSTLEN + 1];
		_snprintf_s(key, sizeof(key), _TRUNCATE, "/%s", host);
		if (v >= 0 && v <= 24 * 60) {
			save_pref(L"Limits", key, (DWORD)v, v == 0); // the tracker reads it within a minute
		}
	} else if (field_is(m, "do", "forget")) {
		sqlite3 *db = open_rw();
		sqlite3_stmt *q;
		if (db && sqlite3_prepare_v2(db, "UPDATE web SET host = NULL WHERE host = ?1", -1, &q, 0) == SQLITE_OK) {
			sqlite3_bind_text(q, 1, host, -1, SQLITE_STATIC);
			if (sqlite3_step(q) != SQLITE_DONE) {
				logln("forgetting a site failed");
			}
			sqlite3_finalize(q);
		}
		sqlite3_close(db);
	}
	summary(host);
}

static bool read_n(HANDLE h, void *p, DWORD n)
{
	char *c = (char *)p;
	while (n) {
		DWORD r;
		if (!ReadFile(h, c, n, &r, 0) || r == 0) {
			return false;
		}
		c += r;
		n -= r;
	}
	return true;
}

int main(void)
{
	if (!dwell_path(dbpath, L"dwell.db") || !dwell_path(logpath, L"web.log")) {
		return 1;
	}
	find_browser();

	// Native messaging: a 4-byte length in native byte order, then that many bytes of UTF-8 JSON.
	HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	char msg[MSGMAX + 1];
	char host[HOSTLEN];
	bool away;
	for (;;) {
		UINT32 len;
		if (!read_n(in, &len, 4)) {
			break;
		}
		if (len > MSGMAX) {
			char skip[256];
			while (len > 0) {
				DWORD k = len < sizeof(skip) ? len : sizeof(skip);
				if (!read_n(in, skip, k)) {
					goto done;
				}
				len -= k;
			}
			continue;
		}
		if (!read_n(in, msg, len)) {
			break;
		}
		msg[len] = 0;
		if (field(msg, "do")) { // the popup, on a connection of its own
			question(msg);
		} else if (parse(msg, host, &away)) {
			note(host, away);
		}
	}
done:
	// The connection closed (browser, profile or extension gone): end our site if it is still the newest.
	if (have_last) {
		note("", true);
	}
	if (np > 0) {
		char m[80];
		_snprintf_s(m, sizeof(m), _TRUNCATE, "exiting: %d rows could not be saved", np);
		logln(m);
	}
	return 0;
}
