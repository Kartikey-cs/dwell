// Dwell viewer (Windows). Opens the tracker's sessions db read-only and draws five views with
// Direct2D/DirectWrite, in the "G · Weekly review" (brown, editorial) design:
//   Today          day total, minutes per hour, apps of the day, the day session by session
//   Weekly review  week total, gained/lost slope chart, what each day was made of, year heatmap
//   Apps           where the week went, every app with each day, hours and change
//   Year           year total, large heatmap, month by month, apps of the year
//   Range          any span of days: its total, day by day (or week or month), apps, time of day
// Every view has the same frame: tabs, previous / date or range picker / next, the dusk toggle, a hero line,
// then sections. The whole page is scaled to fit the window, so there is no scrolling.
//
// Colour: each of the eight apps with the most time overall keeps its own colour everywhere
// (a validated categorical palette, one step per theme); everything else is "Other". The heatmaps
// are sequential. Dusk is a darker brown theme, not a black one; switching reveals it in a circle
// that grows from the toggle. The db is read on start, when the view or date changes and when the
// window is activated.
//
// Contents, in file order (search for "// ---- name"):
//   themes             the light and dusk colours, app colours, fonts
//   state              what is open, picked and hovered; hit areas
//   dates              day, week, month and year boundaries
//   data               reading dwell.db: sessions, site rows, ranking apps, the year's days
//   side panel data    the rows and stretches the side panels are worked out from
//   loading            each view's figures, read when the view, date or range changes
//   drawing helpers    text, durations, shapes, hit areas and tooltips shared by every view
//   frame              tabs, date button, dusk toggle, hero line, legends, heatmap, app list
//   views              Today, Weekly review, Apps, Year, Range
//   side panel         the wide window's side panel
//   calendar           the date and range picker, and tooltips
//   page               the whole page in layers, the paint itself, the window caption
//   sounds             click and theme-switch sounds, and switching them off
//   actions            what clicks and keys do: theme, view, date or range, calendar
//   export             saving the period on screen as CSV
//   right-click menu   an app's menu: kind, daily limit; starting at sign-in (dwell.h), sounds
//   limit clocks       the clock beside a limited app
//   list popovers      "Other", "more apps" and the Daily limits list
//   share card         a card of the day or the week to post or send, copied or saved as an image
//   input              mouse and keys, the window procedure, then WinMain

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d2d1.h>
#include <wincodec.h>
#include <dwrite.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include <wchar.h>
#include <limits.h>
#include <stdlib.h>
#include "sqlite3.h"
#include "dwell.h"
#include <mmsystem.h>
#include "sounds.h"

// ---- themes ----

struct theme {
	unsigned bg, panel, ink, mute, acc, line, line2, dim;
	unsigned heat[5]; // sequential, none to most
	unsigned app[8]; // categorical, validated (dataviz validate_palette.js) against bg in its mode
	unsigned other;
	unsigned cap; // title bar
};

static const theme TH[2] = {
	// light: the G board
	{ 0xFDFBD4, 0xF6EDBE, 0x38240D, 0x713600, 0xC05800, 0xD9CF8A, 0xE4DCA0, 0x8C6A3F,
		{ 0xF1EAB0, 0xF2CB95, 0xE59A55, 0x994500, 0x38240D },
		{ 0x9A3936, 0x3A6AA7, 0x628835, 0x824B85, 0xC0571E, 0x04938E, 0xAC8205, 0xC46B90 }, 0xB0A27A, 0x38240D },
	// dusk: the same browns a few steps darker (background L 0.40, not black); more time is brighter
	{ 0x564230, 0x624C37, 0xFBF3D0, 0xE0CEA6, 0xF0A35E, 0x806A4C, 0x6C573E, 0xB8A27F,
		{ 0x66503A, 0x8F673B, 0xC07A3A, 0xE8A96A, 0xFBE7B5 },
		{ 0xDE7770, 0x6C9EDD, 0x82AA57, 0xBB80BE, 0xDD7F53, 0x2BB1AA, 0xC3972A, 0xD17E9F }, 0x94806A, 0x3A2A1A },
};

static int thm; // the theme being drawn (during the reveal, not always `dusk`)
static unsigned BG, PANEL, INK, MUTE, ACC, LINE, LINE2, DIM, HK[5], AK[8], AOTH;
static const unsigned TXD = 0x38240D; // text on light fills
static const unsigned TXL = 0xFDFBD4; // text on dark fills

static void use_theme(int i)
{
	thm = i;
	const theme *t = &TH[i];
	BG = t->bg;
	PANEL = t->panel;
	INK = t->ink;
	MUTE = t->mute;
	ACC = t->acc;
	LINE = t->line;
	LINE2 = t->line2;
	DIM = t->dim;
	memcpy(HK, t->heat, sizeof(HK));
	memcpy(AK, t->app, sizeof(AK));
	AOTH = t->other;
}

// Heatmap steps in hours per day. The first step is one minute, so a day with a little screen time
// never looks like a day with none. TODO: the other steps are a guess, tune them
static const double HEAT_H[4] = { 1.0 / 60, 2, 4, 6 };

static const float PAGE_W = 1280; // design units; the page is scaled to fit the window
static const float PAGE_H = 990;
static const float X0 = 100;
static const float CW = 1080;
static const float RX2 = X0 + 560; // right column of the two-column sections
// A wide window (at least WIDE_AT : 1) gets a wider page: the same content, at much the same size,
// and a side panel to its right. Narrower windows get the page as it always was.
static const float WIDE_W = 1830;
static const float WIDE_AT = 1.6f;
static const float PX = 1252; // side panel
static const float PWD = 514;

enum { F_HUGE, F_NUM, F_H2, F_LEAD, F_BODY, F_BODYB, F_S, F_SB, F_XS, F_CARD, F_N };
enum { V_TODAY, V_WEEK, V_APPS, V_YEAR, V_RANGE, NV };
enum { NB = 9, OTHER = 8 }; // colour buckets: eight apps and Other

struct fdef {
	const wchar_t *fam;
	DWRITE_FONT_WEIGHT wt;
	DWRITE_FONT_STRETCH st;
	float sz;
};

// TODO: the design uses Big Shoulders Display and Familjen Grotesk; these ship with Windows instead
static const fdef fdefs[F_N] = {
	{ L"Bahnschrift", DWRITE_FONT_WEIGHT_EXTRA_BOLD, DWRITE_FONT_STRETCH_CONDENSED, 150 },
	{ L"Bahnschrift", DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STRETCH_CONDENSED, 38 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_NORMAL, 22 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 20 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_NORMAL, 15 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STRETCH_NORMAL, 14 },
	{ L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13 },
	{ L"Bahnschrift", DWRITE_FONT_WEIGHT_EXTRA_BOLD, DWRITE_FONT_STRETCH_CONDENSED, 104 }, // the share card's total
};

static const wchar_t *CATN[4] = { L"Work", L"Browsing", L"Media", L"Chat" };
static const wchar_t *MON[12] = { L"January", L"February", L"March", L"April", L"May", L"June", L"July",
	L"August", L"September", L"October", L"November", L"December" };
static const wchar_t *DAYN[7] = { L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun" };
static const wchar_t *DAYL[7] = { L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday",
	L"Sunday" };
static const wchar_t *TABS[NV] = { L"Today", L"Weekly review", L"Apps", L"Year", L"Range" };

// ---- state ----

struct app {
	char key[48];
	wchar_t name[32];
	int cat;
	int slot; // colour slot 0..7, or -1 for Other
	double h[2]; // week: seconds last week (same days), this week
	double d[7]; // week: seconds on each day of this week
	double v; // day or year: seconds in the period
};

static app apps[256];
static int na;
static int ord[256]; // apps with time in the period, most first
static int nord;
static int top[6];
static int nt;
static int gain = -1;
static int lose = -1;
static double tot; // seconds in the shown period
static double ptot;
static bool phave; // the week before has time recorded, whether or not it falls before the cut

// the eight apps with the most time overall, one colour each
static char slotkey[8][48];
static wchar_t slotname[8][32];
static int nslot;

// week
static time_t wb[8]; // day starts of the shown week, wb[7] is the end
static time_t pb[8]; // the week before
static int wk_day, wk_mon, wk_end_day, wk_end_mon;
static int nd; // days of the shown week that have started
static time_t pcut; // where the week before stops: this week's today, the same time of day a week back
static double day[7];
static double dayb[7][NB]; // seconds per day per colour bucket

// year (heatmap of the weekly review, and the year view)
static time_t yb[367];
static int ydays;
static int ywd0; // weekday of Jan 1, Monday = 0
static int ymon[12];
static int yyr; // tm_year
static int ytoday; // day index of today: outlined; later days are still to come
static double yd[366];
static time_t mb[13];
static double mo[12][NB];
static int yactive, ybusy, ystreak;

// day
struct seg {
	long long st, en;
	int a;
};

static time_t hb[25];
static double hr[24][NB];
static seg segs[4096];
static int nseg;
static long long dfirst, dlast, dlong;
static int dlong_app;
static int dcount;
static int dwday, dmday, dmon, dyear;

// the chosen date (tm fields); every view shows the day, week or year around it
static int sel_y, sel_m, sel_d;
static int view = V_WEEK;
static int doff, off, yoff; // days, weeks, years back from now: derived from the chosen date

// custom range: whole days, first and last included
static time_t rg_a, rg_b;
static const int RMAX = 3660; // ten years of days at most
static int rn; // days in the range
static time_t rdb[RMAX + 1]; // day starts, rdb[rn] is the end
static double rday[RMAX];
static int runit; // one bar per day (0), week (1) or month (2)
static int nbin;
static time_t bins[400]; // bar starts, bins[nbin] is the end
static double binb[400][NB];
static double bint[400];
static double rhr[24][NB]; // seconds in each hour of the day, summed over the range
static int ractive, rbusy;
static time_t first_day; // the day of the first recorded session, 0 when none

// calendar popover: two months side by side, the right one is cal_y/cal_m
static bool cal_on;
static int cal_mode; // 0 picks a date, 1 picks a range
static time_t cal_pick; // range mode: the first day, once clicked
static int cal_y, cal_m;
static int cal_my[2], cal_mm[2]; // year and month of each grid
static int cal_nd[2]; // days in each grid's month
static time_t cal_db[2][32]; // day starts of each grid's month
static double cal_sec[2][31];
static float cal_x; // left edge, set by the header under the date button
static const float CALW = 798;

// What is on top: the page, the calendar, a list popover, the right-click menu. Only the top
// layer's controls and tips answer the pointer.
enum { LY_PAGE, LY_CAL, LY_POP, LY_MENU, LY_SHARE };
static int layer; // the layer being drawn
static bool pop_on, menu_on;
static bool share_on; // the share card is open, over everything
enum { POP_OTHER, POP_MORE, POP_SITES, POP_LIMITS }; // what the popover lists
static int pop_kind, pop_from, pop_off;
static float pop_bx; // the clock button's left edge, where the Limits list opens
static void pie(float cx, float cy, float r, double f, unsigned col);
static float limit_badge(float x, float y, int a);

// dusk and its reveal
static int dusk;
static bool anim;
static int anim_from;
static ULONGLONG anim_t0;
static const float ANIM_MS = 650;
static float anim_p; // eased progress 0..1
static float tog_x, tog_y; // toggle centre in design units

static HWND hw;
static ID2D1Factory *d2;
static IDWriteFactory *dw;
static ID2D1HwndRenderTarget *hrt; // the window's
static ID2D1RenderTarget *rt; // what is being drawn on: the window, or an image of the share card
static ID2D1SolidColorBrush *br;
static ID2D1Layer *lay;
static ID2D1Layer *rlay; // the reveal circle: charts push `lay` inside it, and a layer cannot be pushed twice
static ID2D1StrokeStyle *ss;
static IDWriteTextFormat *fm[F_N];
static float scale = 1;
static float ox, oy; // page origin in the window, pixels
static bool wide;
static float pagew = PAGE_W;
static ID2D1StrokeStyle *sdash;

struct hit {
	float x, y, w, h;
	int layer;
	int id; // 0 previous, 1 next, 2 dusk toggle, 3 date button, 4 export, 5 open the export's folder,
		// 6 limits button, 7 close a popover, 8 share, 10 + view a tab, 30/31 calendar month back/forward,
		// 33/34 calendar date or range mode, 35/36 share the day or the week, 37 copy the card, 38 save it,
		// 39 close it, 100 + 40 * grid + day a calendar day,
		// 200 + i a calendar shortcut, 299 the "Other" apps, MORE_HIT + k the apps from rank k on,
		// MORE_HIT + 50 + k the sites from rank k on, MENU_HIT + i a menu item, MENU_HIT + 50 + j
		// a submenu item, LIM_HIT + i a limit in the Limits list,
		// APP_HIT + app index an app or site (right-click; a click in a list or the Apps table)
};

static const int OTHER_HIT = 299, MORE_HIT = 300, MENU_HIT = 600, LIM_HIT = 700, APP_HIT = 1000;
static hit hits[400];
static int nh;
static int hov = -1;

struct tip {
	float x, y, w, h;
	int layer;
	wchar_t s[128];
};

static tip tips[1200];
static int ntip;
static int tipi = -1;
static float mvx, mvy; // mouse in design units

// ---- dates ----

static time_t midnight(int yr, int mon, int d)
{
	tm t = {};
	t.tm_year = yr;
	t.tm_mon = mon;
	t.tm_mday = d;
	t.tm_isdst = -1;
	return mktime(&t);
}

static double ov(time_t a, time_t b, long long st, long long en)
{
	long long lo = st > a ? st : a;
	long long hi = en < b ? en : b;
	if (hi <= lo) {
		return 0;
	}
	return (double)(hi - lo);
}

static tm now_tm(void)
{
	time_t now = time(NULL);
	tm t;
	localtime_s(&t, &now);
	return t;
}

static tm tm_of(time_t x)
{
	tm t;
	localtime_s(&t, &x);
	return t;
}

static time_t today_mid(void)
{
	tm t = now_tm();
	return midnight(t.tm_year, t.tm_mon, t.tm_mday);
}

// Midnight k days after the day of x (k may be negative).
static time_t add_days(time_t x, int k);

// The clock time it is now, on the day that starts at `mid`, kept within that day.
static time_t same_time_on(time_t mid)
{
	tm d = tm_of(mid), n = now_tm();
	d.tm_hour = n.tm_hour;
	d.tm_min = n.tm_min;
	d.tm_sec = n.tm_sec;
	d.tm_isdst = -1;
	time_t t = mktime(&d), e = add_days(mid, 1);
	return t < mid ? mid : t > e ? e : t;
}

static time_t add_days(time_t x, int k)
{
	tm t = tm_of(x);
	return midnight(t.tm_year, t.tm_mon, t.tm_mday + k);
}

// Whole days from a to b, both midnights; DST days are 23 or 25 hours, so round.
static int days_between(time_t a, time_t b)
{
	return (int)((b - a + 43200) / 86400);
}

// ---- data ----

static int app_index(const char *exe)
{
	char key[48];
	bool dotexe;
	int n = app_key(exe, key, &dotexe);
	for (int i = 0; i < na; i++) {
		if (strcmp(apps[i].key, key) == 0) {
			return i;
		}
	}
	if (na == 256) {
		return -1;
	}
	int a = na++;
	strcpy_s(apps[a].key, 48, key);
	app_name(exe, key, n, dotexe, apps[a].name);
	apps[a].cat = kind_of(key);
	apps[a].slot = -1;
	for (int i = 0; i < nslot; i++) {
		if (strcmp(slotkey[i], key) == 0) {
			apps[a].slot = i;
			break;
		}
	}
	return a;
}

static sqlite3 *open_db(void)
{
	wchar_t wp[MAX_PATH];
	if (!dwell_path(wp, L"dwell.db")) {
		return NULL;
	}
	char path[MAX_PATH * 3];
	WideCharToMultiByte(CP_UTF8, 0, wp, -1, path, sizeof(path), 0, 0);
	sqlite3 *db;
	if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, 0) != SQLITE_OK) {
		sqlite3_close(db);
		return NULL;
	}
	sqlite3_busy_timeout(db, 2000);
	return db;
}

// Call fn for every session overlapping [lo, hi), browser sessions already cut into sites.
static void each_row(long long lo, long long hi, row_fn fn)
{
	sqlite3 *db = open_db();
	if (!db) {
		return;
	}
	web_load(db, lo, hi);
	sqlite3_stmt *q;
	if (sqlite3_prepare_v2(db, "SELECT exe, start_time, end_time FROM sessions WHERE end_time > ?1 AND start_time < ?2",
			-1, &q, 0) != SQLITE_OK) {
		web_free();
		sqlite3_close(db);
		return;
	}
	sqlite3_bind_int64(q, 1, lo);
	sqlite3_bind_int64(q, 2, hi);
	while (sqlite3_step(q) == SQLITE_ROW) {
		const char *exe = (const char *)sqlite3_column_text(q, 0);
		if (exe) {
			split(exe, sqlite3_column_int64(q, 1), sqlite3_column_int64(q, 2), fn);
		}
	}
	sqlite3_finalize(q);
	web_free();
	sqlite3_close(db);
}

// Start of the first recorded session, or 0 when there is none.
static long long first_start(void)
{
	sqlite3 *db = open_db();
	if (!db) {
		return 0;
	}
	long long v = 0;
	sqlite3_stmt *q;
	if (sqlite3_prepare_v2(db, "SELECT MIN(start_time) FROM sessions", -1, &q, 0) == SQLITE_OK) {
		if (sqlite3_step(q) == SQLITE_ROW && sqlite3_column_type(q, 0) != SQLITE_NULL) {
			v = sqlite3_column_int64(q, 0);
		}
		sqlite3_finalize(q);
	}
	sqlite3_close(db);
	return v;
}

// Colour slots follow the app, not its rank in the period on screen: the eight apps with the
// most time overall get one each, so an app keeps its colour on every view and every date.
struct rk {
	char key[48];
	wchar_t name[32];
	double s;
	long long first; // start of its first session
};

static rk rks[512];
static int nrk;

static void rank_row(const char *exe, long long st, long long en)
{
	char key[48];
	bool dotexe;
	int n = app_key(exe, key, &dotexe);
	int i = 0;
	while (i < nrk && strcmp(rks[i].key, key) != 0) {
		i++;
	}
	if (i == nrk) {
		if (nrk == 512) {
			return;
		}
		nrk++;
		strcpy_s(rks[i].key, 48, key);
		app_name(exe, key, n, dotexe, rks[i].name);
		rks[i].s = 0;
		rks[i].first = st;
	}
	rks[i].s += (double)(en - st);
	if (st < rks[i].first) {
		rks[i].first = st;
	}
}

static void rank_apps(void)
{
	nrk = 0;
	int hidden = nph; // hidden apps keep their slot, so hiding one never repaints the others
	nph = 0;
	each_row(LLONG_MIN, LLONG_MAX, rank_row);
	nph = hidden;
	bool used[512] = {};
	nslot = 0;
	while (nslot < 8) {
		int b = -1;
		for (int i = 0; i < nrk; i++) {
			if (!used[i] && rks[i].s > 0 && (b < 0 || rks[i].s > rks[b].s)) {
				b = i;
			}
		}
		if (b < 0) {
			break;
		}
		used[b] = true;
		strcpy_s(slotkey[nslot], 48, rks[b].key);
		wcscpy_s(slotname[nslot], 32, rks[b].name);
		nslot++;
	}
}

static int bucket(int a)
{
	return apps[a].slot >= 0 ? apps[a].slot : OTHER;
}

static unsigned bcol(int b)
{
	return b < 8 ? AK[b] : AOTH;
}

static const wchar_t *bname(int b)
{
	return b < 8 ? slotname[b] : L"Other";
}

static void reset(void)
{
	memset(apps, 0, sizeof(apps));
	na = 0;
	nord = 0;
	nt = 0;
	gain = -1;
	lose = -1;
	tot = 0;
	ptot = 0;
	phave = false;
}

// Sort apps with k1 or k2 above zero into ord, by k1 then k2, largest first.
static void order(const double *k1, const double *k2)
{
	nord = 0;
	for (int i = 0; i < na; i++) {
		if (k1[i] <= 0 && (!k2 || k2[i] <= 0)) {
			continue;
		}
		int j = nord++;
		while (j > 0) {
			int p = ord[j - 1];
			if (k1[p] > k1[i] || (k1[p] == k1[i] && (!k2 || k2[p] >= k2[i]))) {
				break;
			}
			ord[j] = p;
			j--;
		}
		ord[j] = i;
	}
}

static void set_year(int yr)
{
	yyr = yr;
	ydays = (int)((midnight(yr + 1, 0, 1) - midnight(yr, 0, 1) + 43200) / 86400);
	for (int i = 0; i <= ydays; i++) {
		yb[i] = midnight(yr, 0, 1 + i);
	}
	ywd0 = (tm_of(yb[0]).tm_wday + 6) % 7;
	for (int m = 0; m < 12; m++) {
		mb[m] = midnight(yr, m, 1);
		ymon[m] = (int)((mb[m] - yb[0] + 43200) / 86400);
	}
	mb[12] = yb[ydays];
	time_t today = today_mid();
	if (today < yb[0]) {
		ytoday = -1;
	} else if (today >= yb[ydays]) {
		ytoday = ydays; // past year: nothing to come
	} else {
		ytoday = (int)((today - yb[0] + 43200) / 86400);
	}
	memset(yd, 0, sizeof(yd));
	memset(mo, 0, sizeof(mo));
}

static void add_year(long long st, long long en)
{
	if (en <= yb[0] || st >= yb[ydays]) {
		return;
	}
	int i = (int)((st - yb[0]) / 86400);
	if (i > ydays - 1) {
		i = ydays - 1;
	}
	if (i > 0) {
		i--; // slack for 23/25 hour days
	}
	if (i < 0) {
		i = 0; // started last year: the overlap below counts only this year's part
	}
	for (; i < ydays && yb[i] < en; i++) {
		yd[i] += ov(yb[i], yb[i + 1], st, en);
	}
}

// ---- side panel data ----
// Worked out when a view loads, like the rest of the page, so drawing a frame costs the same.

// Rows kept for a panel: (app, start, end), clipped to what the panel looks at, then sorted.
static seg *rws;
static int nrw, caprw;
static bool keep_rows;

static void rw_add(int a, long long st, long long en)
{
	if (en <= st) {
		return;
	}
	if (nrw == caprw) {
		int c = caprw ? caprw * 2 : 4096;
		seg *p = (seg *)realloc(rws, c * sizeof(seg));
		if (!p) {
			return;
		}
		rws = p;
		caprw = c;
	}
	rws[nrw].st = st;
	rws[nrw].en = en;
	rws[nrw].a = a;
	nrw++;
}

static void rw_free(void)
{
	free(rws);
	rws = NULL;
	nrw = caprw = 0;
}

static int seg_cmp(const void *x, const void *y)
{
	long long a = ((const seg *)x)->st, b = ((const seg *)y)->st;
	return a < b ? -1 : a > b;
}

static const int FOCUS_S = 25 * 60; // a stretch this long in one app is focus
static const int JOIN_S = 60; // back-to-back rows of one app closer than this are one stretch

typedef void (*stretch_fn)(const seg *s, void *u);

// Stretches inside [lo, hi) of rows sorted by start: rows of one app back to back (gaps under a
// minute) run together. Calls fn for each, returns how many. *from, when given, is where to start
// and is moved past rows that end before lo, so walking days in order stays linear.
static int stretches(const seg *r, int n, long long lo, long long hi, int *from, stretch_fn fn, void *u)
{
	int i = from ? *from : 0;
	while (i < n && r[i].en <= lo) {
		i++;
	}
	if (from) {
		*from = i;
	}
	int k = 0;
	seg c = { 0, 0, -1 };
	for (; i < n && r[i].st < hi; i++) {
		long long a = r[i].st > lo ? r[i].st : lo, b = r[i].en < hi ? r[i].en : hi;
		if (b <= a) {
			continue;
		}
		if (c.a == r[i].a && a - c.en < JOIN_S) {
			if (b > c.en) {
				c.en = b;
			}
			continue;
		}
		if (c.a >= 0) {
			k++;
			if (fn) {
				fn(&c, u);
			}
		}
		c.st = a;
		c.en = b;
		c.a = r[i].a;
	}
	if (c.a >= 0) {
		k++;
		if (fn) {
			fn(&c, u);
		}
	}
	return k;
}

static void add_focus(const seg *s, void *u)
{
	if (s->en - s->st >= FOCUS_S) {
		*(double *)u += (double)(s->en - s->st);
	}
}

// today: pace against the same weekday, focus, sites, limits
static double pace_t[25], pace_u[25]; // seconds so far at each hour: the day shown, a usual such day
static int pace_n; // earlier same weekdays with screen time, out of the 8 looked at
static time_t pace_hb[8][25];
static double pace_h[8][24];
static seg deep[64]; // focus stretches of the day
static int ndeep;
static double deep_s;
static int dswitch; // switches between apps (and sites) that day
static double site_s; // time on sites that day
static char dbrow[4][48]; // browsers the day's sites came from
static int ndbrow;
static double lim_use[32]; // seconds toward each limit on the day shown
static double lim_today[32]; // and today, for the clocks beside app names

// week: kinds, focus and switches; [0] the week before, [1] the week shown
static double kw[2][NK];
static double wfoc[2][7];
static int wsw[2][7];

// apps: the one picked in the table, over the eight weeks up to the week shown
static char drill_key[48];
static int drill = -1; // its index in apps, -1 for none
static time_t dwb[9]; // week starts, dwb[8] the end of the week shown
static double dr_hist[24], dr_week[8], dr_tot, dr_med;
static int dr_days;
static bool dr_browser; // a browser: the panel lists its sites instead of what came before
static int dr_list[5], ndr_list; // apps it usually comes after, or its sites, most first
static double dr_lv[5];
static long long dr_first;

// year: weekday by hour, records
static double rhy[7][24]; // seconds in each hour of each weekday, summed over the year
static int rhy_n[7]; // how many of each weekday the year has had so far
static seg rec_long; // longest stretch
static int rec_sw, rec_apps; // most switches, most apps in a day
static time_t rec_sw_day, rec_apps_day;
static int rec_early, rec_late; // earliest first activity, latest last, in seconds after midnight
static time_t rec_early_day, rec_late_day;
static double rec_wd, rec_we; // average active weekday and weekend day
static int rec_nwd, rec_nwe;

// range: against the same number of days before it
static double kr[2][NK];
static double rprev;
static int rtop[8], nrtop;

static void week_row(const char *exe, long long st, long long en)
{
	if (en > pb[0] && st < wb[7]) {
		int a = app_index(exe);
		if (a >= 0) {
			int b = bucket(a);
			if (ov(pb[0], pb[7], st, en) > 0) {
				phave = true;
			}
			for (int i = 0; i < 7; i++) {
				double s1 = ov(wb[i], wb[i + 1], st, en);
				double s0 = ov(pb[i], i == nd - 1 ? pcut : pb[i + 1], st, en);
				if (i >= nd) {
					s0 = 0; // current week: compare only the days that have happened
				}
				apps[a].h[1] += s1;
				apps[a].h[0] += s0;
				apps[a].d[i] += s1;
				day[i] += s1;
				dayb[i][b] += s1;
				ptot += s0;
			}
			if (keep_rows) {
				rw_add(a, st > pb[0] ? st : pb[0], en < wb[7] ? en : wb[7]);
			}
		}
	}
	add_year(st, en);
}

// ---- loading ----
// Each view's figures, its side panel's and the limits', read when the view, date or range changes.

// The week `off` weeks back, and the heatmap year that goes with it.
static void load_week(void)
{
	reset();
	memset(day, 0, sizeof(day));
	memset(dayb, 0, sizeof(dayb));

	tm t = now_tm();
	int wd = (t.tm_wday + 6) % 7;
	int d0 = t.tm_mday - wd - 7 * off;
	for (int i = 0; i <= 7; i++) {
		wb[i] = midnight(t.tm_year, t.tm_mon, d0 + i);
		pb[i] = midnight(t.tm_year, t.tm_mon, d0 - 7 + i);
	}
	nd = off == 0 ? wd + 1 : 7;
	// the current week: today so far against the same day last week up to the same time, not all of it
	pcut = off == 0 ? same_time_on(pb[nd - 1]) : pb[7];
	tm w = tm_of(wb[0]);
	wk_day = w.tm_mday;
	wk_mon = w.tm_mon;
	w = tm_of(wb[6]);
	wk_end_day = w.tm_mday;
	wk_end_mon = w.tm_mon;
	// the year of the week's last day shown (today for the current week): the week of 28 Dec 2026
	// viewed on 1 Jan 2027 shows 2027, where today's data is, not an empty 2026
	set_year(tm_of(wb[nd - 1]).tm_year);

	time_t lo = pb[0] < yb[0] ? pb[0] : yb[0];
	time_t hi = wb[7] > yb[ydays] ? wb[7] : yb[ydays];
	each_row(lo, hi, week_row);
	if (first_day > pb[0]) { // Dwell began partway through the week before: not a week to compare with
		phave = false;
		ptot = 0;
		for (int i = 0; i < na; i++) {
			apps[i].h[0] = 0;
		}
	}

	for (int i = 0; i < 7; i++) {
		tot += day[i];
	}

	// top 6 apps by combined hours, biggest gainer and loser
	for (int i = 0; i < na; i++) {
		double v = apps[i].h[0] + apps[i].h[1];
		if (v <= 0) {
			continue;
		}
		int j;
		if (nt < 6) {
			j = nt;
			nt++;
		} else if (v > apps[top[5]].h[0] + apps[top[5]].h[1]) {
			j = 5;
		} else {
			continue;
		}
		while (j > 0 && apps[top[j - 1]].h[0] + apps[top[j - 1]].h[1] < v) {
			top[j] = top[j - 1];
			j--;
		}
		top[j] = i;
	}
	for (int i = 0; i < na; i++) {
		double dl = apps[i].h[1] - apps[i].h[0];
		if (gain < 0 || dl > apps[gain].h[1] - apps[gain].h[0]) {
			gain = i;
		}
		if (lose < 0 || dl < apps[lose].h[1] - apps[lose].h[0]) {
			lose = i;
		}
	}

	static double k1[256], k2[256];
	for (int i = 0; i < na; i++) {
		k1[i] = apps[i].h[1];
		k2[i] = apps[i].h[0];
	}
	order(k1, k2);
}

// Kinds, and focus and switches each day, this week and the week before.
static void week_panel(void)
{
	memset(kw, 0, sizeof(kw));
	memset(wfoc, 0, sizeof(wfoc));
	memset(wsw, 0, sizeof(wsw));
	for (int i = 0; i < na; i++) {
		kw[0][apps[i].cat] += apps[i].h[0];
		kw[1][apps[i].cat] += apps[i].h[1];
	}
	qsort(rws, nrw, sizeof(seg), seg_cmp);
	int from = 0;
	for (int w = 0; w < 2; w++) { // the week before ends where the week shown starts
		const time_t *b = w ? wb : pb;
		for (int i = 0; i < 7 && (w == 0 || i < nd); i++) {
			double f = 0;
			int k = stretches(rws, nrw, b[i], w == 0 && i == nd - 1 ? pcut : b[i + 1], &from, add_focus, &f);
			wfoc[w][i] = f;
			wsw[w][i] = k > 0 ? k - 1 : 0;
		}
	}
	if (!phave) { // nothing to set against this week (see load_week)
		memset(wfoc[0], 0, sizeof(wfoc[0]));
		memset(wsw[0], 0, sizeof(wsw[0]));
	}
}

static void day_row(const char *exe, long long st, long long en)
{
	long long lo = st > hb[0] ? st : hb[0];
	long long hi = en < hb[24] ? en : hb[24];
	if (hi <= lo) {
		return;
	}
	int a = app_index(exe);
	if (a < 0) {
		return;
	}
	int b = bucket(a);
	apps[a].v += (double)(hi - lo);
	for (int h = 0; h < 24; h++) {
		hr[h][b] += ov(hb[h], hb[h + 1], lo, hi);
	}
	if (row_browser) {
		site_s += (double)(hi - lo);
		int k = 0;
		while (k < ndbrow && strcmp(dbrow[k], row_browser) != 0) {
			k++;
		}
		if (k == ndbrow && k < 4) {
			strcpy_s(dbrow[ndbrow++], 48, row_browser);
		}
	}
	if (nseg < 4096) {
		segs[nseg].st = lo;
		segs[nseg].en = hi;
		segs[nseg].a = a;
		nseg++;
	}
	if (dcount == 0 || lo < dfirst) {
		dfirst = lo;
	}
	if (dcount == 0 || hi > dlast) {
		dlast = hi;
	}
	if (hi - lo > dlong) {
		dlong = hi - lo;
		dlong_app = a;
	}
	dcount++;
}

// The day `doff` days back.
static void load_day(void)
{
	reset();
	memset(hr, 0, sizeof(hr));
	nseg = 0;
	dcount = 0;
	dlong = 0;
	dlong_app = -1;
	site_s = 0;
	ndbrow = 0;

	tm t = now_tm();
	int dd = t.tm_mday - doff;
	for (int h = 0; h < 24; h++) {
		tm x = {};
		x.tm_year = t.tm_year;
		x.tm_mon = t.tm_mon;
		x.tm_mday = dd;
		x.tm_hour = h;
		x.tm_isdst = -1;
		hb[h] = mktime(&x);
	}
	hb[24] = midnight(t.tm_year, t.tm_mon, dd + 1);
	tm w = tm_of(hb[0]);
	dwday = (w.tm_wday + 6) % 7;
	dmday = w.tm_mday;
	dmon = w.tm_mon;
	dyear = w.tm_year;

	each_row(hb[0], hb[24], day_row);

	static double k1[256];
	for (int i = 0; i < na; i++) {
		k1[i] = apps[i].v;
		tot += apps[i].v;
	}
	order(k1, NULL);
}

static void add_deep(const seg *s, void *)
{
	if (s->en - s->st >= FOCUS_S) {
		deep_s += (double)(s->en - s->st);
		if (ndeep < 64) {
			deep[ndeep++] = *s;
		}
	}
}

static void pace_row(const char *, long long st, long long en)
{
	for (int k = 0; k < 8; k++) {
		if (en <= pace_hb[k][0] || st >= pace_hb[k][24]) {
			continue;
		}
		for (int h = 0; h < 24; h++) {
			pace_h[k][h] += ov(pace_hb[k][h], pace_hb[k][h + 1], st, en);
		}
	}
}

// Focus stretches and switches of the day shown, and its pace: time so far at each hour against
// the average of the same weekday in the eight weeks before (those with screen time).
static void today_panel(void)
{
	qsort(segs, nseg, sizeof(seg), seg_cmp);
	ndeep = 0;
	deep_s = 0;
	int k = stretches(segs, nseg, hb[0], hb[24], NULL, add_deep, NULL);
	dswitch = k > 0 ? k - 1 : 0;

	tm d = tm_of(hb[0]);
	for (int w = 0; w < 8; w++) {
		for (int h = 0; h < 24; h++) {
			tm x = {};
			x.tm_year = d.tm_year;
			x.tm_mon = d.tm_mon;
			x.tm_mday = d.tm_mday - 7 * (w + 1);
			x.tm_hour = h;
			x.tm_isdst = -1;
			pace_hb[w][h] = mktime(&x);
		}
		pace_hb[w][24] = midnight(d.tm_year, d.tm_mon, d.tm_mday - 7 * (w + 1) + 1);
	}
	memset(pace_h, 0, sizeof(pace_h));
	each_row(pace_hb[7][0], pace_hb[0][24], pace_row);
	double s[24] = {};
	pace_n = 0;
	for (int w = 0; w < 8; w++) {
		double t = 0;
		for (int h = 0; h < 24; h++) {
			t += pace_h[w][h];
		}
		if (t >= 60) {
			pace_n++;
			for (int h = 0; h < 24; h++) {
				s[h] += pace_h[w][h];
			}
		}
	}
	pace_t[0] = pace_u[0] = 0;
	for (int h = 0; h < 24; h++) {
		double v = 0;
		for (int b = 0; b < NB; b++) {
			v += hr[h][b];
		}
		pace_t[h + 1] = pace_t[h] + v;
		pace_u[h + 1] = pace_u[h] + (pace_n ? s[h] / pace_n : 0);
	}
}

static void year_row(const char *exe, long long st, long long en)
{
	double s = ov(yb[0], yb[ydays], st, en);
	if (s <= 0) {
		return;
	}
	int a = app_index(exe);
	if (a < 0) {
		return;
	}
	apps[a].v += s;
	int b = bucket(a);
	for (int m = 0; m < 12; m++) {
		mo[m][b] += ov(mb[m], mb[m + 1], st, en);
	}
	add_year(st, en);
	if (keep_rows) {
		long long lo = st > yb[0] ? st : yb[0], hi = en < yb[ydays] ? en : yb[ydays];
		rw_add(a, lo, hi);
		for (long long t = lo; t < hi;) { // weekday and hour, a piece at a time
			tm x = tm_of((time_t)t);
			long long nx = t + 3600 - (x.tm_min * 60 + x.tm_sec);
			if (nx > hi) {
				nx = hi;
			}
			rhy[(x.tm_wday + 6) % 7][x.tm_hour] += (double)(nx - t);
			t = nx;
		}
	}
}

static void keep_long(const seg *s, void *)
{
	if (s->en - s->st > rec_long.en - rec_long.st) {
		rec_long = *s;
	}
}

// The year at its extremes, day by day over the rows the year view kept.
static void year_panel(void)
{
	qsort(rws, nrw, sizeof(seg), seg_cmp);
	memset(rhy_n, 0, sizeof(rhy_n));
	rec_long.st = rec_long.en = 0;
	rec_long.a = -1;
	rec_sw = rec_apps = 0;
	rec_early = rec_late = -1;
	rec_wd = rec_we = 0;
	rec_nwd = rec_nwe = 0;
	static int stamp[256];
	for (int i = 0; i < 256; i++) {
		stamp[i] = -1;
	}
	int last = ytoday < ydays ? ytoday + 1 : ydays;
	int from = 0;
	for (int d = 0; d < last; d++) {
		int wd = (ywd0 + d) % 7;
		rhy_n[wd]++;
		int k = stretches(rws, nrw, yb[d], yb[d + 1], &from, keep_long, NULL);
		if (k - 1 > rec_sw) {
			rec_sw = k - 1;
			rec_sw_day = yb[d];
		}
		int nap = 0;
		long long f = 0, l = 0;
		for (int i = from; i < nrw && rws[i].st < yb[d + 1]; i++) {
			long long a = rws[i].st > yb[d] ? rws[i].st : yb[d];
			long long b = rws[i].en < yb[d + 1] ? rws[i].en : yb[d + 1];
			if (b <= a) {
				continue;
			}
			if (stamp[rws[i].a] != d) {
				stamp[rws[i].a] = d;
				nap++;
			}
			if (!f || a < f) {
				f = a;
			}
			if (b > l) {
				l = b;
			}
		}
		if (nap > rec_apps) {
			rec_apps = nap;
			rec_apps_day = yb[d];
		}
		if (yd[d] < 60) {
			continue;
		}
		int e = (int)(f - yb[d]), z = (int)(l - yb[d]);
		if (rec_early < 0 || e < rec_early) {
			rec_early = e;
			rec_early_day = yb[d];
		}
		if (z > rec_late) {
			rec_late = z;
			rec_late_day = yb[d];
		}
		if (wd < 5) {
			rec_wd += yd[d];
			rec_nwd++;
		} else {
			rec_we += yd[d];
			rec_nwe++;
		}
	}
	if (rec_nwd) {
		rec_wd /= rec_nwd;
	}
	if (rec_nwe) {
		rec_we /= rec_nwe;
	}
}

// The year `yoff` years back.
static void load_year(void)
{
	reset();
	memset(rhy, 0, sizeof(rhy));
	set_year(now_tm().tm_year - yoff);
	each_row(yb[0], yb[ydays], year_row);

	yactive = 0;
	ybusy = 0;
	ystreak = 0;
	int run = 0;
	int last = ytoday < ydays ? ytoday + 1 : ydays;
	for (int i = 0; i < ydays; i++) {
		tot += yd[i];
		if (yd[i] > yd[ybusy]) {
			ybusy = i;
		}
		if (i >= last) {
			continue;
		}
		if (yd[i] >= 60) { // a minute makes a day count as active
			yactive++;
			run++;
			if (run > ystreak) {
				ystreak = run;
			}
		} else {
			run = 0;
		}
	}

	static double k1[256];
	for (int i = 0; i < na; i++) {
		k1[i] = apps[i].v;
	}
	order(k1, NULL);
}

// The i with bd[i] <= t < bd[i + 1], for t inside [bd[0], bd[n]).
static int find_bin(const time_t *bd, int n, long long t)
{
	int lo = 0, hi = n - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (bd[mid] <= t) {
			lo = mid;
		} else {
			hi = mid - 1;
		}
	}
	return lo;
}

static void range_row(const char *exe, long long st, long long en)
{
	long long lo = st > rdb[0] ? st : rdb[0];
	long long hi = en < rdb[rn] ? en : rdb[rn];
	if (hi <= lo) {
		return;
	}
	int a = app_index(exe);
	if (a < 0) {
		return;
	}
	int b = bucket(a);
	apps[a].v += (double)(hi - lo);
	for (int i = find_bin(rdb, rn, lo); i < rn && rdb[i] < hi; i++) {
		rday[i] += ov(rdb[i], rdb[i + 1], lo, hi);
	}
	for (int j = find_bin(bins, nbin, lo); j < nbin && bins[j] < hi; j++) {
		binb[j][b] += ov(bins[j], bins[j + 1], lo, hi);
	}
	for (long long t = lo; t < hi;) { // hour of the day, a piece at a time
		tm x = tm_of((time_t)t);
		long long nx = t + 3600 - (x.tm_min * 60 + x.tm_sec);
		if (nx > hi) {
			nx = hi;
		}
		rhr[x.tm_hour][b] += (double)(nx - t);
		t = nx;
	}
}

// The range rg_a..rg_b. Up to three months get a bar per day, up to two years a bar per week
// (weeks start on Monday), longer ranges a bar per month.
static void load_range(void)
{
	reset();
	memset(rday, 0, sizeof(rday));
	memset(binb, 0, sizeof(binb));
	memset(bint, 0, sizeof(bint));
	memset(rhr, 0, sizeof(rhr));
	rn = days_between(rg_a, rg_b) + 1;
	for (int i = 0; i <= rn; i++) {
		rdb[i] = add_days(rg_a, i);
	}
	runit = rn <= 92 ? 0 : rn <= 730 ? 1 : 2;
	nbin = 0;
	bins[0] = rdb[0];
	while (bins[nbin] < rdb[rn] && nbin < 399) {
		tm t = tm_of(bins[nbin]);
		time_t nx = runit == 0 ? midnight(t.tm_year, t.tm_mon, t.tm_mday + 1)
			: runit == 1       ? midnight(t.tm_year, t.tm_mon, t.tm_mday + 7 - (t.tm_wday + 6) % 7)
							   : midnight(t.tm_year, t.tm_mon + 1, 1);
		if (nx > rdb[rn]) {
			nx = rdb[rn];
		}
		bins[++nbin] = nx;
	}

	each_row(rdb[0], rdb[rn], range_row);

	ractive = 0;
	rbusy = 0;
	for (int i = 0; i < rn; i++) {
		tot += rday[i];
		if (rday[i] >= 60) {
			ractive++;
		}
		if (rday[i] > rday[rbusy]) {
			rbusy = i;
		}
	}
	for (int j = 0; j < nbin; j++) {
		for (int b = 0; b < NB; b++) {
			bint[j] += binb[j][b];
		}
	}
	static double k1[256];
	for (int i = 0; i < na; i++) {
		k1[i] = apps[i].v;
	}
	order(k1, NULL);
}

static void drill_row(const char *exe, long long st, long long en)
{
	long long lo = st > dwb[0] ? st : dwb[0], hi = en < dwb[8] ? en : dwb[8];
	if (hi <= lo) {
		return;
	}
	int a = app_index(exe);
	if (a < 0) {
		return;
	}
	rw_add(a, lo, hi);
	if (row_browser && strcmp(row_browser, drill_key) == 0) {
		apps[a].v += (double)(hi - lo); // a site of the picked browser
	}
}

struct dctx {
	seg prev;
	int cnt[256];
	double *len;
	int nlen, cap;
};

// Each stretch of the picked app: its length, and the app just before it when you switched
// straight from that one.
static void drill_stretch(const seg *s, void *u)
{
	dctx *c = (dctx *)u;
	if (s->a == drill) {
		if (c->nlen == c->cap) {
			int k = c->cap ? c->cap * 2 : 256;
			double *p = (double *)realloc(c->len, k * sizeof(double));
			if (p) {
				c->len = p;
				c->cap = k;
			}
		}
		if (c->nlen < c->cap) {
			c->len[c->nlen++] = (double)(s->en - s->st);
		}
		if (c->prev.a >= 0 && c->prev.a != drill && s->st - c->prev.en < JOIN_S) {
			c->cnt[c->prev.a]++;
		}
	}
	c->prev = *s;
}

static int dbl_cmp(const void *x, const void *y)
{
	double a = *(const double *)x, b = *(const double *)y;
	return a < b ? -1 : a > b;
}

// The app picked in the Apps table (the week's top app until one is picked), over the eight weeks
// that end with the week shown: when in the day, week by week, its typical stretch, and the apps
// you usually come to it from, or for a browser its sites.
static void load_drill(void)
{
	drill = -1;
	memset(dr_hist, 0, sizeof(dr_hist));
	memset(dr_week, 0, sizeof(dr_week));
	dr_tot = dr_med = 0;
	dr_days = 0;
	ndr_list = 0;
	dr_first = 0;
	bool have = false;
	for (int j = 0; j < nord && drill_key[0]; j++) {
		have = have || strcmp(apps[ord[j]].key, drill_key) == 0;
	}
	if (!have) {
		if (nord == 0) {
			drill_key[0] = 0;
			return;
		}
		strcpy_s(drill_key, 48, apps[ord[0]].key);
	}
	for (int k = 0; k < 8; k++) {
		dwb[k] = add_days(wb[0], -7 * (7 - k));
	}
	dwb[8] = wb[7];
	for (int i = 0; i < na; i++) {
		apps[i].v = 0;
	}
	each_row(dwb[0], dwb[8], drill_row);
	for (int i = 0; i < na; i++) {
		if (strcmp(apps[i].key, drill_key) == 0) {
			drill = i;
		}
	}
	if (drill < 0) {
		rw_free();
		return;
	}
	qsort(rws, nrw, sizeof(seg), seg_cmp);
	static bool used[7 * 8];
	memset(used, 0, sizeof(used));
	for (int i = 0; i < nrw; i++) {
		const seg *r = &rws[i];
		if (r->a != drill) {
			continue;
		}
		dr_tot += (double)(r->en - r->st);
		for (int k = 0; k < 8; k++) {
			dr_week[k] += ov(dwb[k], dwb[k + 1], r->st, r->en);
		}
		for (long long t = r->st; t < r->en;) {
			tm x = tm_of((time_t)t);
			long long nx = t + 3600 - (x.tm_min * 60 + x.tm_sec);
			if (nx > r->en) {
				nx = r->en;
			}
			dr_hist[x.tm_hour] += (double)(nx - t);
			int di = days_between(dwb[0], midnight(x.tm_year, x.tm_mon, x.tm_mday));
			if (di >= 0 && di < 56) {
				used[di] = true;
			}
			t = nx;
		}
	}
	for (int i = 0; i < 56; i++) {
		dr_days += used[i];
	}
	if (dr_days > 0) {
		for (int h = 0; h < 24; h++) {
			dr_hist[h] /= dr_days;
		}
	}
	dctx *c = (dctx *)calloc(1, sizeof(dctx));
	if (c) {
		c->prev.a = -1;
		stretches(rws, nrw, dwb[0], dwb[8], NULL, drill_stretch, c);
		if (c->nlen > 0) {
			qsort(c->len, c->nlen, sizeof(double), dbl_cmp);
			dr_med = c->len[c->nlen / 2];
		}
		bool sites = false;
		for (int i = 0; i < na; i++) {
			sites = sites || (apps[i].key[0] == '/' && apps[i].v > 0);
		}
		dr_browser = drill_key[0] != '/' && (sites || builtin_kind(drill_key) == K_BROWSING);
		for (int n = 0; n < 5; n++) { // the top five, by count or by time on the site
			int b = -1;
			double bv = 0;
			for (int i = 0; i < na; i++) {
				double v = dr_browser ? (apps[i].key[0] == '/' ? apps[i].v : 0) : c->cnt[i];
				bool in = false;
				for (int k = 0; k < ndr_list; k++) {
					in = in || dr_list[k] == i;
				}
				if (!in && v > bv) {
					b = i;
					bv = v;
				}
			}
			if (b < 0) {
				break;
			}
			dr_list[ndr_list] = b;
			dr_lv[ndr_list++] = bv;
		}
		free(c->len);
		free(c);
	}
	for (int i = 0; i < nrk; i++) {
		if (strcmp(rks[i].key, drill_key) == 0) {
			dr_first = rks[i].first;
		}
	}
	rw_free();
}

static long long lu_lo, lu_hi;
static double *lu_out;

static void limit_row(const char *exe, long long st, long long en)
{
	long long lo = st > lu_lo ? st : lu_lo, hi = en < lu_hi ? en : lu_hi;
	if (hi <= lo) {
		return;
	}
	char key[48];
	bool dx;
	app_key(exe, key, &dx);
	int kind = kind_of(key);
	for (int i = 0; i < npl; i++) {
		if (limit_counts(pl[i].key, key, row_browser, kind)) {
			lu_out[i] += (double)(hi - lo);
		}
	}
}

// Seconds in [lo, hi) toward each limit, counted as the tracker counts them.
static void limit_usage(long long lo, long long hi, double *out)
{
	memset(out, 0, 32 * sizeof(double));
	if (npl == 0) {
		return;
	}
	lu_lo = lo;
	lu_hi = hi;
	lu_out = out;
	each_row(lo, hi, limit_row);
}

static time_t pv0; // first day of the period before the range
static time_t pv1; // where it stops: the range's start, or this time of day when the range ends today
static bool rhave; // the period before has time recorded, whether or not before the cut

static void prev_row(const char *exe, long long st, long long en)
{
	if (ov(pv0, rdb[0], st, en) > 0) {
		rhave = true;
	}
	double s = ov(pv0, pv1, st, en);
	if (s <= 0) {
		return;
	}
	int a = app_index(exe);
	if (a >= 0) {
		apps[a].h[0] += s;
	}
}

// The same number of days just before the range: each app's time then (in h[0]), by kind, and
// the eight apps to compare, longest in the range first.
static void load_prev(void)
{
	pv0 = add_days(rg_a, -rn);
	// today isn't over: compare it with the period before's last day up to the same time
	pv1 = rg_b == today_mid() ? same_time_on(add_days(rdb[0], -1)) : rdb[0];
	rhave = false;
	each_row(pv0, rdb[0], prev_row);
	if (first_day > pv0) { // Dwell began partway through the period before: nothing to compare with
		rhave = false;
		for (int i = 0; i < na; i++) {
			apps[i].h[0] = 0;
		}
	}
	rprev = 0;
	memset(kr, 0, sizeof(kr));
	for (int i = 0; i < na; i++) {
		rprev += apps[i].h[0];
		kr[0][apps[i].cat] += apps[i].h[0];
		kr[1][apps[i].cat] += apps[i].v;
	}
	nrtop = 0;
	for (int j = 0; j < nord && nrtop < 8; j++) {
		rtop[nrtop++] = ord[j];
	}
	while (nrtop < 8) { // then apps only used before, most first
		int b = -1;
		for (int i = 0; i < na; i++) {
			if (apps[i].v <= 0 && apps[i].h[0] > 0 && (b < 0 || apps[i].h[0] > apps[b].h[0])) {
				bool in = false;
				for (int k = 0; k < nrtop; k++) {
					in = in || rtop[k] == i;
				}
				if (!in) {
					b = i;
				}
			}
		}
		if (b < 0) {
			break;
		}
		rtop[nrtop++] = b;
	}
}

// Set the range, first day first, ending no later than today and at most RMAX days long.
static void set_range(time_t a, time_t b)
{
	time_t today = today_mid();
	if (a > b) {
		time_t t = a;
		a = b;
		b = t;
	}
	if (b > today) {
		b = today;
	}
	if (a > b) {
		a = b;
	}
	if (days_between(a, b) >= RMAX) {
		a = add_days(b, -(RMAX - 1));
	}
	rg_a = a;
	rg_b = b;
}

static void cal_row(const char *, long long st, long long en)
{
	for (int g = 0; g < 2; g++) {
		if (en <= cal_db[g][0] || st >= cal_db[g][cal_nd[g]]) {
			continue;
		}
		for (int d = 0; d < cal_nd[g]; d++) {
			cal_sec[g][d] += ov(cal_db[g][d], cal_db[g][d + 1], st, en);
		}
	}
}

// Screen time of each day of the two months shown in the calendar, to shade its days.
static void load_cal(void)
{
	tm l = tm_of(midnight(cal_y, cal_m - 1, 1));
	cal_my[0] = l.tm_year;
	cal_mm[0] = l.tm_mon;
	cal_my[1] = cal_y;
	cal_mm[1] = cal_m;
	for (int g = 0; g < 2; g++) {
		time_t first = midnight(cal_my[g], cal_mm[g], 1);
		cal_nd[g] = days_between(first, midnight(cal_my[g], cal_mm[g] + 1, 1));
		for (int d = 0; d <= cal_nd[g]; d++) {
			cal_db[g][d] = midnight(cal_my[g], cal_mm[g], 1 + d);
		}
	}
	memset(cal_sec, 0, sizeof(cal_sec));
	each_row(cal_db[0][0], cal_db[1][cal_nd[1]], cal_row);
}

static void pop_fill(void);

// Turn the chosen date into the day, week and year offsets the loaders use, then load the view.
static ULONGLONG loaded_at; // when reload last ran

static void reload(void)
{
	loaded_at = GetTickCount64();
	tm n = now_tm();
	time_t t0 = midnight(n.tm_year, n.tm_mon, n.tm_mday);
	time_t s0 = midnight(sel_y, sel_m, sel_d);
	doff = (int)((t0 - s0 + 43200) / 86400);
	time_t mon_t = midnight(n.tm_year, n.tm_mon, n.tm_mday - (n.tm_wday + 6) % 7);
	time_t mon_s = midnight(sel_y, sel_m, sel_d - (tm_of(s0).tm_wday + 6) % 7);
	off = (int)((mon_t - mon_s + 43200) / 86400) / 7;
	yoff = n.tm_year - sel_y;

	load_prefs();
	rank_apps();
	long long f = first_start();
	first_day = f > 0 ? add_days((time_t)f, 0) : 0;
	keep_rows = view == V_WEEK || view == V_YEAR;
	if (view == V_RANGE) {
		load_range();
		load_prev();
	} else if (view == V_TODAY) {
		load_day();
		today_panel();
		if (doff > 0) {
			limit_usage(hb[0], hb[24], lim_use);
		}
	} else if (view == V_YEAR) {
		load_year();
		year_panel();
	} else {
		load_week();
		if (view == V_WEEK) {
			week_panel();
		} else {
			load_drill();
		}
	}
	keep_rows = false;
	rw_free();
	limit_usage(t0, add_days(t0, 1), lim_today);
	if (doff == 0) {
		memcpy(lim_use, lim_today, sizeof(lim_use));
	}
	if (pop_on) {
		pop_fill(); // app indices change with every load
	}
	if (cal_on) {
		load_cal();
	}
}

static void set_sel(time_t x)
{
	time_t today = today_mid();
	if (x > today) {
		x = today;
	}
	tm t = tm_of(x);
	sel_y = t.tm_year;
	sel_m = t.tm_mon;
	sel_d = t.tm_mday;
}

// Move the chosen date a day, a week or a year, never past today.
static void shift(int dir)
{
	if (view == V_RANGE) { // the same number of days, before or after
		int n = days_between(rg_a, rg_b) + 1;
		time_t a = add_days(rg_a, dir * n), b = add_days(rg_b, dir * n);
		time_t today = today_mid();
		if (b > today) {
			b = today;
			a = add_days(b, -(n - 1));
		}
		set_range(a, b);
		return;
	}
	tm t = {};
	t.tm_year = sel_y;
	t.tm_mon = sel_m;
	t.tm_mday = sel_d;
	t.tm_isdst = -1;
	if (view == V_TODAY) {
		t.tm_mday += dir;
	} else if (view == V_YEAR) {
		t.tm_year += dir;
	} else {
		t.tm_mday += 7 * dir;
	}
	set_sel(mktime(&t));
}

static int cur_off(void)
{
	if (view == V_RANGE) {
		return rg_b < today_mid() ? 1 : 0;
	}
	return view == V_TODAY ? doff : view == V_YEAR ? yoff : off;
}

// ---- drawing helpers ----

// "7h 24m", "42m", or "<1m" for a few seconds (used, just briefly: not the same as 0m).
static void dur(wchar_t *o, double sec)
{
	int m = (int)((sec + 30) / 60);
	if (m == 0 && sec > 0) {
		wcscpy_s(o, 16, L"<1m");
	} else if (m >= 60) {
		swprintf(o, 16, L"%dh %02dm", m / 60, m % 60);
	} else {
		swprintf(o, 16, L"%dm", m);
	}
}

static void hm(wchar_t *o, long long ts)
{
	tm t = tm_of((time_t)ts);
	swprintf(o, 8, L"%02d:%02d", t.tm_hour, t.tm_min);
}

static float tw(int f, const wchar_t *s)
{
	IDWriteTextLayout *l;
	dw->CreateTextLayout(s, (UINT32)wcslen(s), fm[f], 4000, 200, &l);
	DWRITE_TEXT_METRICS m;
	l->GetMetrics(&m);
	l->Release();
	return m.widthIncludingTrailingWhitespace;
}

static const DWRITE_TEXT_ALIGNMENT L_ = DWRITE_TEXT_ALIGNMENT_LEADING;
static const DWRITE_TEXT_ALIGNMENT R_ = DWRITE_TEXT_ALIGNMENT_TRAILING;
static const DWRITE_TEXT_ALIGNMENT C_ = DWRITE_TEXT_ALIGNMENT_CENTER;

static void txt(int f, const wchar_t *s, float x, float y, float w, float h, DWRITE_TEXT_ALIGNMENT al, unsigned col)
{
	fm[f]->SetTextAlignment(al);
	br->SetColor(D2D1::ColorF(col));
	rt->DrawText(s, (UINT32)wcslen(s), fm[f], D2D1::RectF(x, y, x + w, y + h), br);
}

static void fill_a(float x, float y, float w, float h, float r, unsigned col, float a)
{
	if (w <= 0 || h <= 0) {
		return;
	}
	br->SetColor(D2D1::ColorF(col, a));
	if (r > 0) {
		rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r), br);
	} else {
		rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), br);
	}
}

static void fill(float x, float y, float w, float h, float r, unsigned col)
{
	fill_a(x, y, w, h, r, col, 1);
}

// Outlined rect, the stroke inside the box.
static void frame(float x, float y, float w, float h, float r, unsigned col, float sw)
{
	br->SetColor(D2D1::ColorF(col));
	rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + sw / 2, y + sw / 2, x + w - sw / 2, y + h - sw / 2), r, r),
		br, sw);
}

static void line(float x0, float y0, float x1, float y1, unsigned col, float w)
{
	br->SetColor(D2D1::ColorF(col));
	rt->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), br, w, ss);
}

static void dot(float x, float y, float r, unsigned col)
{
	br->SetColor(D2D1::ColorF(col));
	rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), r, r), br);
}

// Clip drawing to a rounded box until unclip.
static ID2D1Geometry *clip(float x, float y, float w, float h, float r)
{
	ID2D1RoundedRectangleGeometry *g;
	d2->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r), &g);
	rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), g), lay);
	return g;
}

static void unclip(ID2D1Geometry *g)
{
	rt->PopLayer();
	g->Release();
}

// Relative luminance, to pick light or dark text on a fill.
static double lum(unsigned c)
{
	double v[3] = { ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0 };
	for (int i = 0; i < 3; i++) {
		v[i] = v[i] <= 0.04045 ? v[i] / 12.92 : pow((v[i] + 0.055) / 1.055, 2.4);
	}
	return 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
}

static int heat_level(double sec)
{
	int v = 0;
	while (v < 4 && sec / 3600 >= HEAT_H[v]) {
		v++;
	}
	return v;
}

static void add_hit(float x, float y, float w, float h, int id)
{
	if (nh < 400) {
		hits[nh].x = x;
		hits[nh].y = y;
		hits[nh].w = w;
		hits[nh].h = h;
		hits[nh].layer = layer;
		hits[nh].id = id;
		nh++;
	}
}

static void add_tip(float x, float y, float w, float h, const wchar_t *s)
{
	if (ntip < 1200) {
		tip *t = &tips[ntip++];
		t->x = x;
		t->y = y;
		t->w = w;
		t->h = h;
		t->layer = layer;
		wcsncpy_s(t->s, 128, s, _TRUNCATE);
	}
}

static void to_page(int px, int py, float *vx, float *vy)
{
	*vx = (px - ox) / scale;
	*vy = (py - oy) / scale;
}

static int top_layer(void)
{
	return share_on ? LY_SHARE : menu_on ? LY_MENU : pop_on ? LY_POP : cal_on ? LY_CAL : LY_PAGE;
}

// The control under a window point, on the top layer; the calendar's own button also answers
// while it is open, to close it.
static int hit_at(int px, int py)
{
	float vx, vy;
	to_page(px, py, &vx, &vy);
	int top = top_layer();
	for (int i = nh - 1; i >= 0; i--) {
		hit *h = &hits[i];
		if (h->layer != top && !(top == LY_CAL && h->id == 3)) {
			continue;
		}
		if (vx >= h->x && vx < h->x + h->w && vy >= h->y && vy < h->y + h->h) {
			return h->id;
		}
	}
	return -1;
}

static int tip_at(float vx, float vy)
{
	for (int i = ntip - 1; i >= 0; i--) {
		tip *t = &tips[i];
		if (t->layer == top_layer() && vx >= t->x && vx < t->x + t->w && vy >= t->y && vy < t->y + t->h) {
			return i;
		}
	}
	return -1;
}

// "Fri 1 Jan"
static void day_label(wchar_t *o, time_t x)
{
	tm t = tm_of(x);
	swprintf(o, 24, L"%ls %d %.3ls", DAYN[(t.tm_wday + 6) % 7], t.tm_mday, MON[t.tm_mon]);
}

// Dwell began recording inside [a, b), so that span is only partly recorded.
static bool began_in(time_t a, time_t b)
{
	return first_day > a && first_day < b;
}

// ---- frame ----

static void draw_toggle(float x, float y, float kp)
{
	bool h = hov == 2;
	fill(x, y, 56, 30, 15, LINE2);
	frame(x, y, 56, 30, 15, h ? INK : LINE, 1);
	float cx = x + 15 + kp * 26, cy = y + 15;
	dot(cx, cy, 11, INK);
	if (kp < 0.5f) { // sun, its rays turning as the knob travels
		dot(cx, cy, 3.6f, BG);
		float a0 = kp * 3.14159f;
		for (int i = 0; i < 8; i++) {
			float a = a0 + i * 3.14159f / 4;
			line(cx + cosf(a) * 5.6f, cy + sinf(a) * 5.6f, cx + cosf(a) * 7.6f, cy + sinf(a) * 7.6f, BG, 1.4f);
		}
	} else { // moon: a disc with a bite out of it
		dot(cx, cy, 6.2f, BG);
		dot(cx + 3.2f, cy - 2.6f, 5.2f, INK);
	}
	tog_x = x + 28;
	tog_y = y + 15;
	add_hit(x, y - 3, 56, 36, 2);
}

// A small calendar glyph.
static void cal_glyph(float x, float y, unsigned col)
{
	frame(x, y + 2, 15, 13, 2.5f, col, 1.4f);
	fill(x, y + 2, 15, 4, 0, col);
	fill(x + 3.5f, y, 1.6f, 4, 0, col);
	fill(x + 10, y, 1.6f, 4, 0, col);
}

static void button(float x, float w, const wchar_t *s, bool dis, bool pressed, int id)
{
	if (pressed || (!dis && hov == id)) {
		fill(x, 28, w, 36, 8, pressed ? LINE2 : HK[0]);
	}
	frame(x, 28, w, 36, 8, dis ? LINE2 : pressed ? INK : LINE, 1);
	if (s) {
		txt(F_BODY, s, x, 28, w, 36, C_, dis ? DIM : INK);
	}
	if (!dis) {
		add_hit(x, 28, w, 36, id);
	}
}

// Tabs; previous, the date picker and next; the dusk toggle; the rule under them.
static void header(float kp)
{
	float x = X0;
	for (int i = 0; i < NV; i++) {
		bool on = i == view;
		int f = on ? F_BODYB : F_BODY;
		float w = tw(f, TABS[i]);
		txt(f, TABS[i], x, 34, w + 2, 20, L_, on || hov == 10 + i ? INK : MUTE);
		if (on) {
			fill(x, 56, w, 3, 0, ACC);
		} else {
			if (hov == 10 + i) {
				fill(x, 56, w, 3, 0, LINE); // the underline the tab would get: it can be chosen
			}
			add_hit(x - 8, 26, w + 16, 40, 10 + i);
		}
		x += w + 24;
	}
	float tabs_end = x - 24;

	draw_toggle(X0 + CW - 56, 31, kp);

	wchar_t pl[24], nl[24], dl[40];
	if (view == V_RANGE) {
		tm a = tm_of(rg_a), z = tm_of(rg_b);
		int n = days_between(rg_a, rg_b) + 1;
		if (n == 1) {
			wcscpy_s(pl, 24, L"Previous day");
			wcscpy_s(nl, 24, L"Next day");
			swprintf(dl, 40, L"%ls %d %.3ls %d", DAYN[(a.tm_wday + 6) % 7], a.tm_mday, MON[a.tm_mon], a.tm_year + 1900);
		} else {
			swprintf(pl, 24, L"Previous %d days", n);
			swprintf(nl, 24, L"Next %d days", n);
			if (a.tm_year == z.tm_year) {
				swprintf(dl, 40, L"%d %.3ls \x2013 %d %.3ls %d", a.tm_mday, MON[a.tm_mon], z.tm_mday, MON[z.tm_mon],
					z.tm_year + 1900);
			} else {
				swprintf(dl, 40, L"%d %.3ls %d \x2013 %d %.3ls %d", a.tm_mday, MON[a.tm_mon], a.tm_year + 1900, z.tm_mday,
					MON[z.tm_mon], z.tm_year + 1900);
			}
		}
	} else {
		const wchar_t *unit = view == V_TODAY ? L"day" : view == V_YEAR ? L"year" : L"week";
		swprintf(pl, 24, L"Previous %ls", unit);
		swprintf(nl, 24, L"Next %ls", unit);
		if (view == V_TODAY) {
			swprintf(dl, 40, L"%ls %d %.3ls %d", DAYN[dwday], dmday, MON[dmon], dyear + 1900);
		} else if (view == V_YEAR) {
			swprintf(dl, 40, L"%d", yyr + 1900);
		} else {
			swprintf(dl, 40, L"%d %.3ls \x2013 %d %.3ls", wk_day, MON[wk_mon], wk_end_day, MON[wk_end_mon]);
		}
	}
	float nw = tw(F_BODY, nl) + 28;
	float pw = tw(F_BODY, pl) + 28;
	float dwid = tw(F_BODY, dl) + 28 + 22 + 18; // glyph and chevron
	float nx = X0 + CW - 56 - 16 - nw;
	float dx = nx - 6 - dwid;
	float px = dx - 6 - pw;
	button(px, pw, pl, false, false, 0);
	// Export and Share drop their words when the buttons would reach the tabs (long range labels)
	const wchar_t *el = L"Export", *sl = L"Share";
	float lw0 = 40 + (npl > 0 ? 20 : 0);
	bool words = px - 6 - (tw(F_BODY, el) + 50) - 6 - (tw(F_BODY, sl) + 50) - 6 - lw0 >= tabs_end + 24;
	float ew = words ? tw(F_BODY, el) + 28 + 22 : 42;
	float ex = px - 6 - ew;
	button(ex, ew, NULL, false, false, 4);
	line(ex + 21, 37, ex + 21, 48, INK, 1.6f); // an arrow down into a tray
	line(ex + 17, 44, ex + 21, 48, INK, 1.6f);
	line(ex + 25, 44, ex + 21, 48, INK, 1.6f);
	line(ex + 14, 53, ex + 28, 53, INK, 1.6f);
	if (words) {
		txt(F_BODY, el, ex + 36, 28, ew - 36 - 12, 36, L_, INK);
	}
	add_tip(ex, 28, ew, 36, view == V_TODAY ? L"Save this day as a CSV file in Downloads"
			: view == V_YEAR                ? L"Save this year as a CSV file in Downloads"
			: view == V_RANGE               ? L"Save this range as a CSV file in Downloads"
											: L"Save this week as a CSV file in Downloads");
	// share: an arrow up out of an open box, the opposite of Export's arrow down into a tray
	float sw = words ? tw(F_BODY, sl) + 28 + 22 : 42;
	float sx = ex - 6 - sw;
	button(sx, sw, NULL, false, share_on, 8);
	line(sx + 21, 48, sx + 21, 36, INK, 1.6f);
	line(sx + 17, 40, sx + 21, 36, INK, 1.6f);
	line(sx + 25, 40, sx + 21, 36, INK, 1.6f);
	line(sx + 15, 46, sx + 15, 53, INK, 1.6f);
	line(sx + 15, 53, sx + 27, 53, INK, 1.6f);
	line(sx + 27, 53, sx + 27, 46, INK, 1.6f);
	if (words) {
		txt(F_BODY, sl, sx + 36, 28, sw - 36 - 12, 36, L_, INK);
	}
	add_tip(sx, 28, sw, 36, L"A card of the day or the week, to post or send");
	// the limits button: a clock, and how many limits are set
	wchar_t lc[8] = L"";
	if (npl > 0) {
		swprintf(lc, 8, L"%d", npl);
	}
	float lw = 40 + (lc[0] ? tw(F_BODY, lc) + 6 : 0);
	pop_bx = sx - 6 - lw;
	button(pop_bx, lw, NULL, false, pop_on && pop_kind == POP_LIMITS, 6);
	pie(pop_bx + 20, 46, 7.5f, 0, INK);
	line(pop_bx + 20, 46, pop_bx + 24, 48, INK, 1.3f);
	if (lc[0]) {
		txt(F_BODY, lc, pop_bx + 33, 28, 30, 36, L_, INK);
	}
	add_tip(pop_bx, 28, lw, 36, L"Daily limits");
	button(dx, dwid, NULL, false, cal_on, 3);
	cal_glyph(dx + 14, 38, INK);
	txt(F_BODY, dl, dx + 36, 28, dwid - 36 - 26, 36, L_, INK);
	float cx = dx + dwid - 20; // chevron, pointing up while the calendar is open
	float d = cal_on ? -3.0f : 3.0f;
	line(cx - 4, 46 - d, cx, 46 + d, INK, 1.6f);
	line(cx, 46 + d, cx + 4, 46 - d, INK, 1.6f);
	button(nx, nw, nl, cur_off() == 0, false, 1);
	cal_x = dx + dwid / 2 - CALW / 2;
	if (cal_x + CALW > X0 + CW) {
		cal_x = X0 + CW - CALW;
	}
	if (cal_x < X0) {
		cal_x = X0;
	}
	fill(X0, 78, wide ? PX + PWD - X0 : CW, 2, 0, INK);
}

// Date line, the big number and the sentence beside it. Returns where the sentence starts.
static float hero(const wchar_t *label, const wchar_t *big, const wchar_t *lead)
{
	txt(F_BODY, label, X0, 112, 600, 20, L_, MUTE);
	float bw = tw(F_HUGE, big);
	txt(F_HUGE, big, X0, 129, bw + 10, 135, L_, INK);
	float rx = X0 + bw + 48;
	float rw = X0 + CW - rx;
	if (rw > 460) {
		rw = 460;
	}
	txt(F_LEAD, lead, rx, 130, rw, 56, L_, INK);
	return rx;
}

static void stats(float x, wchar_t n[3][24], wchar_t l[3][48], int cnt = 3)
{
	for (int i = 0; i < cnt; i++) {
		float w1 = tw(F_NUM, n[i]);
		float w2 = tw(F_S, l[i]);
		float w = w1 > w2 ? w1 : w2;
		txt(F_NUM, n[i], x, 201, w + 4, 38, L_, INK);
		txt(F_S, l[i], x, 239, w + 4, 20, L_, MUTE);
		x += w + 30;
	}
}

static void head(float x, float y, const wchar_t *title, const wchar_t *sub)
{
	txt(F_H2, title, x, y, 540, 30, L_, INK);
	txt(F_BODY, sub, x, y + 34, 700, 20, L_, MUTE);
}

// Swatch and name for each colour bucket in `mask`, wrapping inside `w`. With `val`, each
// bucket's share of `sum` follows its name.
static void legend(float x, float y, float w, unsigned mask, const double *val, double sum)
{
	float cx = x;
	for (int b = 0; b < NB; b++) {
		if (!(mask & (1u << b))) {
			continue;
		}
		wchar_t pc[16] = L"";
		if (val && sum > 0) {
			swprintf(pc, 16, L"%d%%", (int)(val[b] * 100 / sum + 0.5));
		}
		float iw = 16 + tw(F_S, bname(b)) + (pc[0] ? 6 + tw(F_SB, pc) : 0);
		if (cx > x && cx + iw > x + w) {
			cx = x;
			y += 22;
		}
		fill(cx, y + 5, 11, 11, 2, bcol(b));
		txt(F_S, bname(b), cx + 16, y, 200, 20, L_, MUTE);
		if (b == OTHER) { // a click lists the apps in it
			add_hit(cx, y, iw, 20, OTHER_HIT);
			fill(cx + 16, y + 18, tw(F_S, bname(b)), 1, 0, LINE);
		}
		for (int a = 0; a < na && b < OTHER; a++) {
			if (apps[a].slot == b) {
				add_hit(cx, y, iw, 20, APP_HIT + a);
				break;
			}
		}
		if (pc[0]) {
			txt(F_SB, pc, cx + 16 + tw(F_S, bname(b)) + 6, y, 60, 20, L_, INK);
		}
		cx += iw + 18;
	}
}

// "Less ■■■■■ More", right-aligned to the content edge.
static void heat_legend(float y)
{
	float x = X0 + CW - tw(F_XS, L"More");
	txt(F_XS, L"More", x, y - 3, 60, 20, L_, MUTE);
	for (int i = 4; i >= 0; i--) {
		x -= 20;
		fill(x, y, 14, 14, 3, HK[i]);
	}
	x -= 6 + tw(F_XS, L"Less");
	txt(F_XS, L"Less", x, y - 3, 60, 20, L_, MUTE);
}

// Year heatmap: one column per week, Monday on top. Today is outlined in the accent, days still
// to come are outlines only, so "no screen time" and "not yet" never look alike.
static void draw_heat(float y, float pitch, float cell, float gap)
{
	int ncol = (ywd0 + ydays + 6) / 7; // 53, or 54 for a leap year starting on a Sunday
	float cw = (CW - (ncol - 1) * gap) / ncol;
	wchar_t b[24], t[48];
	for (int i = 0; i < ydays; i++) {
		float x = X0 + ((ywd0 + i) / 7) * (cw + gap);
		float cy = y + ((ywd0 + i) % 7) * pitch;
		if (ytoday >= 0 && i > ytoday) {
			frame(x, cy, cw, cell, 3, LINE2, 1);
			continue;
		}
		fill(x, cy, cw, cell, 3, HK[heat_level(yd[i])]);
		if (i == ytoday) {
			frame(x - 2, cy - 2, cw + 4, cell + 4, 4, ACC, 2);
		}
		day_label(b, yb[i]);
		wchar_t d[16];
		dur(d, yd[i]);
		swprintf(t, 48, L"%ls  \x00B7  %ls", b, d);
		add_tip(x - gap / 2, cy - (pitch - cell) / 2, cw + gap, pitch, t);
	}
	for (int m = 0; m < 12; m++) {
		swprintf(b, 8, L"%.3ls", MON[m]);
		txt(F_XS, b, X0 + ((ywd0 + ymon[m]) / 7) * (cw + gap), y + 7 * pitch + 4, 60, 20, L_, MUTE);
	}
}

// "and 6 more apps, 1h 34m together": underlined, a click lists them.
static void more_link(const wchar_t *s, float x, float y, int id)
{
	float w = tw(F_S, s);
	bool h = hov == id;
	txt(F_S, s, x, y, w + 4, 20, L_, h ? INK : MUTE);
	fill(x, y + 18, w, 1, 0, h ? INK : LINE);
	add_hit(x, y - 2, w, 24, id);
}

// Ranked app rows with a bar in each app's colour, as many as fit in `rows`.
static void app_list(float x, float y, int rows, double (*val)(int a))
{
	if (nord == 0) {
		txt(F_BODY, L"No apps recorded.", x, y, 400, 20, L_, MUTE);
		return;
	}
	double vmax = val(ord[0]);
	int n = nord < rows ? nord : rows;
	if (nord > rows) {
		n = rows - 1; // keep the last row for the rest
	}
	wchar_t b[16];
	for (int i = 0; i < n; i++) {
		app *a = &apps[ord[i]];
		float yy = y + i * 40;
		float nw = tw(F_BODY, a->name);
		txt(F_BODY, a->name, x, yy, nw > 300 ? 300 : nw + 2, 20, L_, INK);
		if (view == V_TODAY && doff == 0) {
			limit_badge(x + (nw > 300 ? 300 : nw) + 10, yy, ord[i]);
		}
		dur(b, val(ord[i]));
		txt(F_BODYB, b, x + 520 - 110, yy, 110, 20, R_, INK);
		fill(x, yy + 26, (float)(520 * val(ord[i]) / vmax), 4, 2, bcol(bucket(ord[i])));
		add_hit(x, yy - 4, 520, 40, APP_HIT + ord[i]);
	}
	if (nord > rows) {
		double rest = 0;
		for (int i = n; i < nord; i++) {
			rest += val(ord[i]);
		}
		wchar_t buf[80];
		dur(b, rest);
		swprintf(buf, 80, L"and %d more apps, %ls together", nord - n, b);
		more_link(buf, x, y + n * 40, MORE_HIT + n);
	}
}

static double val_v(int a)
{
	return apps[a].v;
}

// Colour buckets with time in a set of per-bucket totals.
static unsigned mask_of(const double *v)
{
	unsigned m = 0;
	for (int b = 0; b < NB; b++) {
		if (v[b] > 0) {
			m |= 1u << b;
		}
	}
	return m;
}

// One vertical bar stacked by colour bucket, bottom up, with a hairline of background between
// segments; returns its height.
static float stack_v(float x, float base, float w, const double *v, float k, float r)
{
	double sum = 0;
	for (int b = 0; b < NB; b++) {
		sum += v[b];
	}
	float bh = (float)sum * k;
	if (bh <= 0) {
		return 0;
	}
	ID2D1Geometry *g = clip(x, base - bh, w, bh, r);
	float y = base;
	for (int b = 0; b < NB; b++) {
		float s = (float)v[b] * k;
		if (s > 0) {
			fill(x, y - s, w, s, 0, bcol(b));
			y -= s;
			fill(x, y - 0.75f, w, 1.5f, 0, BG);
		}
	}
	unclip(g);
	return bh;
}

// The largest bucket in a set, for "mostly X".
static int top_bucket(const double *v)
{
	int m = 0;
	for (int b = 1; b < NB; b++) {
		if (v[b] > v[m]) {
			m = b;
		}
	}
	return m;
}

// ---- views ----

static void paint_today(void)
{
	wchar_t label[64], big[16], lead[200], b1[16], b2[16], t[80];
	if (doff == 0) {
		swprintf(label, 64, L"Today, %ls %d %ls", DAYL[dwday], dmday, MON[dmon]);
	} else if (doff == 1) {
		swprintf(label, 64, L"Yesterday, %ls %d %ls", DAYL[dwday], dmday, MON[dmon]);
	} else {
		swprintf(label, 64, L"%ls %d %ls %d", DAYL[dwday], dmday, MON[dmon], dyear + 1900);
	}
	dur(big, tot);
	if (tot == 0) {
		wcscpy_s(lead, 200, doff == 0 ? L"Nothing recorded yet today." : L"Nothing recorded on this day.");
	} else {
		hm(b1, dfirst);
		hm(b2, dlast);
		app *a = &apps[ord[0]];
		if (a->v >= tot / 2) {
			swprintf(lead, 200, L"From %ls to %ls, mostly in %ls.", b1, b2, a->name);
		} else {
			swprintf(lead, 200, L"From %ls to %ls across %d apps, %ls the most.", b1, b2, nord, a->name);
		}
	}
	float rx = hero(label, big, lead);
	if (tot > 0) {
		wchar_t n[3][24], l[3][48];
		hm(n[0], dfirst);
		wcscpy_s(l[0], 48, L"first activity");
		dur(n[1], (double)dlong);
		swprintf(l[1], 48, L"longest stretch, %ls", apps[dlong_app].name);
		swprintf(n[2], 24, L"%d", dcount);
		wcscpy_s(l[2], 48, dcount == 1 ? L"session" : L"sessions");
		stats(rx, n, l);
	}

	// each hour: minutes stacked by app, a 60 minute reference line on top
	int peak = 0;
	double hs[24];
	double all[NB] = {};
	for (int h = 0; h < 24; h++) {
		hs[h] = 0;
		for (int b = 0; b < NB; b++) {
			hs[h] += hr[h][b];
			all[b] += hr[h][b];
		}
		if (hs[h] > hs[peak]) {
			peak = h;
		}
	}
	wchar_t sub[80];
	if (tot > 0) {
		dur(b1, hs[peak]);
		swprintf(sub, 80, L"Minutes of screen time per hour, busiest at %02d:00 with %ls", peak, b1);
	} else {
		wcscpy_s(sub, 80, L"Minutes of screen time per hour");
	}
	head(X0, 303, L"Each hour of the day", sub);
	const float base = 631, top_y = 391, slot = 20;
	float k = (base - top_y) / 3600;
	fill(X0, top_y, 24 * slot, 1, 0, LINE2);
	txt(F_XS, L"60 min", X0 + 24 * slot + 8, top_y - 10, 80, 20, L_, MUTE);
	fill(X0, base, 24 * slot, 1, 0, LINE);
	tm now = now_tm();
	for (int h = 0; h < 24; h++) {
		float x = X0 + h * slot + 3;
		if (hs[h] <= 0) {
			fill(x, base - 2, 14, 2, 0, LINE2);
		} else {
			stack_v(x, base, 14, hr[h], k, 2);
			dur(b1, hs[h]);
			swprintf(t, 80, L"%02d:00 to %02d:00  \x00B7  %ls, mostly %ls", h, (h + 1) % 24, b1, bname(top_bucket(hr[h])));
			add_tip(x - 3, top_y, slot, base - top_y, t);
		}
		if (doff == 0 && h == now.tm_hour) {
			fill(x, base + 4, 14, 3, 0, ACC); // the hour we are in
		}
		if (h % 3 == 0) {
			swprintf(b1, 16, L"%02d", h);
			txt(F_XS, b1, x - 10, base + 10, 34, 20, C_, MUTE);
		}
	}

	head(RX2, 303, L"Where the time went", doff == 0 ? L"Apps so far today, longest first" : L"Apps that day, longest first");
	app_list(RX2, 371, 7, val_v);

	// one legend for both charts of the day
	legend(X0, 690, CW, mask_of(all), NULL, 0);

	// the day, session by session, between the first and last active hour (at least four hours)
	head(X0, 749, L"The day, session by session", L"Each block is a stretch in one app. Gaps are idle, locked or away.");
	int h0 = 0, h1 = 24;
	if (tot > 0) {
		h0 = tm_of((time_t)dfirst).tm_hour;
		h1 = tm_of((time_t)(dlast - 1)).tm_hour + 1;
		while (h1 - h0 < 4) {
			if (h1 < 24) {
				h1++;
			} else {
				h0--;
			}
		}
	}
	time_t t0 = hb[h0], t1 = hb[h1];
	const float ry = 835, rh = 48;
	float kx = CW / (float)(t1 - t0);
	ID2D1Geometry *g = clip(X0, ry, CW, rh, 6);
	fill(X0, ry, CW, rh, 0, HK[0]);
	for (int i = 0; i < nseg; i++) {
		float x = X0 + (segs[i].st - t0) * kx;
		float w = (segs[i].en - segs[i].st) * kx;
		fill(x, ry, w < 1 ? 1 : w, rh, 0, bcol(bucket(segs[i].a)));
		hm(b1, segs[i].st);
		hm(b2, segs[i].en);
		wchar_t d[16];
		dur(d, (double)(segs[i].en - segs[i].st));
		swprintf(t, 80, L"%ls  \x00B7  %ls to %ls, %ls", apps[segs[i].a].name, b1, b2, d);
		add_tip(x - 1, ry, w < 3 ? 3 : w + 1, rh, t);
	}
	unclip(g);
	int step = h1 - h0 <= 8 ? 1 : h1 - h0 <= 16 ? 2 : 3;
	for (int h = h0; h <= h1; h += step) {
		float x = X0 + (hb[h] - t0) * kx;
		fill(x, ry + rh + 4, 1, 6, 0, LINE);
		swprintf(b1, 16, L"%02d:00", h % 24);
		DWRITE_TEXT_ALIGNMENT al = h == h0 ? L_ : h + step > h1 ? R_ : C_;
		float lx = al == L_ ? x : al == R_ ? x - 60 : x - 30;
		txt(F_XS, b1, lx, ry + rh + 12, 60, 20, al, MUTE);
	}
	long long nw = time(NULL);
	if (doff == 0 && nw > t0 && nw < t1) { // ink, not an app colour: "now" is not an app
		float x = X0 + (nw - t0) * kx;
		fill(x - 1, ry - 6, 2, rh + 12, 0, INK);
		txt(F_XS, L"now", x + 5, ry - 22, 40, 16, L_, INK);
	}
}

static void paint_week(void)
{
	wchar_t buf[200], b2[16], label[64], big[16], t[80];
	swprintf(label, 64, L"Week of %d %ls", wk_day, MON[wk_mon]);
	dur(big, tot);
	double dl = tot - ptot;
	if (tot == 0) {
		wcscpy_s(buf, 200, L"No activity recorded this week.");
	} else if (!phave) {
		if (began_in(pb[0], pb[7])) {
			wchar_t d[24];
			day_label(d, first_day);
			swprintf(buf, 200, L"Dwell started recording on %ls, so there's no full week before to compare with.", d);
		} else {
			wcscpy_s(buf, 200, L"Nothing recorded the week before to compare with.");
		}
	} else {
		dur(b2, fabs(dl));
		int n = swprintf(buf, 200, L"%ls %ls %ls.", b2, dl >= 0 ? L"more than" : L"less than",
			off == 0 ? L"this time last week" : L"the week before");
		double g = gain >= 0 ? apps[gain].h[1] - apps[gain].h[0] : 0;
		double l = lose >= 0 ? apps[lose].h[1] - apps[lose].h[0] : 0;
		if (g > 60) {
			if (dl > 0) {
				n += swprintf(buf + n, 200 - n, L" Most of the extra went to %ls", apps[gain].name);
			} else {
				n += swprintf(buf + n, 200 - n, L" %ls gained the most", apps[gain].name);
			}
		}
		if (l < -60) {
			dur(b2, -l);
			if (g > 60) {
				n += swprintf(buf + n, 200 - n, L", and %ls lost %ls.", apps[lose].name, b2);
			} else {
				n += swprintf(buf + n, 200 - n, L" %ls lost %ls.", apps[lose].name, b2);
			}
		} else if (g > 60) {
			wcscat_s(buf, 200, L".");
		}
	}
	float rx = hero(label, big, buf);

	// average, busiest, quietest day (an empty week has none)
	if (tot > 0) {
		int bi = 0;
		int qi = 0;
		int qn = off == 0 && nd > 1 ? nd - 1 : nd; // today isn't over: it can't be the quietest yet
		for (int i = 1; i < nd; i++) {
			if (day[i] > day[bi]) {
				bi = i;
			}
			if (i < qn && day[i] < day[qi]) {
				qi = i;
			}
		}
		wchar_t n[3][24], l[3][48];
		dur(n[0], tot / nd);
		wcscpy_s(l[0], 48, L"average day");
		wcscpy_s(n[1], 24, DAYN[bi]);
		dur(b2, day[bi]);
		swprintf(l[1], 48, L"busiest, %ls", b2);
		wcscpy_s(n[2], 24, DAYN[qi]);
		dur(b2, day[qi]);
		swprintf(l[2], 48, L"quietest, %ls", b2);
		stats(rx, n, l, qi == bi ? 2 : 3); // early in the week one day can be both: leave quietest out
	}

	// slope chart: last week against this week, each app in its own colour and named at both ends
	head(X0, 303, L"Who gained time, who lost it",
		!phave ? (began_in(pb[0], pb[7]) ? L"Hours per app. Dwell started recording partway through the week before."
										 : L"Hours per app. Nothing recorded the week before to compare with.")
		: off == 0 ? L"Hours per app, this time last week against this week"
				   : L"Hours per app, the week before against that week");
	float ax0 = X0 + 150;
	float ax1 = X0 + 370;
	fill(ax0, 391, 1, 300, 0, LINE);
	fill(ax1, 391, 1, 300, 0, LINE);
	txt(F_XS, off == 0 ? L"Last week" : L"Week before", ax0 - 60, 370, 120, 20, C_, MUTE);
	txt(F_XS, off == 0 ? L"This week" : L"That week", ax1 - 60, 370, 120, 20, C_, MUTE);
	double hmax = 1;
	for (int i = 0; i < nt; i++) {
		for (int s = 0; s < 2; s++) {
			if (apps[top[i]].h[s] / 3600 > hmax) {
				hmax = apps[top[i]].h[s] / 3600;
			}
		}
	}
	float k = (float)(280 / hmax);
	float py[2][6];
	float ly[2][6];
	for (int s = 0; s < 2; s++) {
		int o[6];
		for (int i = 0; i < nt; i++) {
			py[s][i] = 691 - (float)(apps[top[i]].h[s] / 3600) * k;
			ly[s][i] = py[s][i];
			int j = i;
			while (j > 0 && py[s][o[j - 1]] > py[s][i]) {
				o[j] = o[j - 1];
				j--;
			}
			o[j] = i;
		}
		// push overlapping labels apart downward, then back up so none drop below the axis
		for (int i = 1; i < nt; i++) {
			if (ly[s][o[i]] < ly[s][o[i - 1]] + 17) {
				ly[s][o[i]] = ly[s][o[i - 1]] + 17;
			}
		}
		if (nt > 0 && ly[s][o[nt - 1]] > 700) {
			ly[s][o[nt - 1]] = 700;
		}
		for (int i = nt - 2; i >= 0; i--) {
			if (ly[s][o[i]] > ly[s][o[i + 1]] - 17) {
				ly[s][o[i]] = ly[s][o[i + 1]] - 17;
			}
		}
	}
	for (int i = 0; i < nt; i++) {
		app *a = &apps[top[i]];
		unsigned col = bcol(bucket(top[i]));
		line(ax0, py[0][i], ax1, py[1][i], col, 2.5f);
		dot(ax0 + 0.5f, py[0][i], 4.5f, col);
		dot(ax1 + 0.5f, py[1][i], 4.5f, col);
		swprintf(buf, 64, L"%ls  %.1fh", a->name, a->h[0] / 3600);
		txt(F_S, buf, ax0 - 12 - 200, ly[0][i] - 10, 200, 20, R_, INK);
		swprintf(buf, 64, L"%.1fh  %ls", a->h[1] / 3600, a->name);
		txt(F_SB, buf, ax1 + 12, ly[1][i] - 10, 160, 20, L_, INK);
	}

	// day bars: share of each day by app
	head(RX2, 303, L"What each day was made of", L"Share of the day's screen time by app, and its total");
	float bx = RX2 + 52;
	float bwid = CW - 560 - 52 - 70;
	double all[NB] = {};
	for (int i = 0; i < 7; i++) {
		float by = 371 + i * 42.0f;
		txt(F_BODY, DAYN[i], RX2, by, 40, 30, L_, MUTE);
		ID2D1Geometry *g = clip(bx, by, bwid, 30, 6);
		if (day[i] <= 0) {
			fill(bx, by, bwid, 30, 0, HK[0]);
		} else {
			int ns = 0;
			for (int b = 0; b < NB; b++) {
				if (dayb[i][b] > 0) {
					ns++;
					all[b] += dayb[i][b];
				}
			}
			float avail = bwid - 2.0f * (ns - 1);
			float sx = bx;
			for (int b = 0; b < NB; b++) {
				if (dayb[i][b] > 0) {
					float sw = avail * (float)(dayb[i][b] / day[i]);
					fill(sx, by, sw, 30, 0, bcol(b));
					dur(b2, dayb[i][b]);
					swprintf(t, 80, L"%ls  \x00B7  %ls, %ls (%d%%)", DAYN[i], bname(b), b2, (int)(dayb[i][b] * 100 / day[i] + 0.5));
					add_tip(sx, by, sw + 2, 30, t);
					sx += sw + 2;
				}
			}
		}
		unclip(g);
		dur(b2, day[i]);
		txt(F_BODYB, b2, RX2 + CW - 560 - 58, by, 58, 30, R_, INK);
	}
	legend(RX2, 669, 520, mask_of(all), NULL, 0);

	// year heatmap
	swprintf(buf, 64, L"%d, one square per day", yyr + 1900);
	wchar_t sub[96];
	swprintf(sub, 96, L"Each column is a week, Monday at the top. %ls means more screen time.", thm ? L"Brighter" : L"Darker");
	head(X0, 749, buf, sub);
	heat_legend(755);
	draw_heat(811, 17, 14, 3);
}

static void paint_apps(void)
{
	wchar_t label[64], big[24], lead[200], b1[16], t[80];
	swprintf(label, 64, L"Apps used, week of %d %ls", wk_day, MON[wk_mon]);
	int nthis = 0;
	double ct[4] = { 0, 0, 0, 0 }, bt[NB] = {};
	for (int i = 0; i < nord; i++) {
		app *a = &apps[ord[i]];
		if (a->h[1] > 0) {
			nthis++;
			ct[a->cat] += a->h[1];
			bt[bucket(ord[i])] += a->h[1];
		}
	}
	swprintf(big, 24, L"%d", nthis); // the label says what it counts
	int bc = 0;
	for (int c = 1; c < 4; c++) {
		if (ct[c] > ct[bc]) {
			bc = c;
		}
	}
	int k80 = 0;
	double acc = 0;
	while (k80 < nthis && acc < 0.8 * tot) {
		acc += apps[ord[k80]].h[1];
		k80++;
	}
	if (tot == 0) {
		wcscpy_s(lead, 200, L"No apps recorded this week.");
	} else {
		app *a = &apps[ord[0]];
		int n;
		if (nthis == 1) {
			n = swprintf(lead, 200, L"All of it in %ls.", a->name);
		} else {
			n = swprintf(lead, 200, L"%ls took %d%% of the week.", a->name, (int)(a->h[1] * 100 / tot + 0.5));
		}
		double g = gain >= 0 ? apps[gain].h[1] - apps[gain].h[0] : 0;
		if (g > 60 && phave) {
			dur(b1, g);
			swprintf(lead + n, 200 - n, L" %ls gained the most, %ls more than before.", apps[gain].name, b1);
		}
	}
	float rx = hero(label, big, lead);
	if (tot > 0) {
		wchar_t n[3][24], l[3][48];
		dur(n[0], apps[ord[0]].h[1]);
		swprintf(l[0], 48, L"%ls, the top app", apps[ord[0]].name);
		swprintf(n[1], 24, L"%d", k80);
		wcscpy_s(l[1], 48, k80 == 1 ? L"app made 80% of it" : L"apps made 80% of it");
		wcscpy_s(n[2], 24, CATN[bc]);
		swprintf(l[2], 48, L"biggest kind, %d%%", (int)(ct[bc] * 100 / tot + 0.5));
		stats(rx, n, l);
	}

	// where the week went: one 100% strip by app
	head(X0, 303, off == 0 ? L"Where the week went" : L"Where that week went", L"Share of the week's screen time, by app");
	ID2D1Geometry *g = clip(X0, 371, CW, 30, 6);
	if (tot <= 0) {
		fill(X0, 371, CW, 30, 0, HK[0]);
	} else {
		int ns = 0;
		for (int b = 0; b < NB; b++) {
			if (bt[b] > 0) {
				ns++;
			}
		}
		float avail = CW - 2.0f * (ns - 1);
		float sx = X0;
		for (int b = 0; b < NB; b++) {
			if (bt[b] > 0) {
				float sw = avail * (float)(bt[b] / tot);
				fill(sx, 371, sw, 30, 0, bcol(b));
				dur(b1, bt[b]);
				swprintf(t, 80, L"%ls  \x00B7  %ls", bname(b), b1);
				add_tip(sx, 371, sw + 2, 30, t);
				sx += sw + 2;
			}
		}
	}
	unclip(g);
	legend(X0, 411, CW, mask_of(bt), bt, tot);

	// every app of the week
	bool cmp = phave; // a change column with nothing to compare against would only say "new"
	head(X0, 467, off == 0 ? L"Every app this week" : L"Every app that week",
		!cmp ? (began_in(pb[0], pb[7]) ? L"Ranked by time. Dwell started recording partway through the week before."
									   : L"Ranked by time. Nothing recorded the week before to compare with.")
		: off == 0 ? L"Ranked by time this week. Change is against this time last week."
				   : L"Ranked by time that week. Change is against the week before.");
	const float cK = X0 + 350, cD = X0 + 480, cB = X0 + 660, cT = X0 + 860, hy = 529;
	txt(F_XS, L"App", X0 + 50, hy, 100, 18, L_, MUTE);
	txt(F_XS, L"Kind", cK, hy, 100, 18, L_, MUTE);
	txt(F_XS, L"Each day, Mon to Sun", cD, hy, 180, 18, L_, MUTE);
	txt(F_XS, off == 0 ? L"This week" : L"That week", cB, hy, 120, 18, L_, MUTE);
	if (cmp) {
		txt(F_XS, L"Change", X0 + CW - 120, hy, 120, 18, R_, MUTE);
	}
	fill(X0, hy + 24, CW, 1, 0, LINE);
	double dmax = 1, hmax = 1;
	for (int i = 0; i < nord; i++) {
		app *a = &apps[ord[i]];
		if (a->h[1] > hmax) {
			hmax = a->h[1];
		}
		for (int j = 0; j < 7; j++) {
			if (a->d[j] > dmax) {
				dmax = a->d[j];
			}
		}
	}
	const int MAXROWS = 11; // what fits above the bottom of the page; the rest share one row
	const float RH = 36;
	int rows = nord <= MAXROWS ? nord : MAXROWS - 1;
	float y0 = hy + 25;
	for (int i = 0; i < rows; i++) {
		app *a = &apps[ord[i]];
		unsigned col = bcol(bucket(ord[i]));
		float y = y0 + i * RH;
		swprintf(b1, 16, L"%d", i + 1);
		txt(F_S, b1, X0, y + 8, 24, 20, L_, DIM);
		fill(X0 + 32, y + 13, 10, 10, 2, col);
		float nw = tw(F_BODY, a->name);
		if (nw > 190) {
			nw = 190;
		}
		bool lim = pref_at(pl, npl, a->key) >= 0;
		txt(F_BODY, a->name, X0 + 50, y + 8, lim ? nw + 2 : 290, 20, L_, INK);
		if (lim) {
			limit_badge(X0 + 50 + nw + 10, y + 8, ord[i]);
		}
		txt(F_S, CATN[a->cat], cK, y + 8, 100, 20, L_, MUTE);
		for (int j = 0; j < nd; j++) { // days not there yet are left out
			float bx = cD + j * 20;
			if (a->d[j] <= 0) {
				fill(bx, y + 26, 12, 2, 0, LINE2);
			} else {
				float bh = (float)(a->d[j] / dmax * 20);
				if (bh < 3) {
					bh = 3;
				}
				fill(bx, y + 28 - bh, 12, bh, 2, col);
				dur(b1, a->d[j]);
				swprintf(t, 80, L"%ls, %ls  \x00B7  %ls", a->name, DAYN[j], b1);
				add_tip(bx - 4, y + 4, 20, 28, t);
			}
		}
		if (a->h[1] > 0) {
			fill(cB, y + 15, (float)(a->h[1] / hmax * 170), 6, 3, col);
		}
		dur(b1, a->h[1]);
		txt(F_BODYB, b1, cT, y + 8, 80, 20, R_, a->h[1] > 0 ? INK : DIM);
		if (cmp) {
			double d = a->h[1] - a->h[0];
			wchar_t ch[24];
			unsigned cc;
			if (a->h[0] == 0) {
				wcscpy_s(ch, 24, L"new");
				cc = ACC;
			} else if (a->h[1] == 0) {
				wcscpy_s(ch, 24, L"not used");
				cc = DIM;
			} else if (fabs(d) < 60) {
				wcscpy_s(ch, 24, L"about the same");
				cc = DIM;
			} else {
				dur(b1, fabs(d));
				swprintf(ch, 24, L"%lc%ls", d > 0 ? L'+' : 0x2212, b1);
				cc = d > 0 ? ACC : INK;
			}
			txt(d > 0 || a->h[0] == 0 ? F_SB : F_S, ch, X0 + CW - 140, y + 8, 140, 20, R_, cc);
		}
		fill(X0, y + RH - 1, CW, 1, 0, LINE2);
		if (wide && ord[i] == drill) { // the app the side panel shows
			frame(X0 - 6, y + 1, CW + 12, RH - 1, 6, ACC, 1.5f);
		}
		add_hit(X0 - 6, y, CW + 12, RH, APP_HIT + ord[i]);
	}
	float end = y0 + rows * RH;
	if (nord > rows) {
		double rest = 0;
		for (int i = rows; i < nord; i++) {
			rest += apps[ord[i]].h[1];
		}
		wchar_t buf[80];
		dur(b1, rest);
		swprintf(buf, 80, L"and %d more apps, %ls together", nord - rows, b1);
		more_link(buf, X0 + 50, end + 8, MORE_HIT + rows);
	} else if (nord == 0) {
		txt(F_BODY, L"Nothing yet. Apps show up here once the tracker has seen them.", X0 + 50, end + 8, 700, 20, L_, MUTE);
	}
}

static void paint_year(void)
{
	wchar_t label[64], big[24], lead[200], b1[16], t[80];
	swprintf(label, 64, yoff == 0 ? L"%d so far" : L"%d", yyr + 1900);
	if (tot >= 10 * 3600) {
		swprintf(big, 24, L"%dh", (int)(tot / 3600 + 0.5));
	} else {
		dur(big, tot);
	}
	double mt[12], all[NB] = {};
	int bm = 0, nm = 0;
	for (int m = 0; m < 12; m++) {
		mt[m] = 0;
		for (int b = 0; b < NB; b++) {
			mt[m] += mo[m][b];
			all[b] += mo[m][b];
		}
		if (mt[m] > mt[bm]) {
			bm = m;
		}
		if (mt[m] > 0) {
			nm++;
		}
	}
	if (tot == 0) {
		swprintf(lead, 200, L"Nothing recorded in %d.", yyr + 1900);
	} else {
		dur(b1, yactive > 0 ? tot / yactive : tot);
		if (nm > 1) {
			swprintf(lead, 200, L"About %ls on each active day. %ls was the busiest month.", b1, MON[bm]);
		} else {
			swprintf(lead, 200, L"About %ls on each active day, all of it in %ls.", b1, MON[bm]);
		}
	}
	float rx = hero(label, big, lead);
	if (tot > 0) {
		wchar_t n[3][24], l[3][48];
		swprintf(n[0], 24, L"%d", yactive);
		wcscpy_s(l[0], 48, yactive == 1 ? L"day with screen time" : L"days with screen time");
		tm w = tm_of(yb[ybusy]);
		swprintf(n[1], 24, L"%d %.3ls", w.tm_mday, MON[w.tm_mon]);
		dur(b1, yd[ybusy]);
		swprintf(l[1], 48, L"busiest day, %ls", b1);
		swprintf(n[2], 24, L"%d", ystreak);
		wcscpy_s(l[2], 48, ystreak == 1 ? L"day, the longest run" : L"days in a row, the longest run");
		stats(rx, n, l);
	}

	wchar_t sub[96];
	swprintf(sub, 96, L"Each column is a week, Monday at the top. %ls means more screen time; today is outlined.",
		thm ? L"Brighter" : L"Darker");
	head(X0, 303, L"One square per day", sub);
	heat_legend(309);
	draw_heat(371, 21, 17, 4);

	// month by month, stacked by app
	head(X0, 583, L"Month by month", L"Screen time per month, by app");
	const float base = 871, top_y = 681, slot = 40;
	double mmax = 1;
	for (int m = 0; m < 12; m++) {
		if (mt[m] > mmax) {
			mmax = mt[m];
		}
	}
	float k = (float)((base - top_y) / mmax);
	tm now = now_tm();
	fill(X0, base, 12 * slot, 1, 0, LINE);
	for (int m = 0; m < 12; m++) {
		float x = X0 + m * slot + 6;
		bool future = yoff == 0 && m > now.tm_mon;
		if (mt[m] <= 0) {
			if (!future) {
				fill(x, base - 2, 28, 2, 0, LINE2);
			}
		} else {
			float bh = stack_v(x, base, 28, mo[m], k, 3);
			if (mt[m] >= 10 * 3600) {
				swprintf(b1, 16, L"%dh", (int)(mt[m] / 3600 + 0.5));
			} else {
				dur(b1, mt[m]);
			}
			txt(F_XS, b1, x - 16, base - bh - 20, 60, 18, C_, INK);
			swprintf(t, 80, L"%ls  \x00B7  %ls, mostly %ls", MON[m], b1, bname(top_bucket(mo[m])));
			add_tip(x - 6, top_y - 20, slot, base - top_y + 20, t);
		}
		swprintf(b1, 16, L"%.3ls", MON[m]);
		bool cur = yoff == 0 && m == now.tm_mon;
		txt(cur ? F_SB : F_XS, b1, x - 16, base + 8, 60, 20, C_, cur ? INK : future ? DIM : MUTE);
	}
	legend(X0, 915, 520, mask_of(all), NULL, 0);

	head(RX2, 583, L"Apps of the year", yoff == 0 ? L"Longest first, so far" : L"Longest first");
	app_list(RX2, 651, 7, val_v);
}

// What bar j of the range chart stands for: its day, the week it starts or its month.
static void bin_label(wchar_t *o, int j, bool shrt)
{
	tm t = tm_of(bins[j]);
	if (runit == 0) {
		if (shrt) {
			swprintf(o, 32, L"%d %.3ls", t.tm_mday, MON[t.tm_mon]);
		} else {
			day_label(o, bins[j]);
		}
	} else if (runit == 1) {
		swprintf(o, 32, shrt ? L"%d %.3ls" : L"Week of %d %.3ls", t.tm_mday, MON[t.tm_mon]);
	} else if (shrt) {
		swprintf(o, 32, L"%.3ls \x2019%02d", MON[t.tm_mon], (t.tm_year + 1900) % 100);
	} else {
		swprintf(o, 32, L"%ls %d", MON[t.tm_mon], t.tm_year + 1900);
	}
}

static void paint_range(void)
{
	wchar_t label[96], big[24], lead[200], b1[16], b2[32], t[96];
	tm a = tm_of(rg_a), z = tm_of(rg_b);
	if (rn == 1) {
		swprintf(label, 96, L"%ls %d %ls %d", DAYL[(a.tm_wday + 6) % 7], a.tm_mday, MON[a.tm_mon], a.tm_year + 1900);
	} else {
		swprintf(label, 96, L"%d %ls %d to %d %ls %d, %d days", a.tm_mday, MON[a.tm_mon], a.tm_year + 1900, z.tm_mday,
			MON[z.tm_mon], z.tm_year + 1900, rn);
	}
	if (tot >= 10 * 3600) {
		swprintf(big, 24, L"%dh", (int)(tot / 3600 + 0.5));
	} else {
		dur(big, tot);
	}
	if (tot == 0) {
		wcscpy_s(lead, 200, L"Nothing recorded in this range.");
	} else {
		app *p = &apps[ord[0]];
		int pc = (int)(p->v * 100 / tot + 0.5);
		if (rn == 1) {
			swprintf(lead, 200, L"%ls took %d%% of the day.", p->name, pc);
		} else {
			dur(b1, ractive > 0 ? tot / ractive : tot);
			swprintf(lead, 200, L"About %ls on each active day, %d of %d days. %ls took %d%%.", b1, ractive, rn, p->name,
				pc);
		}
	}
	float rx = hero(label, big, lead);
	if (tot > 0) {
		wchar_t n[3][24], l[3][48];
		dur(n[0], tot / rn);
		wcscpy_s(l[0], 48, rn == 1 ? L"that day" : L"average day, idle days included");
		tm w = tm_of(rdb[rbusy]);
		swprintf(n[1], 24, L"%d %.3ls", w.tm_mday, MON[w.tm_mon]);
		dur(b1, rday[rbusy]);
		swprintf(l[1], 48, L"busiest day, %ls", b1);
		swprintf(n[2], 24, L"%d", nord);
		wcscpy_s(l[2], 48, nord == 1 ? L"app used" : L"apps used");
		stats(rx, n, l);
	}

	// the range bar by bar, stacked by app
	static const wchar_t *UT[3] = { L"Day by day", L"Week by week", L"Month by month" };
	static const wchar_t *US[3] = { L"Screen time per day, by app",
		L"Screen time per week, by app. Weeks start on Monday; the first and last may be partial.",
		L"Screen time per month, by app. The first and last may be partial." };
	head(X0, 303, UT[runit], US[runit]);
	const float base = 591, top_y = 391;
	double bmax = 60, all[NB] = {};
	for (int j = 0; j < nbin; j++) {
		if (bint[j] > bmax) {
			bmax = bint[j];
		}
		for (int b = 0; b < NB; b++) {
			all[b] += binb[j][b];
		}
	}
	float k = (float)((base - top_y) / bmax);
	float slot = CW / nbin;
	float bw = slot * 0.7f;
	if (bw > 28) {
		bw = 28;
	}
	if (bw < 1) {
		bw = 1;
	}
	fill(X0, top_y, CW, 1, 0, LINE2);
	dur(b1, bmax);
	txt(F_XS, b1, X0 + CW + 8, top_y - 10, 80, 20, L_, MUTE);
	fill(X0, base, CW, 1, 0, LINE);
	int step = (nbin + 9) / 10; // ten date labels at most
	for (int j = 0; j < nbin; j++) {
		float x = X0 + j * slot + (slot - bw) / 2;
		if (bint[j] <= 0) {
			fill(x, base - 2, bw, 2, 0, LINE2);
		} else {
			stack_v(x, base, bw, binb[j], k, bw >= 6 ? 2.0f : 0.0f);
			bin_label(b2, j, false);
			dur(b1, bint[j]);
			swprintf(t, 96, L"%ls  \x00B7  %ls, mostly %ls", b2, b1, bname(top_bucket(binb[j])));
			add_tip(X0 + j * slot, top_y, slot, base - top_y, t);
		}
		if (j % step == 0) {
			bin_label(b2, j, true);
			txt(F_XS, b2, X0 + j * slot + slot / 2 - 40, base + 8, 80, 20, C_, MUTE);
		}
	}
	legend(X0, 632, CW, mask_of(all), NULL, 0);

	head(X0, 683, L"Apps in this range", L"Longest first");
	app_list(X0, 751, 5, val_v);

	// time of day: the average day's minutes in each hour, by app
	if (rn == 1) {
		wcscpy_s(t, 96, L"Minutes of screen time in each hour that day");
	} else {
		swprintf(t, 96, L"Average minutes per hour over the %d days", rn);
	}
	head(RX2, 683, L"Time of day", t);
	const float hb0 = 931, ht = 771, hs = 520.0f / 24;
	double hv[24], hmax = 1;
	for (int h = 0; h < 24; h++) {
		hv[h] = 0;
		for (int b = 0; b < NB; b++) {
			hv[h] += rhr[h][b];
		}
		hv[h] /= rn;
		if (hv[h] > hmax) {
			hmax = hv[h];
		}
	}
	float kh = (float)((hb0 - ht) / (hmax * rn));
	fill(RX2, ht, 24 * hs, 1, 0, LINE2);
	dur(b1, hmax);
	txt(F_XS, b1, RX2 + 24 * hs + 8, ht - 10, 80, 20, L_, MUTE);
	fill(RX2, hb0, 24 * hs, 1, 0, LINE);
	for (int h = 0; h < 24; h++) {
		float x = RX2 + h * hs + (hs - 14) / 2;
		if (hv[h] <= 0) {
			fill(x, hb0 - 2, 14, 2, 0, LINE2);
		} else {
			stack_v(x, hb0, 14, rhr[h], kh, 2);
			dur(b1, hv[h]);
			swprintf(t, 96, L"%02d:00 to %02d:00  \x00B7  %ls%ls, mostly %ls", h, (h + 1) % 24, b1,
				rn == 1 ? L"" : L" a day", bname(top_bucket(rhr[h])));
			add_tip(RX2 + h * hs, ht, hs, hb0 - ht, t);
		}
		if (h % 3 == 0) {
			swprintf(b1, 16, L"%02d", h);
			txt(F_XS, b1, x - 10, hb0 + 8, 34, 20, C_, MUTE);
		}
	}
}

// ---- side panel ----
// Drawn beside the page when the window is wide (see WIDE_AT), in the column PX .. PX + PWD.

static void stats_at(float x, float y, wchar_t n[][24], wchar_t l[][48], int k)
{
	for (int i = 0; i < k; i++) {
		float w1 = tw(F_NUM, n[i]);
		float w2 = tw(F_S, l[i]);
		float w = w1 > w2 ? w1 : w2;
		txt(F_NUM, n[i], x, y, w + 4, 38, L_, INK);
		txt(F_S, l[i], x, y + 38, w + 4, 20, L_, MUTE);
		x += w + 40;
	}
}

// "+46m", "−1h 05m"
static void sdur(wchar_t *o, double sec)
{
	wchar_t b[16];
	dur(b, fabs(sec));
	swprintf(o, 24, L"%lc%ls", sec >= 0 ? L'+' : 0x2212, b);
}

// "338h" from ten hours up, else "7h 24m"
static void hours(wchar_t *o, double sec)
{
	if (sec >= 10 * 3600) {
		swprintf(o, 24, L"%dh", (int)(sec / 3600 + 0.5));
	} else {
		dur(o, sec);
	}
}

static int pct(double v, double sum)
{
	return sum > 0 ? (int)(v * 100 / sum + 0.5) : 0;
}

// Kinds on the sequential ramp, Work the strongest: they are four, and only ever side by side.
static unsigned kcol(int c)
{
	return HK[4 - c];
}

// One 100% bar by kind.
static void kind_bar(float x, float y, float w, float h, const double *v, const wchar_t *who)
{
	double sum = 0;
	int ns = 0;
	for (int c = 0; c < NK; c++) {
		sum += v[c];
		ns += v[c] > 0;
	}
	ID2D1Geometry *g = clip(x, y, w, h, 4);
	if (sum <= 0) {
		fill(x, y, w, h, 0, HK[0]);
	} else {
		float avail = w - 2.0f * (ns - 1), sx = x;
		for (int c = 0; c < NK; c++) {
			if (v[c] <= 0) {
				continue;
			}
			float sw = avail * (float)(v[c] / sum);
			fill(sx, y, sw, h, 0, kcol(c));
			wchar_t b[16], t[80];
			dur(b, v[c]);
			swprintf(t, 80, L"%ls  \x00B7  %ls, %d%% (%ls)", who, CATN[c], pct(v[c], sum), b);
			add_tip(sx, y, sw + 2, h, t);
			sx += sw + 2;
		}
	}
	unclip(g);
}

// A polyline, solid or dashed.
static void poly(const D2D1_POINT_2F *p, int n, unsigned col, float w, bool dash)
{
	if (n < 2) {
		return;
	}
	ID2D1PathGeometry *g;
	if (FAILED(d2->CreatePathGeometry(&g))) {
		return;
	}
	ID2D1GeometrySink *s;
	if (SUCCEEDED(g->Open(&s))) {
		s->BeginFigure(p[0], D2D1_FIGURE_BEGIN_HOLLOW);
		s->AddLines(p + 1, n - 1);
		s->EndFigure(D2D1_FIGURE_END_OPEN);
		s->Close();
		s->Release();
		br->SetColor(D2D1::ColorF(col));
		rt->DrawGeometry(g, br, w, dash ? sdash : ss);
	}
	g->Release();
}

// A progress ring: a track, and an arc from twelve o'clock for the share f (full from 1 on).
static void ring(float cx, float cy, float r, float w, double f, unsigned col)
{
	br->SetColor(D2D1::ColorF(LINE2));
	rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), br, w);
	if (f <= 0) {
		return;
	}
	br->SetColor(D2D1::ColorF(col));
	if (f >= 1) {
		rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), br, w);
		return;
	}
	float a = (float)(f * 2 * 3.14159265);
	ID2D1PathGeometry *g;
	if (FAILED(d2->CreatePathGeometry(&g))) {
		return;
	}
	ID2D1GeometrySink *s;
	if (SUCCEEDED(g->Open(&s))) {
		s->BeginFigure(D2D1::Point2F(cx, cy - r), D2D1_FIGURE_BEGIN_HOLLOW);
		s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r * sinf(a), cy - r * cosf(a)), D2D1::SizeF(r, r), 0,
			D2D1_SWEEP_DIRECTION_CLOCKWISE, f > 0.5 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
		s->EndFigure(D2D1_FIGURE_END_OPEN);
		s->Close();
		s->Release();
		rt->DrawGeometry(g, br, w, ss);
	}
	g->Release();
}

// Panel rows: name, value on the right, a bar in the app's colour; right-click for its menu.
static void panel_rows(float y, const int *a, const double *v, int n, double vmax, bool count, float pitch)
{
	wchar_t b[24];
	for (int i = 0; i < n; i++) {
		float yy = y + i * pitch;
		txt(F_BODY, apps[a[i]].name, PX, yy, PWD - 120, 20, L_, INK);
		if (count) {
			swprintf(b, 24, v[i] == 1 ? L"once" : L"%d times", (int)v[i]);
		} else {
			dur(b, v[i]);
		}
		txt(F_BODYB, b, PX + PWD - 120, yy, 120, 20, R_, INK);
		float bw = vmax > 0 ? (float)(PWD * v[i] / vmax) : 0;
		fill(PX, yy + 26, bw < 6 ? 6 : bw, 4, 2, bcol(bucket(a[i])));
		add_hit(PX, yy - 4, PWD, pitch, APP_HIT + a[i]);
	}
}

// What a limit is on: an app or site's name, or "Media, any app".
static void limit_name(const char *key, wchar_t *o)
{
	if (strncmp(key, "kind:", 5) == 0) {
		int c = atoi(key + 5);
		swprintf(o, 48, L"%ls, any app", CATN[c >= 0 && c < NK ? c : 0]);
		return;
	}
	for (int i = 0; i < na; i++) {
		if (strcmp(apps[i].key, key) == 0) {
			wcscpy_s(o, 48, apps[i].name);
			return;
		}
	}
	wchar_t nm[32];
	app_name(key, key, (int)strlen(key), false, nm);
	wcscpy_s(o, 48, nm);
}

// A limit's colour: its app's, its kind's, or the accent for an app not in the period.
static unsigned limit_col(int i)
{
	if (strncmp(pl[i].key, "kind:", 5) == 0) {
		return kcol(atoi(pl[i].key + 5) & 3);
	}
	for (int a = 0; a < na; a++) {
		if (strcmp(apps[a].key, pl[i].key) == 0) {
			return bcol(bucket(a));
		}
	}
	return ACC;
}

static double cum_at(const double *c, double h)
{
	if (h <= 0) {
		return 0;
	}
	if (h >= 24) {
		return c[24];
	}
	int i = (int)h;
	return c[i] + (c[i + 1] - c[i]) * (h - i);
}

// Today: pace against a usual such weekday, focus, limits, sites.
static void panel_today(void)
{
	wchar_t sub[120], n[3][24], l[3][48], b1[24], b2[24], t[96];
	const wchar_t *wdn = DAYL[dwday];
	bool live = doff == 0;
	double nh = 24; // now, in the day's clock hours: hour h runs hb[h] to hb[h + 1]
	if (live) {
		time_t nw = time(NULL);
		nh = nw < hb[0] ? 0 : 24;
		for (int h = 0; h < 24 && nw >= hb[0]; h++) {
			if (nw < hb[h + 1]) {
				nh = h + (double)(nw - hb[h]) / (double)(hb[h + 1] - hb[h]);
				break;
			}
		}
	}
	// today's total now: the whole current hour, since none of it is still to come; a usual day
	// is spread across its hours, so it is read part way
	double tn = live && nh < 24 ? pace_t[(int)nh + 1] : cum_at(pace_t, nh), un = cum_at(pace_u, nh);

	// pace
	float y = 112;
	if (pace_n == 0) {
		swprintf(sub, 120, L"%ls so far. Earlier %lss show up here to compare with.", live ? L"Today" : L"That day", wdn);
	} else {
		swprintf(sub, 120, L"%ls against a usual %ls, the average of the last %d", live ? L"Today so far" : L"That day", wdn,
			pace_n);
	}
	head(PX, y, L"Pace", sub);
	if (pace_n == 0) {
		dur(n[0], tn);
		wcscpy_s(l[0], 48, live ? L"so far today" : L"that day");
		stats_at(PX, y + 64, n, l, 1);
	} else {
		double d = tn - un;
		sdur(n[0], d);
		if (live) {
			tm x = now_tm();
			swprintf(l[0], 48, L"%ls a usual %ls at %02d:%02d", d >= 0 ? L"ahead of" : L"behind", wdn, x.tm_hour, x.tm_min);
		} else {
			swprintf(l[0], 48, L"%ls a usual %ls", d >= 0 ? L"more than" : L"less than", wdn);
		}
		dur(n[1], pace_u[24]);
		swprintf(l[1], 48, L"a usual %ls in all", wdn);
		stats_at(PX, y + 64, n, l, 2);
	}
	const float T = y + 150, B = y + 312, L = PX, R = PX + 430;
	int h0 = 6;
	for (int h = 0; h < 6; h++) {
		if (pace_t[h + 1] > 0 || pace_u[h + 1] > 30) {
			h0 = h / 3 * 3;
			break;
		}
	}
	double vmax = pace_t[24] > pace_u[24] ? pace_t[24] : pace_u[24];
	double step = vmax <= 3 * 3600 ? 3600 : vmax <= 8 * 3600 ? 7200 : 4 * 3600;
	double top = ceil(vmax / step) * step;
	if (top < step) {
		top = step;
	}
	float kx = (R - L) / (24 - h0), ky = (float)((B - T) / top);
#define PXX(h) (L + ((float)(h) - h0) * kx)
#define PXY(v) (B - (float)(v) * ky)
	for (double v = step; v <= top + 1; v += step) {
		fill(L, PXY(v), R - L, 1, 0, LINE2);
		swprintf(b1, 24, L"%dh", (int)(v / 3600 + 0.5));
		txt(F_XS, b1, R + 6, PXY(v) - 10, 40, 20, L_, MUTE);
	}
	fill(L, B, R - L, 1, 0, LINE);
	D2D1_POINT_2F pt[27];
	int np = 0;
	if (pace_n > 0) {
		for (int h = h0; h <= 24; h++) {
			pt[np++] = D2D1::Point2F(PXX(h), PXY(pace_u[h]));
		}
		poly(pt, np, DIM, 2, true);
	}
	np = 0;
	for (int h = h0; h <= (int)nh && h <= 24; h++) {
		pt[np++] = D2D1::Point2F(PXX(h), PXY(pace_t[h]));
	}
	if (nh > (int)nh) {
		pt[np++] = D2D1::Point2F(PXX(nh), PXY(tn));
	}
	poly(pt, np, INK, 2.5f, false);
	float nx = PXX(nh), ny = PXY(tn);
	if (live) {
		for (float yy = T; yy < B; yy += 5) { // dotted: now
			fill(nx - 0.5f, yy, 1, 2, 0, ACC);
		}
	}
	dot(nx, ny, 6, BG);
	dot(nx, ny, 4.5f, INK);
	dur(b1, tn);
	swprintf(t, 96, live ? L"Today %ls" : L"That day %ls", b1);
	float w = tw(F_SB, t);
	float lx = nx - 10 - w;
	if (lx < L) {
		lx = nx + 10;
	}
	txt(F_SB, t, lx, ny - 26, w + 4, 20, L_, INK);
	if (pace_n > 0) {
		dur(b1, pace_u[24]);
		swprintf(t, 96, L"Usual full day %ls", b1);
		float fw = tw(F_S, t), uy0 = PXY(pace_u[24]);
		auto taken = [&](float y) { // the Today label or the now dot is where this label would go
			bool lab = lx < R && lx + w + 4 > R - fw && ny - 26 < y + 20 && ny - 6 > y;
			bool dt = nx + 6 > R - fw && nx - 6 < R && ny + 6 > y && ny - 6 < y + 20;
			return lab || dt;
		};
		float fr = R, fy = uy0 - 22; // its right edge and top: above the line, clear of the chart's lines
		if (taken(fy)) {
			fy = uy0 + 4; // below the line instead
		}
		if (taken(fy) && lx - 14 - fw > L) {
			fr = lx - 14; // both taken: on the Today label's row, to its left, where the chart is empty
			fy = ny - 26;
		}
		txt(F_S, t, fr - 240, fy, 240, 20, R_, MUTE);
		if (live && nh < 23) {
			dur(b1, un);
			swprintf(t, 96, L"Usual %ls by now %ls", wdn, b1);
			float uy = PXY(un) + 6;
			if (fabsf(uy - fy) < 20) {
				uy = fy + 20;
			}
			w = tw(F_S, t);
			float ux = nx + 8;
			if (ux + w > R - 4) {
				ux = R - 4 - w;
			}
			txt(F_S, t, ux, uy, w + 4, 20, L_, MUTE);
		}
	}
	for (int h = h0; h < 24; h++) {
		if (live && h > nh) {
			break;
		}
		dur(b1, pace_t[h + 1]);
		if (pace_n > 0) {
			dur(b2, pace_u[h + 1]);
			swprintf(t, 96, L"By %02d:00  \x00B7  %ls, a usual %ls %ls", (h + 1) % 24, b1, wdn, b2);
		} else {
			swprintf(t, 96, L"By %02d:00  \x00B7  %ls", (h + 1) % 24, b1);
		}
		add_tip(PXX(h), T, kx, B - T, t);
	}
	for (int h = h0; h <= 24; h += 3) {
		swprintf(b1, 24, L"%02d", h);
		txt(F_XS, b1, h == h0 ? PXX(h) : PXX(h) - 20, B + 8, 40, 20, h == h0 ? L_ : C_, MUTE);
	}
#undef PXX
#undef PXY

	// focus
	y = 478;
	head(PX, y, L"Focus", L"Stretches of 25 minutes or more in one app or site");
	swprintf(n[0], 24, L"%d", ndeep);
	wcscpy_s(l[0], 48, ndeep == 1 ? L"focus stretch" : L"focus stretches");
	dur(n[1], deep_s);
	wcscpy_s(l[1], 48, L"in focus");
	swprintf(n[2], 24, L"%d", dswitch);
	wcscpy_s(l[2], 48, dswitch == 1 ? L"switch" : L"switches");
	stats_at(PX, y + 56, n, l, 3);
	float sy = y + 140;
	fill(PX, sy + 7, PWD, 2, 0, LINE2);
	if (tot > 0) {
		int a0 = tm_of((time_t)dfirst).tm_hour, a1 = tm_of((time_t)(dlast - 1)).tm_hour + 1;
		while (a1 - a0 < 4) {
			if (a1 < 24) {
				a1++;
			} else {
				a0--;
			}
		}
		float k = PWD / (float)(hb[a1] - hb[a0]);
		for (int i = 0; i < ndeep; i++) {
			float x = PX + (deep[i].st - hb[a0]) * k;
			float bw = (deep[i].en - deep[i].st) * k - 2;
			fill(x, sy, bw < 4 ? 4 : bw, 16, 4, bcol(bucket(deep[i].a)));
			hm(b1, deep[i].st);
			hm(b2, deep[i].en);
			wchar_t d[16];
			dur(d, (double)(deep[i].en - deep[i].st));
			swprintf(t, 96, L"%ls  \x00B7  %ls to %ls, %ls", apps[deep[i].a].name, b1, b2, d);
			add_tip(x, sy - 4, bw + 2, 24, t);
		}
		int st = a1 - a0 <= 6 ? 1 : a1 - a0 <= 12 ? 2 : 3;
		for (int h = a0; h < a1; h += st) {
			float x = PX + (hb[h] - hb[a0]) * k;
			swprintf(b1, 24, L"%02d:00", h);
			txt(F_XS, b1, h == a0 ? x : x - 30, sy + 24, 60, 20, h == a0 ? L_ : C_, MUTE);
		}
		if (ndeep == 0) {
			txt(F_S, live ? L"No stretch that long yet today." : L"No stretch that long that day.", PX, sy - 24, PWD, 20, L_,
				DIM);
		}
	}

	// limits, when any are set
	y = 690;
	if (npl > 0) {
		head(PX, y, L"Limits", live ? L"Today against the daily limits you set" : L"That day against the daily limits you set");
		int shown = npl < 4 ? npl : 4;
		for (int i = 0; i < shown; i++) {
			float cx = PX + 24 + (i % 2) * 260, cy = y + 84 + (i / 2) * 58;
			double lim = pl[i].v * 60.0;
			ring(cx, cy, 19, 5, lim > 0 ? lim_use[i] / lim : 0, limit_col(i));
			wchar_t nm[48];
			limit_name(pl[i].key, nm);
			txt(F_SB, nm, cx + 32, cy - 21, 200, 20, L_, INK);
			dur(b1, lim_use[i]);
			dur(b2, lim);
			bool over = lim_use[i] > lim;
			wchar_t b3[16];
			dur(b3, fabs(lim - lim_use[i]));
			swprintf(t, 96, over ? L"%ls of %ls, over by %ls" : L"%ls of %ls, %ls left", b1, b2, b3);
			txt(over ? F_SB : F_S, t, cx + 32, cy - 1, 220, 20, L_, over ? ACC : MUTE);
			swprintf(t, 96, L"%ls  \x00B7  %ls of a %ls limit", nm, b1, b2);
			add_tip(cx - 24, cy - 24, 250, 48, t);
		}
		y += 58 + ((shown + 1) / 2) * 58 + 14;
		if (npl > shown) {
			swprintf(t, 96, L"and %d more limits", npl - shown);
			more_link(t, PX, y - 24, 6); // opens the Limits list
		}
	}

	// sites
	int sa[16];
	double sv[16];
	int ns = 0, nall = 0;
	double rest = 0;
	int fit = (int)((960 - (y + 68)) / 36);
	if (fit > 16) {
		fit = 16;
	}
	if (fit < 1) {
		return; // the limits took the room; the page's own list has the sites too
	}
	for (int j = 0; j < nord; j++) {
		if (apps[ord[j]].key[0] == '/') {
			nall++;
			if (ns < fit) {
				sa[ns] = ord[j];
				sv[ns++] = apps[ord[j]].v;
			} else {
				rest += apps[ord[j]].v;
			}
		}
	}
	if (nall > fit && ns > 0) { // the last row tells the rest
		ns--;
		rest += sv[ns];
	}
	if (nall == 0) {
		head(PX, y, live ? L"Sites today" : L"Sites that day", L"None recorded. Sites show up once the browser extension runs.");
		return;
	}
	double bt = site_s;
	for (int k = 0; k < ndbrow; k++) {
		for (int j = 0; j < na; j++) {
			if (strcmp(apps[j].key, dbrow[k]) == 0) {
				bt += apps[j].v;
			}
		}
	}
	dur(b1, bt);
	if (ndbrow == 1) {
		wchar_t nm[48];
		limit_name(dbrow[0], nm);
		swprintf(sub, 120, L"%ls's %ls, by the site on screen", nm, b1);
	} else {
		swprintf(sub, 120, L"%ls in browsers, by the site on screen", b1);
	}
	head(PX, y, live ? L"Sites today" : L"Sites that day", sub);
	panel_rows(y + 68, sa, sv, ns, sv[0], false, 36);
	if (nall > ns) {
		dur(b1, rest);
		swprintf(t, 96, L"and %d more sites, %ls together", nall - ns, b1);
		more_link(t, PX, y + 68 + ns * 36, MORE_HIT + 50 + ns);
	}
}

// Weekly review: what kind of week, focus and switching.
static void panel_week(void)
{
	wchar_t sub[120], n[2][24], l[2][48], b1[24], b2[24], t[120];
	if (!phave) {
		wcscpy_s(sub, 120, off == 0 ? L"Share by kind this week" : L"Share by kind that week");
	} else if (off == 0) {
		wcscpy_s(sub, 120, L"Share by kind, against this time last week");
	} else {
		wcscpy_s(sub, 120, L"Share by kind, against the week before");
	}
	head(PX, 112, off == 0 ? L"What kind of week" : L"What kind of week it was", sub);
	double t1 = 0, t0 = 0;
	for (int c = 0; c < NK; c++) {
		t1 += kw[1][c];
		t0 += kw[0][c];
	}
	dur(b1, t1);
	swprintf(t, 120, off == 0 ? L"This week %ls" : L"That week %ls", b1);
	txt(F_S, t, PX, 176, PWD, 20, L_, MUTE);
	kind_bar(PX, 198, PWD, 22, kw[1], off == 0 ? L"This week" : L"That week");
	if (phave) {
		dur(b1, t0);
		swprintf(t, 120, off == 0 ? L"This time last week %ls" : L"The week before %ls", b1);
		txt(F_S, t, PX, 234, PWD, 20, L_, MUTE);
		kind_bar(PX, 256, PWD, 22, kw[0], off == 0 ? L"This time last week" : L"The week before");
	} else {
		txt(F_S,
			began_in(pb[0], pb[7]) ? L"Dwell started recording partway through the week before."
								   : L"Nothing recorded the week before.",
			PX, 234, PWD, 20, L_, DIM);
	}
	const float c1 = PX + 300, c0 = PX + 400, hy = 298;
	txt(F_XS, L"Kind", PX, hy, 100, 18, L_, MUTE);
	txt(F_XS, off == 0 ? L"This week" : L"That week", c1 - 100, hy, 100, 18, R_, MUTE);
	if (phave) {
		txt(F_XS, off == 0 ? L"Last week" : L"Before", c0 - 100, hy, 100, 18, R_, MUTE);
		txt(F_XS, L"Change", PX + PWD - 100, hy, 100, 18, R_, MUTE);
	}
	fill(PX, hy + 22, PWD, 1, 0, LINE);
	for (int c = 0; c < NK; c++) {
		float ry = hy + 24 + c * 33;
		fill(PX, ry + 11, 10, 10, 2, kcol(c));
		txt(F_BODY, CATN[c], PX + 18, ry + 6, 150, 20, L_, INK);
		int p1 = pct(kw[1][c], t1), p0 = pct(kw[0][c], t0);
		swprintf(b1, 24, t1 > 0 ? L"%d%%" : L"\x2013", p1);
		txt(F_BODY, b1, c1 - 100, ry + 6, 100, 20, R_, INK);
		if (phave) {
			swprintf(b1, 24, t0 > 0 ? L"%d%%" : L"\x2013", p0);
			txt(F_BODY, b1, c0 - 100, ry + 6, 100, 20, R_, INK);
		}
		if (phave && t1 > 0 && t0 > 0) {
			int d = p1 - p0;
			swprintf(b1, 24, d == 0 ? L"0 pts" : L"%lc%d pts", d > 0 ? L'+' : 0x2212, abs(d));
			txt(d ? F_BODYB : F_BODY, b1, PX + PWD - 100, ry + 6, 100, 20, R_, INK);
		}
		if (c < NK - 1) {
			fill(PX, ry + 32, PWD, 1, 0, LINE2);
		}
	}

	// focus and switching
	float y = 490;
	head(PX, y, L"Focus and switching", L"Time in stretches of 25 minutes or more, each day");
	double f1 = 0, f0 = 0;
	int s1 = 0, s0 = 0;
	for (int i = 0; i < nd; i++) {
		f1 += wfoc[1][i];
		f0 += wfoc[0][i];
		s1 += wsw[1][i];
		s0 += wsw[0][i];
	}
	dur(n[0], f1);
	if (phave && (f0 > 0 || f1 > 0)) {
		if (fabs(f1 - f0) < 60) {
			swprintf(l[0], 48, L"in focus, as much as %ls", off == 0 ? L"last week" : L"the week before");
		} else {
			sdur(b1, f1 - f0);
			swprintf(l[0], 48, L"in focus, %ls on %ls", b1, off == 0 ? L"last week" : L"the week before");
		}
	} else {
		wcscpy_s(l[0], 48, L"in focus");
	}
	swprintf(n[1], 24, L"%d", s1);
	if (phave) {
		swprintf(l[1], 48, L"switches, %lc%d on %ls", s1 >= s0 ? L'+' : 0x2212, abs(s1 - s0),
			off == 0 ? L"last week" : L"before");
	} else {
		wcscpy_s(l[1], 48, L"switches");
	}
	stats_at(PX, y + 56, n, l, 2);
	const float base = 746, top = 636, slot = PWD / 7;
	double fmax = 3600;
	for (int w = 0; w < 2; w++) {
		for (int i = 0; i < 7; i++) {
			if (wfoc[w][i] > fmax) {
				fmax = wfoc[w][i];
			}
		}
	}
	float k = (float)((base - top) / fmax);
	fill(PX, base, PWD, 1, 0, LINE);
	for (int i = 0; i < 7; i++) {
		float cx = PX + slot * i + slot / 2;
		float g = (float)wfoc[0][i] * k, h = (float)wfoc[1][i] * k;
		if (g > 0) {
			br->SetColor(D2D1::ColorF(DIM));
			rt->DrawRectangle(D2D1::RectF(cx - 16, base - g, cx + 16, base), br, 1.2f, sdash);
		}
		bool have = i < nd;
		if (have && h > 0) {
			fill(cx - 12, base - h, 24, h, 3, INK);
			dur(b1, wfoc[1][i]);
			txt(F_XS, b1, cx - 40, base - (h > g ? h : g) - 20, 80, 18, C_, INK);
		}
		txt(F_S, DAYN[i], cx - 30, base + 6, 60, 20, C_, MUTE);
		if (have) {
			swprintf(b1, 24, L"%d", wsw[1][i]);
		} else {
			wcscpy_s(b1, 24, L"\x2013");
		}
		txt(F_BODYB, b1, cx - 30, 800, 60, 20, C_, have ? INK : DIM);
		dur(b1, wfoc[1][i]);
		dur(b2, wfoc[0][i]);
		if (!phave) {
			if (have) {
				swprintf(t, 120, L"%ls  \x00B7  %ls in focus, %d switches", DAYN[i], b1, wsw[1][i]);
			} else {
				swprintf(t, 120, L"%ls  \x00B7  not yet", DAYN[i]);
			}
		} else if (have) {
			swprintf(t, 120, L"%ls  \x00B7  %ls in focus, %d switches; the week before%ls %ls, %d", DAYN[i], b1, wsw[1][i],
				off == 0 && i == nd - 1 ? L" by this time" : L"", b2, wsw[0][i]);
		} else {
			swprintf(t, 120, L"%ls  \x00B7  not yet; the week before %ls in focus, %d switches", DAYN[i], b2, wsw[0][i]);
		}
		add_tip(cx - slot / 2, top - 20, slot, 190, t);
	}
	txt(F_S, L"Switches", PX, 778, 200, 20, L_, MUTE);
	fill(PX, 840, 11, 11, 2, INK);
	txt(F_S, off == 0 ? L"This week" : L"That week", PX + 17, 835, 120, 20, L_, MUTE);
	if (!phave) { // no outlines to explain
		return;
	}
	float lx = PX + 17 + tw(F_S, off == 0 ? L"This week" : L"That week") + 22;
	br->SetColor(D2D1::ColorF(DIM));
	rt->DrawRectangle(D2D1::RectF(lx + 0.5f, 840.5f, lx + 11, 851), br, 1, sdash);
	txt(F_S, L"Same day the week before", lx + 17, 835, 220, 20, L_, MUTE);
}

// Apps: the app picked in the table.
static void panel_apps(void)
{
	wchar_t sub[160], n[3][24], l[3][48], b1[24], t[96];
	if (drill < 0) {
		head(PX, 112, L"Pick an app", L"Click an app in the table to see it here.");
		return;
	}
	app *a = &apps[drill];
	unsigned col = bcol(bucket(drill));
	fill(PX, 126, 14, 14, 3, col);
	txt(F_NUM, a->name, PX + 24, 112, PWD - 24, 42, L_, INK);
	wchar_t fs[40] = L"";
	if (dr_first > 0) {
		tm f = tm_of((time_t)dr_first);
		swprintf(fs, 40, L" \x00B7 first seen %d %.3ls %d", f.tm_mday, MON[f.tm_mon], f.tm_year + 1900);
	}
	swprintf(sub, 160, L"%ls%ls \x00B7 click any app on the left to switch", CATN[a->cat], fs);
	txt(F_BODY, sub, PX, 162, PWD, 20, L_, MUTE);
	hours(n[0], dr_tot);
	wcscpy_s(l[0], 48, L"in the last 8 weeks");
	swprintf(n[1], 24, L"%d", dr_days);
	wcscpy_s(l[1], 48, dr_days == 1 ? L"day used" : L"days used");
	dur(n[2], dr_med);
	wcscpy_s(l[2], 48, L"typical stretch");
	stats_at(PX, 198, n, l, 3);

	// when in the day
	int pk = 0;
	for (int h = 1; h < 24; h++) {
		if (dr_hist[h] > dr_hist[pk]) {
			pk = h;
		}
	}
	dur(b1, dr_hist[pk]);
	swprintf(sub, 160, L"Minutes in each hour on an average day of use, busiest %02d:00 with %ls", pk, b1);
	head(PX, 292, L"When in the day", sub);
	const float hb0 = 452, ht = 372, hs = PWD / 24;
	float k = dr_hist[pk] > 0 ? (float)((hb0 - ht) / dr_hist[pk]) : 0;
	fill(PX, hb0, PWD, 1, 0, LINE);
	for (int h = 0; h < 24; h++) {
		float x = PX + h * hs + (hs - 15) / 2;
		float bh = (float)dr_hist[h] * k;
		if (bh <= 0) {
			fill(x, hb0 - 2, 15, 2, 0, LINE2);
		} else {
			fill(x, hb0 - bh, 15, bh, 2, col);
			dur(b1, dr_hist[h]);
			swprintf(t, 96, L"%02d:00 to %02d:00  \x00B7  %ls on an average day of use", h, (h + 1) % 24, b1);
			add_tip(PX + h * hs, ht, hs, hb0 - ht, t);
		}
		if (h % 3 == 0) {
			swprintf(b1, 24, L"%02d", h);
			txt(F_XS, b1, x - 10, hb0 + 8, 34, 20, C_, MUTE);
		}
	}

	// week by week
	head(PX, 504, L"Week by week", L"Hours in each of the last 8 weeks");
	const float wb0 = 658, wt = 592, ws = PWD / 8;
	double wmax = 1;
	for (int i = 0; i < 8; i++) {
		if (dr_week[i] > wmax) {
			wmax = dr_week[i];
		}
	}
	fill(PX, wb0, PWD, 1, 0, LINE);
	for (int i = 0; i < 8; i++) {
		float x = PX + i * ws + (ws - 36) / 2;
		float bh = (float)(dr_week[i] / wmax * (wb0 - wt));
		if (bh <= 0) {
			fill(x, wb0 - 2, 36, 2, 0, LINE2);
		} else {
			fill(x, wb0 - bh, 36, bh, 3, col);
			if (dr_week[i] >= 3570) { // from what dur would call "1h 00m"
				swprintf(b1, 24, L"%dh", (int)(dr_week[i] / 3600 + 0.5));
			} else {
				dur(b1, dr_week[i]);
			}
			txt(F_XS, b1, x - 12, wb0 - bh - 18, 60, 18, C_, INK);
		}
		tm w = tm_of(dwb[i]);
		if (i == 7 && off == 0) {
			wcscpy_s(b1, 24, L"this wk");
		} else {
			swprintf(b1, 24, L"%d %.3ls", w.tm_mday, MON[w.tm_mon]);
		}
		txt(F_XS, b1, x - 12, wb0 + 8, 60, 18, C_, MUTE);
		wchar_t d[16];
		dur(d, dr_week[i]);
		swprintf(t, 96, L"Week of %d %.3ls  \x00B7  %ls", w.tm_mday, MON[w.tm_mon], d);
		add_tip(PX + i * ws, wt - 20, ws, wb0 - wt + 20, t);
	}

	// where it comes from, or for a browser its sites
	if (dr_browser) {
		head(PX, 710, L"Its sites", L"Time on each site in it, the last 8 weeks");
	} else {
		swprintf(sub, 160, L"The app you were in just before switching to %ls", a->name);
		head(PX, 710, L"Usually comes after", sub);
	}
	if (ndr_list == 0) {
		txt(F_BODY, dr_browser ? L"No sites recorded in it." : L"No switches into it yet.", PX, 778, PWD, 20, L_, DIM);
	} else {
		panel_rows(778, dr_list, dr_lv, ndr_list, dr_lv[0], !dr_browser, 36);
	}
}

// Year: weekday by hour, and records.
static void panel_year(void)
{
	wchar_t sub[120], b1[24], t[96];
	swprintf(sub, 120, L"When you are at the computer, by weekday and hour, %d%ls", yyr + 1900, yoff == 0 ? L" so far" : L"");
	head(PX, 112, L"Your weekly rhythm", sub);
	const float gx = PX + 42, gy = 180, gap = 3, pitch = 20, cell = 17;
	float cw = (PWD - 42 - 23 * gap) / 24;
	double m = 0;
	for (int w = 0; w < 7; w++) {
		for (int h = 0; h < 24; h++) {
			double v = rhy_n[w] ? rhy[w][h] / rhy_n[w] : 0;
			if (v > m) {
				m = v;
			}
		}
	}
	for (int w = 0; w < 7; w++) {
		txt(F_XS, DAYN[w], PX, gy + w * pitch - 1, 40, 18, L_, MUTE);
		for (int h = 0; h < 24; h++) {
			double v = rhy_n[w] ? rhy[w][h] / rhy_n[w] : 0;
			int lv = v <= 0 || m <= 0 ? 0 : 1 + (int)(v / m * 3.999);
			float x = gx + h * (cw + gap), y = gy + w * pitch;
			fill(x, y, cw, cell, 3, HK[lv > 4 ? 4 : lv]);
			dur(b1, v);
			swprintf(t, 96, L"%lss, %02d:00 to %02d:00  \x00B7  %ls on average", DAYL[w], h, (h + 1) % 24, b1);
			add_tip(x - gap / 2, y - (pitch - cell) / 2, cw + gap, pitch, t);
		}
	}
	for (int h = 0; h < 24; h += 3) {
		swprintf(b1, 24, L"%02d", h);
		txt(F_XS, b1, gx + h * (cw + gap) - 2, gy + 7 * pitch + 2, 40, 18, L_, MUTE);
	}
	float lx = PX;
	txt(F_XS, L"Less", lx, gy + 7 * pitch + 28, 40, 18, L_, MUTE);
	lx += tw(F_XS, L"Less") + 6;
	for (int i = 0; i < 5; i++) {
		fill(lx + i * 20, gy + 7 * pitch + 31, 14, 14, 3, HK[i]);
	}
	txt(F_XS, L"More", lx + 100 + 2, gy + 7 * pitch + 28, 40, 18, L_, MUTE);

	swprintf(b1, 24, L"Records of %d", yyr + 1900);
	head(PX, 392, b1, yoff == 0 ? L"The year at its extremes, so far" : L"The year at its extremes");
	if (tot <= 0) {
		swprintf(t, 96, L"Nothing recorded in %d.", yyr + 1900);
		txt(F_BODY, t, PX, 458, PWD, 20, L_, DIM);
		return;
	}
	wchar_t v[6][24], ti[6][32], s[6][48];
	tm d;
	dur(v[0], (double)(rec_long.en - rec_long.st));
	wcscpy_s(ti[0], 32, L"Longest stretch");
	d = tm_of((time_t)rec_long.st);
	swprintf(s[0], 48, L"%ls, %d %.3ls", rec_long.a >= 0 ? apps[rec_long.a].name : L"", d.tm_mday, MON[d.tm_mon]);
	swprintf(v[1], 24, L"%d", rec_sw);
	wcscpy_s(ti[1], 32, L"Most switches");
	d = tm_of(rec_sw_day);
	swprintf(s[1], 48, L"in one day, %d %.3ls", d.tm_mday, MON[d.tm_mon]);
	swprintf(v[2], 24, L"%d", rec_apps);
	wcscpy_s(ti[2], 32, L"Most apps in a day");
	d = tm_of(rec_apps_day);
	swprintf(s[2], 48, L"apps and sites, %d %.3ls", d.tm_mday, MON[d.tm_mon]);
	swprintf(v[3], 24, L"%02d:%02d", rec_early / 3600, rec_early / 60 % 60);
	wcscpy_s(ti[3], 32, L"Earliest start");
	d = tm_of(rec_early_day);
	swprintf(s[3], 48, L"first activity, %d %.3ls", d.tm_mday, MON[d.tm_mon]);
	if (rec_late >= 86400 - 30) {
		wcscpy_s(v[4], 24, L"24:00");
	} else {
		swprintf(v[4], 24, L"%02d:%02d", rec_late / 3600, rec_late / 60 % 60);
	}
	wcscpy_s(ti[4], 32, L"Latest finish");
	d = tm_of(rec_late_day);
	swprintf(s[4], 48, L"last activity, %d %.3ls", d.tm_mday, MON[d.tm_mon]);
	dur(v[5], rec_wd);
	wcscpy_s(ti[5], 32, L"Average weekday");
	if (rec_nwe) {
		dur(b1, rec_we);
		swprintf(s[5], 48, L"weekends %ls", b1);
	} else {
		wcscpy_s(s[5], 48, L"no weekend days yet");
	}
	const float tw2 = (PWD - 14) / 2, th = 106;
	for (int i = 0; i < 6; i++) {
		float x = PX + (i % 2) * (tw2 + 14), y = 458 + (i / 2) * (th + 13);
		fill(x, y, tw2, th, 8, PANEL);
		frame(x, y, tw2, th, 8, LINE, 1);
		txt(F_NUM, v[i], x + 16, y + 12, tw2 - 32, 40, L_, INK);
		txt(F_SB, ti[i], x + 16, y + 56, tw2 - 32, 20, L_, INK);
		txt(F_S, s[i], x + 16, y + 77, tw2 - 32, 20, L_, MUTE);
	}
}

// Range: against the same number of days before, and by kind.
static void panel_range(void)
{
	wchar_t sub[120], ttl[64], n[2][24], l[2][48], b1[24], b2[24], t[120];
	tm a = tm_of(pv0), z = tm_of(add_days(rdb[0], -1));
	if (rn == 1) {
		wcscpy_s(ttl, 64, L"Against the day before");
		swprintf(sub, 120, L"%ls %d %ls, app by app", DAYL[(a.tm_wday + 6) % 7], a.tm_mday, MON[a.tm_mon]);
	} else {
		swprintf(ttl, 64, L"Against the %d days before", rn);
		swprintf(sub, 120, L"%d %.3ls to %d %.3ls %d, app by app", a.tm_mday, MON[a.tm_mon], z.tm_mday, MON[z.tm_mon],
			z.tm_year + 1900);
	}
	head(PX, 112, ttl, sub);
	if (!rhave) {
		txt(F_BODY,
			began_in(pv0, rdb[0]) ? L"Dwell started recording partway through the days before."
			: rn == 1			   ? L"Nothing recorded the day before."
								   : L"Nothing recorded in the days before.",
			PX, 180, PWD, 20, L_, DIM);
	} else {
		bool cut = pv1 < rdb[0];
		sdur(n[0], tot - rprev);
		if (rn == 1) {
			wcscpy_s(l[0], 48, cut ? L"than the day before, by this time" : L"than the day before");
		} else {
			swprintf(l[0], 48, cut ? L"than the %d days before, by this time" : L"than the %d days before", rn);
		}
		hours(b1, rprev);
		hours(b2, tot);
		swprintf(n[1], 24, L"%ls \x2192 %ls", b1, b2);
		wcscpy_s(l[1], 48, L"before, then now");
		stats_at(PX, 176, n, l, 2);
		const float cx = PX + 310, half = 130, ry = 258, rp = 34;
		double dmax = 60;
		for (int i = 0; i < nrtop; i++) {
			double d = fabs(apps[rtop[i]].v - apps[rtop[i]].h[0]);
			if (d > dmax) {
				dmax = d;
			}
		}
		fill(cx, ry - 4, 1, nrtop * rp + 4, 0, LINE);
		for (int i = 0; i < nrtop; i++) {
			app *p = &apps[rtop[i]];
			float y = ry + i * rp;
			double d = p->v - p->h[0];
			txt(F_BODY, p->name, PX, y, 180, 20, L_, INK);
			float bw = (float)(fabs(d) / dmax * half);
			if (bw > 0) {
				fill(d < 0 ? cx - bw : cx + 1, y + 3, bw, 16, 3, bcol(bucket(rtop[i])));
			}
			if (fabs(d) < 60) {
				wcscpy_s(b1, 24, L"same");
			} else {
				sdur(b1, d);
			}
			txt(F_BODY, b1, PX + PWD - 90, y, 90, 20, R_, INK);
			dur(b1, p->v);
			dur(b2, p->h[0]);
			swprintf(t, 120, L"%ls  \x00B7  %ls now, %ls before", p->name, b1, b2);
			add_tip(PX, y - 4, PWD, rp, t);
			add_hit(PX, y - 4, PWD, rp, APP_HIT + rtop[i]);
		}
		float ly = ry + nrtop * rp + 4;
		txt(F_XS, L"less", cx - 66, ly, 60, 18, R_, MUTE);
		txt(F_XS, L"more", cx + 8, ly, 60, 18, L_, MUTE);
	}

	head(PX, 580, L"What kind of time", rn == 1 ? L"Share by kind, this day against the day before"
											  : L"Share by kind, these days against the same number before");
	double t1 = 0, t0 = 0;
	for (int c = 0; c < NK; c++) {
		t1 += kr[1][c];
		t0 += kr[0][c];
	}
	swprintf(t, 120, rn == 1 ? L"This day" : L"These %d days", rn);
	txt(F_S, t, PX, 640, PWD, 20, L_, MUTE);
	kind_bar(PX, 662, PWD, 22, kr[1], t);
	swprintf(t, 120, rn == 1 ? L"The day before" : L"The %d days before", rn);
	txt(F_S, t, PX, 698, PWD, 20, L_, MUTE);
	kind_bar(PX, 720, PWD, 22, kr[0], t);
	for (int c = 0; c < NK; c++) {
		float x = PX + c * (PWD / 4);
		fill(x, 763, 11, 11, 2, kcol(c));
		txt(F_S, CATN[c], x + 17, 758, 110, 20, L_, MUTE);
		if (t0 > 0) {
			swprintf(b1, 24, L"%d%% was %d%%", pct(kr[1][c], t1), pct(kr[0][c], t0));
		} else {
			swprintf(b1, 24, L"%d%%", pct(kr[1][c], t1));
		}
		txt(F_SB, b1, x, 780, PWD / 4, 20, L_, INK);
	}
}

// ---- calendar ----

// Shortcuts in the calendar's left column: ranges in range mode, dates in date mode.
static const wchar_t *RPRE[8] = { L"Last 7 days", L"Last 14 days", L"Last 30 days", L"Last 90 days", L"This month",
	L"Last month", L"This year", L"All time" };
static const wchar_t *DPRE[5] = { L"Today", L"Yesterday", L"A week ago", L"A month ago", L"A year ago" };

static void preset_range(int i, time_t *a, time_t *b)
{
	time_t today = today_mid();
	tm t = tm_of(today);
	*b = today;
	switch (i) {
	case 0:
		*a = add_days(today, -6);
		break;
	case 1:
		*a = add_days(today, -13);
		break;
	case 2:
		*a = add_days(today, -29);
		break;
	case 3:
		*a = add_days(today, -89);
		break;
	case 4:
		*a = midnight(t.tm_year, t.tm_mon, 1);
		break;
	case 5:
		*a = midnight(t.tm_year, t.tm_mon - 1, 1);
		*b = midnight(t.tm_year, t.tm_mon, 0); // day 0: the last day of the month before
		break;
	case 6:
		*a = midnight(t.tm_year, 0, 1);
		break;
	default:
		*a = first_day ? first_day : today;
		break;
	}
	if (days_between(*a, *b) >= RMAX) {
		*a = add_days(*b, -(RMAX - 1));
	}
}

static time_t preset_date(int i)
{
	time_t today = today_mid();
	tm t = tm_of(today);
	switch (i) {
	case 0:
		return today;
	case 1:
		return add_days(today, -1);
	case 2:
		return add_days(today, -7);
	case 3:
		return midnight(t.tm_year, t.tm_mon - 1, t.tm_mday);
	default:
		return midnight(t.tm_year - 1, t.tm_mon, t.tm_mday);
	}
}

// The day a calendar hit id stands for.
static time_t cal_day(int id)
{
	int g = (id - 100) / 40;
	return cal_db[g][(id - 100) % 40 - 1];
}

static const float CAL_P = 20, CAL_PW = 150, CAL_GW = 280, CAL_GG = 28, CAL_CP = 40, CAL_RP = 36;

// Shade the days a..b of grid g: one rounded bar per week row, so a range reads as one band.
static void cal_band(int g, float gx, float gy, time_t a, time_t b, float alpha)
{
	if (a > b) {
		time_t t = a;
		a = b;
		b = t;
	}
	int fwd = (tm_of(cal_db[g][0]).tm_wday + 6) % 7;
	int lo = -1, hi = -1;
	for (int d = 1; d <= cal_nd[g] + 1; d++) {
		int i = fwd + d - 1;
		bool in = d <= cal_nd[g] && cal_db[g][d - 1] >= a && cal_db[g][d - 1] <= b;
		if (lo >= 0 && (!in || i / 7 != lo / 7)) {
			fill_a(gx + (lo % 7) * CAL_CP, gy + (lo / 7) * CAL_RP, (hi - lo + 1) * CAL_CP, CAL_RP - 2, 10, ACC, alpha);
			lo = -1;
		}
		if (in) {
			if (lo < 0) {
				lo = i;
			}
			hi = i;
		}
	}
}

// The calendar under the date button: shortcuts on the left, two months on the right. Each day is
// shaded by its screen time. In date mode a click picks the day (the week views show its week);
// in range mode the first click starts a range, the band follows the pointer, the second ends it.
static void draw_cal(void)
{
	layer = LY_CAL;
	const float W = CALW, P = CAL_P, PW = CAL_PW, GW = CAL_GW, CP = CAL_CP, RP = CAL_RP;
	float x = cal_x, y = 74;
	float gx0 = x + P + PW + P + 8, gy = y + 92;
	float H = 92 + 6 * RP + 62;
	wchar_t b[96];

	fill_a(x - 2, y + 2, W + 4, H + 8, 16, 0x000000, 0.06f); // soft lift off the page
	fill_a(x, y + 3, W, H + 2, 14, 0x000000, 0.08f);
	fill(x, y, W, H, 14, PANEL);
	frame(x, y, W, H, 14, LINE, 1);

	// what a click picks
	static const wchar_t *ML[2] = { L"Date", L"Range" };
	float sx = x + P, sw = PW / 2;
	fill(sx, y + 18, PW, 32, 8, LINE2);
	for (int i = 0; i < 2; i++) {
		bool on = cal_mode == i;
		if (on) {
			fill(sx + i * sw + 3, y + 21, sw - 6, 26, 6, PANEL);
		}
		txt(on ? F_SB : F_S, ML[i], sx + i * sw, y + 18, sw, 32, C_, on || hov == 33 + i ? INK : MUTE);
		if (!on) {
			add_hit(sx + i * sw, y + 18, sw, 32, 33 + i);
		}
	}

	// shortcuts; the one matching what is shown is marked
	time_t seld = midnight(sel_y, sel_m, sel_d);
	int np = cal_mode ? 8 : 5;
	for (int i = 0; i < np; i++) {
		float py = y + 62 + i * 30;
		bool act;
		if (cal_mode) {
			time_t a, z;
			preset_range(i, &a, &z);
			act = view == V_RANGE && a == rg_a && z == rg_b;
		} else {
			act = view != V_RANGE && preset_date(i) == seld;
		}
		if (act) {
			fill(sx, py, PW, 28, 6, LINE2);
		} else if (hov == 200 + i) {
			fill(sx, py, PW, 28, 6, HK[0]);
		}
		txt(act ? F_SB : F_S, cal_mode ? RPRE[i] : DPRE[i], sx + 10, py, PW - 20, 28, L_,
			act || hov == 200 + i ? INK : MUTE);
		add_hit(sx, py, PW, 28, 200 + i);
	}
	fill(x + P + PW + P - 2, y + 18, 1, H - 36, 0, LINE2);

	// month titles, back and forward
	tm n = now_tm();
	bool last = cal_y > n.tm_year || (cal_y == n.tm_year && cal_m >= n.tm_mon);
	for (int g = 0; g < 2; g++) {
		float gx = gx0 + g * (GW + CAL_GG);
		swprintf(b, 96, L"%ls %d", MON[cal_mm[g]], cal_my[g] + 1900);
		txt(F_BODYB, b, gx, y + 18, GW, 32, C_, INK);
		for (int c = 0; c < 7; c++) {
			wchar_t l[2] = { L"MTWTFSS"[c], 0 };
			txt(F_XS, l, gx + c * CP, y + 62, CP, 18, C_, MUTE);
		}
	}
	for (int i = 0; i < 2; i++) {
		float ax = i == 0 ? gx0 : gx0 + 2 * GW + CAL_GG - 28;
		bool dis = i == 1 && last;
		int id = 30 + i;
		if (!dis && hov == id) {
			fill(ax, y + 20, 28, 28, 6, LINE2);
		}
		float cx = ax + 14, cy = y + 34, d = i == 0 ? 3.0f : -3.0f;
		unsigned c = dis ? LINE : INK;
		line(cx + d, cy - 5, cx - d, cy, c, 1.6f);
		line(cx - d, cy, cx + d, cy + 5, c, 1.6f);
		if (!dis) {
			add_hit(ax, y + 20, 28, 28, id);
		}
	}

	// bands: the range being picked or shown, or the week a week view shows (and the one under
	// the pointer, lighter)
	time_t today = today_mid();
	time_t hd = hov >= 100 && hov < 200 ? cal_day(hov) : 0;
	if (hd > today) {
		hd = 0;
	}
	time_t ea = 0, eb = 0; // ringed ends
	for (int g = 0; g < 2; g++) {
		float gx = gx0 + g * (GW + CAL_GG);
		if (cal_mode == 1) {
			if (cal_pick) {
				ea = cal_pick;
				eb = hd ? hd : cal_pick;
				cal_band(g, gx, gy, ea, eb, 0.38f);
			} else if (view == V_RANGE) {
				ea = rg_a;
				eb = rg_b;
				cal_band(g, gx, gy, ea, eb, 0.38f);
			}
		} else if (view == V_WEEK || view == V_APPS) {
			time_t wa = add_days(seld, -((tm_of(seld).tm_wday + 6) % 7));
			cal_band(g, gx, gy, wa, add_days(wa, 6), 0.38f);
			if (hd) {
				time_t ha = add_days(hd, -((tm_of(hd).tm_wday + 6) % 7));
				if (ha != wa) {
					cal_band(g, gx, gy, ha, add_days(ha, 6), 0.16f);
				}
			}
		}
	}

	for (int g = 0; g < 2; g++) {
		float gx = gx0 + g * (GW + CAL_GG);
		int fwd = (tm_of(cal_db[g][0]).tm_wday + 6) % 7;
		for (int dd = 1; dd <= cal_nd[g]; dd++) {
			int i = fwd + dd - 1;
			float cx = gx + (i % 7) * CP + 3, cy = gy + (i / 7) * RP + 3;
			time_t t = cal_db[g][dd - 1];
			swprintf(b, 96, L"%d", dd);
			if (t > today) {
				txt(F_S, b, cx, cy, 34, 28, C_, DIM);
				continue;
			}
			unsigned f = HK[heat_level(cal_sec[g][dd - 1])];
			fill(cx, cy, 34, 28, 6, f);
			bool sel = cal_mode == 0 ? t == seld : ea && (t == ea || t == eb);
			txt(sel ? F_SB : F_S, b, cx, cy, 34, 28, C_, lum(f) < 0.3 ? TXL : TXD);
			if (t == today) {
				frame(cx - 2, cy - 2, 38, 32, 7, ACC, 2);
			}
			int id = 100 + g * 40 + dd;
			if (sel) {
				frame(cx, cy, 34, 28, 6, INK, 2);
			} else if (hov == id) {
				frame(cx, cy, 34, 28, 6, INK, 1);
			}
			add_hit(cx - 3, cy - 3, CP, RP, id);
			wchar_t d[16], t2[48];
			day_label(b, t);
			dur(d, cal_sec[g][dd - 1]);
			swprintf(t2, 48, L"%ls  \x00B7  %ls", b, d);
			add_tip(cx - 3, cy - 3, CP, RP, t2);
		}
	}

	// what to do next, and the key to the shading
	float fy = y + H - 46;
	fill(gx0, fy - 6, 2 * GW + CAL_GG, 1, 0, LINE2);
	if (cal_mode == 1 && cal_pick) {
		wchar_t s1[24], s2[24];
		time_t a = cal_pick, z = hd ? hd : cal_pick;
		if (a > z) {
			time_t tt = a;
			a = z;
			z = tt;
		}
		day_label(s1, a);
		day_label(s2, z);
		int nd2 = days_between(a, z) + 1;
		if (hd && nd2 > 1) {
			swprintf(b, 96, L"%ls to %ls, %d days. Click to show them.", s1, s2, nd2);
		} else {
			swprintf(b, 96, L"From %ls. Now pick the last day.", s1);
		}
		txt(F_SB, b, gx0, fy, 440, 30, L_, INK);
	} else {
		const wchar_t *hint = cal_mode == 1 ? L"Pick the first day, then the last. Scroll for more months."
			: view == V_WEEK || view == V_APPS ? L"Pick any day of a week. Scroll for more months."
											   : L"Pick a day. Scroll for more months.";
		txt(F_S, hint, gx0, fy, 440, 30, L_, MUTE);
	}
	float lx = x + W - P - tw(F_XS, L"More");
	txt(F_XS, L"More", lx, fy, 60, 30, L_, MUTE);
	for (int i = 4; i >= 0; i--) {
		lx -= 15;
		fill(lx, fy + 9, 11, 11, 2, HK[i]);
	}
	txt(F_XS, L"Less", lx - 40, fy, 36, 30, R_, MUTE);
	layer = LY_PAGE;
}

// A small dark label by the pointer with what is under it.
static void draw_tip(void)
{
	if (tipi < 0 || tipi >= ntip) {
		return;
	}
	const wchar_t *s = tips[tipi].s;
	float w = tw(F_S, s) + 20, h = 30;
	float x = mvx + 14, y = mvy + 18;
	if (x + w > pagew - 10) {
		x = mvx - 14 - w;
	}
	if (y + h > PAGE_H - 4) {
		y = mvy - 12 - h;
	}
	fill(x, y, w, h, 6, INK);
	txt(F_S, s, x + 10, y, w - 16, h, L_, BG); // 4 units of slack: an exact fit can round short and trim

}

// ---- page ----
// The whole page in layers, the paint itself, the window caption.

static void draw_toast(void);
static void draw_pop(void);
static void draw_menu(void);
static void draw_share(void);

static void draw_page(float kp)
{
	nh = 0;
	ntip = 0;
	header(kp);
	switch (view) {
	case V_TODAY:
		paint_today();
		break;
	case V_WEEK:
		paint_week();
		break;
	case V_APPS:
		paint_apps();
		break;
	case V_RANGE:
		paint_range();
		break;
	default:
		paint_year();
		break;
	}
	if (wide) {
		switch (view) {
		case V_TODAY:
			panel_today();
			break;
		case V_WEEK:
			panel_week();
			break;
		case V_APPS:
			panel_apps();
			break;
		case V_RANGE:
			panel_range();
			break;
		default:
			panel_year();
			break;
		}
	}
	if (cal_on) {
		draw_cal();
	}
	draw_pop();
	draw_menu();
	draw_share();
	layer = share_on ? LY_SHARE : LY_PAGE; // its "Open folder" answers over the card too
	draw_toast();
	layer = LY_PAGE;
}

static D2D1::Matrix3x2F page_tf(void)
{
	return D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(ox, oy);
}

static void paint(void)
{
	RECT rc;
	GetClientRect(hw, &rc);
	if (!rt) {
		// 96 dpi: draw in physical pixels, `scale` alone maps the design to the window.
		// Drawn on the CPU: a still page needs no GPU, and making a Direct3D device cost 100 ms
		// or more at launch (longer when it wakes a laptop's second GPU). A page takes ~3 ms.
		// Presented at once, not at the next vsync, so a repaint never waits for the screen.
		D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE);
		rp.dpiX = 96;
		rp.dpiY = 96;
		D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(hw, D2D1::SizeU(rc.right, rc.bottom),
			D2D1_PRESENT_OPTIONS_IMMEDIATELY);
		if (FAILED(d2->CreateHwndRenderTarget(rp, hp, &hrt))) {
			return;
		}
		rt = hrt;
		rt->CreateSolidColorBrush(D2D1::ColorF(0), &br);
		rt->CreateLayer(NULL, &lay);
		rt->CreateLayer(NULL, &rlay);
	}
	// the whole page, always: scale to the narrower fit and centre
	wide = rc.bottom > 0 && (float)rc.right / rc.bottom >= WIDE_AT;
	pagew = wide ? WIDE_W : PAGE_W;
	float sx = rc.right / pagew, sy = rc.bottom / PAGE_H;
	scale = sx < sy ? sx : sy;
	if (scale <= 0) {
		scale = 0.01f;
	}
	ox = (rc.right - pagew * scale) / 2;
	oy = (rc.bottom - PAGE_H * scale) / 2;

	rt->BeginDraw();
	rt->SetTransform(D2D1::Matrix3x2F::Identity());
	if (!anim) {
		use_theme(dusk);
		rt->Clear(D2D1::ColorF(BG));
		rt->SetTransform(page_tf());
		draw_page((float)dusk);
	} else {
		// the old theme, then the new one inside a circle growing from the toggle
		float kp = anim_from == 0 ? anim_p : 1 - anim_p;
		use_theme(anim_from);
		rt->Clear(D2D1::ColorF(BG));
		rt->SetTransform(page_tf());
		draw_page(kp);
		rt->SetTransform(D2D1::Matrix3x2F::Identity());
		float cx = ox + tog_x * scale, cy = oy + tog_y * scale;
		float fx = cx > rc.right / 2 ? cx : rc.right - cx, fy = cy > rc.bottom / 2 ? cy : rc.bottom - cy;
		float r = sqrtf(fx * fx + fy * fy) * anim_p + 1;
		ID2D1EllipseGeometry *g;
		d2->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), &g);
		rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), g), rlay);
		use_theme(dusk);
		fill(0, 0, (float)rc.right, (float)rc.bottom, 0, BG);
		rt->SetTransform(page_tf());
		draw_page(kp);
		rt->SetTransform(D2D1::Matrix3x2F::Identity());
		rt->PopLayer();
		g->Release();
		rt->SetTransform(page_tf());
	}
	use_theme(dusk);
	if (!anim) {
		draw_tip();
	}

	if (FAILED(rt->EndDraw())) { // lost device: rebuild the target on the next paint
		br->Release();
		lay->Release();
		rlay->Release();
		hrt->Release();
		br = NULL;
		lay = NULL;
		rlay = NULL;
		rt = hrt = NULL;
	}
}

static COLORREF cref(unsigned rgb)
{
	return ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
}

static void set_caption(void)
{
	BOOL dark = TRUE;
	COLORREF cap = cref(TH[dusk].cap);
	COLORREF tx = cref(0xFDFBD4);
	DwmSetWindowAttribute(hw, 20, &dark, sizeof(dark)); // Windows 11; others ignore these
	DwmSetWindowAttribute(hw, 35, &cap, sizeof(cap));
	DwmSetWindowAttribute(hw, 36, &tx, sizeof(tx));
}

static void save_dusk(void)
{
	DWORD v = (DWORD)dusk;
	RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Dusk", REG_DWORD, &v, sizeof(v));
}

// ---- sounds ----
// A click for every control, and a heavier version of the same switch when the theme changes: the
// click played slower, so lower, for dusk, and a little less slow for light. Whole WAV files in
// memory, made on first use from the one recording in sounds.h. PlaySound plays one sound at a
// time, so a new click cuts the last one short. Off and on from the right-click menu or M.

enum { SND_CLICK, SND_DUSK, SND_LIGHT };
static BYTE *snd[3];
static bool sound_on = true;
static const float SND_GAIN = 0.63f; // 4 dB under the recording: it plays on every click

// The click played k times as fast, as a WAV file; a switch (k < 1) peaks 1 dB under the click.
static BYTE *make_sound(double k)
{
	const int n0 = (int)(sizeof(click_pcm) / sizeof(click_pcm[0]));
	int n = (int)(n0 / k);
	BYTE *w = (BYTE *)malloc(44 + 2 * (size_t)n);
	float *v = (float *)malloc(sizeof(float) * (size_t)n);
	if (!w || !v) {
		free(w);
		free(v);
		return NULL;
	}
	float mx = 0, m0 = 0;
	for (int i = 0; i < n0; i++) {
		m0 = fmaxf(m0, fabsf((float)click_pcm[i]));
	}
	for (int i = 0; i < n; i++) { // linear interpolation between the recording's samples
		double x = i * k;
		int a = (int)x;
		float f = (float)(x - a), p = click_pcm[a], q = a + 1 < n0 ? click_pcm[a + 1] : 0;
		v[i] = p + (q - p) * f;
		mx = fmaxf(mx, fabsf(v[i]));
	}
	float g = SND_GAIN * (k == 1 || mx == 0 ? 1 : 0.891f * m0 / mx);
	int fin = CLICK_RATE / 1000, fout = CLICK_RATE * 15 / 1000; // no pop at either end
	short *d = (short *)(w + 44);
	for (int i = 0; i < n; i++) {
		float e = i < fin ? (float)i / fin : i >= n - fout ? (float)(n - i) / fout : 1;
		d[i] = (short)lrintf(fmaxf(-32767, fminf(32767, v[i] * g * e)));
	}
	free(v);
	DWORD data = 2 * (DWORD)n, riff = 36 + data, fmt = 16, rate = CLICK_RATE, bps = CLICK_RATE * 2;
	WORD pcm = 1, ch = 1, align = 2, bits = 16;
	BYTE *h = w;
	memcpy(h, "RIFF", 4), memcpy(h + 4, &riff, 4), memcpy(h + 8, "WAVEfmt ", 8), memcpy(h + 16, &fmt, 4);
	memcpy(h + 20, &pcm, 2), memcpy(h + 22, &ch, 2), memcpy(h + 24, &rate, 4), memcpy(h + 28, &bps, 4);
	memcpy(h + 32, &align, 2), memcpy(h + 34, &bits, 2), memcpy(h + 36, "data", 4), memcpy(h + 40, &data, 4);
	return w;
}

static void play(int i)
{
	if (!sound_on) {
		return;
	}
	if (!snd[SND_CLICK]) {
		snd[SND_CLICK] = make_sound(1);
		snd[SND_DUSK] = make_sound(0.72);
		snd[SND_LIGHT] = make_sound(0.86);
	}
	if (snd[i]) {
		PlaySoundW((LPCWSTR)snd[i], NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
	}
}

static void set_sound(bool on)
{
	sound_on = on;
	DWORD v = on ? 1 : 0;
	RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Sound", REG_DWORD, &v, sizeof(v));
	if (on) {
		play(SND_CLICK); // says it is back
	} else {
		PlaySoundW(NULL, NULL, 0);
	}
}

// ---- actions ----
// What clicks and keys do: the theme, the view, the date or range, the calendar.

static void toggle_dusk(void)
{
	if (anim) { // a second press mid-way starts a fresh reveal from the current state
		KillTimer(hw, 1);
	}
	anim_from = dusk;
	dusk = !dusk;
	save_dusk();
	play(dusk ? SND_DUSK : SND_LIGHT);
	anim = true;
	anim_p = 0;
	anim_t0 = GetTickCount64();
	tipi = -1;
	SetTimer(hw, 1, 15, NULL);
	set_caption();
	InvalidateRect(hw, NULL, FALSE);
}

static void set_view(int v)
{
	if (v == view) {
		return;
	}
	view = v;
	hov = -1;
	tipi = -1;
	pop_on = menu_on = false;
	reload();
	InvalidateRect(hw, NULL, FALSE);
}

static void open_cal(bool on)
{
	cal_on = on;
	cal_pick = 0;
	hov = -1;
	tipi = -1;
	if (on) {
		// the Range view opens it on ranges, ending on the range's last month; the others on dates
		cal_mode = view == V_RANGE ? 1 : 0;
		tm t = tm_of(view == V_RANGE ? rg_b : midnight(sel_y, sel_m, sel_d));
		cal_y = t.tm_year;
		cal_m = t.tm_mon;
		load_cal();
	}
	InvalidateRect(hw, NULL, FALSE);
}

// Page the calendar a month back or forward; the right month never goes past this one.
static void cal_month(int dir)
{
	tm t = tm_of(midnight(cal_y, cal_m + dir, 1));
	tm n = now_tm();
	if (t.tm_year > n.tm_year || (t.tm_year == n.tm_year && t.tm_mon > n.tm_mon)) {
		return;
	}
	cal_y = t.tm_year;
	cal_m = t.tm_mon;
	hov = -1;
	tipi = -1;
	load_cal();
	InvalidateRect(hw, NULL, FALSE);
}

static void close_and_load(void)
{
	cal_on = false;
	cal_pick = 0;
	hov = -1;
	tipi = -1;
	reload();
	InvalidateRect(hw, NULL, FALSE);
}

// A date from the calendar: the Range view hands over to Today, the others keep their view.
static void pick(time_t x)
{
	set_sel(x);
	if (view == V_RANGE) {
		view = V_TODAY;
	}
	close_and_load();
}

static void apply_range(time_t a, time_t b)
{
	set_range(a, b);
	set_sel(rg_b); // the other views then open on the range's last day
	view = V_RANGE;
	close_and_load();
}

static void export_csv(void);
static void open_folder(void);

static void click(int id)
{
	if (id >= APP_HIT) { // an app in the Apps table: the panel shows it
		if (view == V_APPS && wide && id - APP_HIT < na) {
			strcpy_s(drill_key, 48, apps[id - APP_HIT].key);
			load_drill();
			InvalidateRect(hw, NULL, FALSE);
		}
	} else if (id >= 200) {
		if (cal_mode) {
			time_t a, b;
			preset_range(id - 200, &a, &b);
			apply_range(a, b);
		} else {
			pick(preset_date(id - 200));
		}
	} else if (id >= 100) {
		time_t d = cal_day(id);
		if (cal_mode == 0) {
			pick(d);
		} else if (!cal_pick) {
			cal_pick = d;
			InvalidateRect(hw, NULL, FALSE);
		} else {
			apply_range(cal_pick, d);
		}
	} else if (id == 33 || id == 34) {
		cal_mode = id - 33;
		cal_pick = 0;
		InvalidateRect(hw, NULL, FALSE);
	} else if (id == 30 || id == 31) {
		cal_month(id == 30 ? -1 : 1);
	} else if (id == 3) {
		open_cal(!cal_on);
	} else if (id == 2) {
		toggle_dusk();
	} else if (id == 4) {
		export_csv();
	} else if (id == 5) {
		open_folder();
	} else if (id >= 10) {
		cal_on = false;
		set_view(id - 10);
	} else if (id == 0 || id == 1) {
		shift(id == 0 ? -1 : 1);
		hov = -1;
		tipi = -1;
		reload();
		InvalidateRect(hw, NULL, FALSE);
	}
}

// ---- export ----
// The period on screen as CSV in Downloads: one row per stretch in one app or site, cut at
// midnight, in time order. Written directly, no library.

static bool toast_on;
static wchar_t toast_s[200];
static wchar_t toast_path[MAX_PATH]; // the file, for "Open folder"; empty when saving failed
static long long ex_lo, ex_hi;

// The period the view shows: [a, b).
static void period(time_t *a, time_t *b)
{
	switch (view) {
	case V_TODAY:
		*a = hb[0];
		*b = hb[24];
		break;
	case V_YEAR:
		*a = yb[0];
		*b = yb[ydays];
		break;
	case V_RANGE:
		*a = rdb[0];
		*b = rdb[rn];
		break;
	default:
		*a = wb[0];
		*b = wb[7];
		break;
	}
}

static void export_row(const char *exe, long long st, long long en)
{
	long long lo = st > ex_lo ? st : ex_lo, hi = en < ex_hi ? en : ex_hi;
	int a = lo < hi ? app_index(exe) : -1;
	while (a >= 0 && lo < hi) {
		tm x = tm_of((time_t)lo);
		long long nx = midnight(x.tm_year, x.tm_mon, x.tm_mday + 1);
		if (nx > hi) {
			nx = hi;
		}
		rw_add(a, lo, nx);
		lo = nx;
	}
}

static const char *KINDA[NK] = { "Work", "Browsing", "Media", "Chat" };

// Write the file into `dir`, or Downloads when NULL, and say how it went in the toast text.
static void export_file(const wchar_t *dir)
{
	time_t a, b;
	period(&a, &b);
	ex_lo = a;
	ex_hi = b;
	each_row(a, b, export_row);
	qsort(rws, nrw, sizeof(seg), seg_cmp);

	static const GUID DOWNLOADS = { 0x374de290, 0x123f, 0x4565, { 0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b } };
	wchar_t *dl = NULL, name[64];
	tm x = tm_of(a), z = tm_of(b - 1);
	if (days_between(a, b) <= 1) {
		swprintf(name, 64, L"dwell-%04d-%02d-%02d.csv", x.tm_year + 1900, x.tm_mon + 1, x.tm_mday);
	} else {
		swprintf(name, 64, L"dwell-%04d-%02d-%02d-to-%04d-%02d-%02d.csv", x.tm_year + 1900, x.tm_mon + 1, x.tm_mday,
			z.tm_year + 1900, z.tm_mon + 1, z.tm_mday);
	}
	toast_path[0] = 0;
	FILE *f = NULL;
	if (dir || SUCCEEDED(SHGetKnownFolderPath(DOWNLOADS, 0, NULL, &dl))) {
		swprintf(toast_path, MAX_PATH, L"%ls\\%ls", dir ? dir : dl, name);
		f = _wfopen(toast_path, L"wb");
	}
	CoTaskMemFree(dl);
	if (!f) {
		swprintf(toast_s, 200, L"Could not save %ls to Downloads", name);
		toast_path[0] = 0;
	} else {
		fputs("\xEF\xBB\xBF" "date,start,end,app,kind,minutes\r\n", f); // the BOM tells Excel it is UTF-8
		for (int i = 0; i < nrw; i++) {
			const seg *r = &rws[i];
			const app *p = &apps[r->a];
			char nm[160];
			if (p->key[0] == '/') {
				strcpy_s(nm, 160, p->key + 1); // the whole host, not the shortened name
			} else {
				WideCharToMultiByte(CP_UTF8, 0, p->name, -1, nm, 160, 0, 0);
			}
			char q[330];
			int k = 0;
			bool quote = strpbrk(nm, ",\"") != NULL;
			if (quote) {
				q[k++] = '"';
			}
			for (int j = 0; nm[j] && k < 326; j++) {
				if (nm[j] == '"') {
					q[k++] = '"';
				}
				q[k++] = nm[j];
			}
			if (quote) {
				q[k++] = '"';
			}
			q[k] = 0;
			tm s = tm_of((time_t)r->st), e = tm_of((time_t)r->en);
			int eh = e.tm_mday != s.tm_mday ? 24 : e.tm_hour; // a row cut at midnight ends at 24:00
			fprintf(f, "%04d-%02d-%02d,%02d:%02d:%02d,%02d:%02d:%02d,%s,%s,%.1f\r\n", s.tm_year + 1900, s.tm_mon + 1,
				s.tm_mday, s.tm_hour, s.tm_min, s.tm_sec, eh, e.tm_min, e.tm_sec, q, KINDA[p->cat],
				(r->en - r->st) / 60.0);
		}
		bool ok = fclose(f) == 0;
		swprintf(toast_s, 200, ok ? L"Saved %ls to Downloads  \x00B7  %d rows" : L"Could not finish writing %ls", name, nrw);
		if (!ok) {
			toast_path[0] = 0;
		}
	}
	rw_free();
	toast_on = true;
}

static void export_csv(void)
{
	export_file(NULL);
	SetTimer(hw, 2, 10000, NULL);
	InvalidateRect(hw, NULL, FALSE);
}

// What export saved, at the foot of the page, with a link to its folder.
static void draw_toast(void)
{
	if (!toast_on) {
		return;
	}
	const wchar_t *lk = L"Open folder";
	float w1 = tw(F_S, toast_s), w2 = toast_path[0] ? tw(F_SB, lk) : 0;
	float w = w1 + 32 + (w2 > 0 ? w2 + 28 : 0), x = X0, y = PAGE_H - 54;
	fill_a(x, y + 3, w, 44, 8, 0x000000, 0.12f);
	fill(x, y, w, 44, 8, INK);
	txt(F_S, toast_s, x + 16, y, w1 + 4, 44, L_, BG);
	if (w2 > 0) {
		unsigned lc = thm ? 0x994500 : 0xE59A55;
		float lx = x + 16 + w1 + 28;
		txt(F_SB, lk, lx, y, w2 + 4, 44, L_, lc);
		fill(lx, y + 31, w2, 1, 0, lc);
		add_hit(lx - 6, y + 6, w2 + 12, 32, 5);
	}
}

static void open_folder(void)
{
	wchar_t arg[MAX_PATH + 16];
	swprintf(arg, MAX_PATH + 16, L"/select,\"%ls\"", toast_path);
	ShellExecuteW(hw, NULL, L"explorer.exe", arg, NULL, SW_SHOWNORMAL);
}

// ---- right-click menu ----
// Kind, daily limits and hiding, for the app or site under the pointer, drawn in the page's own
// theme. Settings go to the registry beside the dusk setting (dwell.h); the tracker reads limits.

static const int LIMS[9] = { 0, 15, 30, 45, 60, 90, 120, 180, 240 }; // minutes

static void lim_label(wchar_t *o, int m)
{
	if (m == 0) {
		wcscpy_s(o, 32, L"No limit");
	} else if (m < 60) {
		swprintf(o, 32, L"%d minutes", m);
	} else if (m % 60 == 0) {
		swprintf(o, 32, m == 60 ? L"%d hour" : L"%d hours", m / 60);
	} else {
		swprintf(o, 32, L"%dh %02dm", m / 60, m % 60);
	}
}

struct mitem {
	wchar_t s[64];
	int cmd; // what choosing it does; 0 with sub -1 is a separator
	int sub; // the submenu it opens, or -1
	bool check;
};

static mitem mm[10], ms[3][10]; // the menu, and its submenus
static int nmm, nms[3];
static int menu_sub = -1; // the submenu open
static float menu_x, menu_y, msub_y;
static char menu_key[48], menu_kk[16]; // the app, and "kind:N" for its kind

static void mi(mitem *m, int *n, const wchar_t *s, int cmd, int sub, bool check)
{
	mitem *t = &m[(*n)++];
	wcscpy_s(t->s, 64, s);
	t->cmd = cmd;
	t->sub = sub;
	t->check = check;
}

// The limit choices for key, as commands base + k.
static void limit_items(mitem *m, int *n, const char *key, int base)
{
	int i = pref_at(pl, npl, key);
	DWORD cur = i >= 0 ? pl[i].v : 0;
	*n = 0;
	for (int k = 0; k < 9; k++) {
		wchar_t b[32];
		lim_label(b, LIMS[k]);
		mi(m, n, b, base + k, -1, (DWORD)LIMS[k] == cur);
	}
}

static void show_menu(float x, float y)
{
	menu_x = x;
	menu_y = y;
	menu_sub = -1;
	menu_on = true;
	hov = -1;
	tipi = -1;
	InvalidateRect(hw, NULL, FALSE);
}

// The menu for app a; with a < 0, only "show hidden apps" (when there are any) and sounds.
static void open_menu(int a, float x, float y)
{
	wchar_t t[96];
	nmm = 0;
	menu_key[0] = menu_kk[0] = 0;
	if (a >= 0 && a < na) {
		strcpy_s(menu_key, 48, apps[a].key);
		int cat = apps[a].cat;
		snprintf(menu_kk, 16, "kind:%d", cat);
		nms[0] = 0;
		for (int c = 0; c < NK; c++) {
			mi(ms[0], &nms[0], CATN[c], 1 + c, -1, c == cat);
		}
		swprintf(t, 96, L"Kind: %ls", CATN[cat]);
		mi(mm, &nmm, t, 0, 0, false);
		limit_items(ms[1], &nms[1], menu_key, 10);
		swprintf(t, 96, L"Daily limit for %ls", apps[a].name);
		mi(mm, &nmm, t, 0, 1, pref_at(pl, npl, menu_key) >= 0);
		limit_items(ms[2], &nms[2], menu_kk, 30);
		swprintf(t, 96, L"Daily limit for all %ls apps", CATN[cat]);
		mi(mm, &nmm, t, 0, 2, pref_at(pl, npl, menu_kk) >= 0);
		mi(mm, &nmm, L"", 0, -1, false);
		swprintf(t, 96, L"Hide %ls from Dwell", apps[a].name);
		mi(mm, &nmm, t, 50, -1, false);
	}
	if (nmm) {
		mi(mm, &nmm, L"", 0, -1, false);
	}
	if (nph > 0) {
		swprintf(t, 96, nph == 1 ? L"Show the hidden app" : L"Show %d hidden apps", nph);
		mi(mm, &nmm, t, 51, -1, false);
	}
	bool su = starts_at_signin();
	wchar_t tp[MAX_PATH];
	if (su || dwell_sibling(tp, MAX_PATH, DWELL_TRACKER)) {
		mi(mm, &nmm, L"Start tracking when I sign in", 53, -1, su);
	}
	mi(mm, &nmm, sound_on ? L"Turn click sounds off" : L"Turn click sounds on", 52, -1, false);
	show_menu(x, y);
}

// One limit's choices as the menu itself (from the Limits list).
static void open_limit_menu(const char *key, float x, float y)
{
	strcpy_s(menu_key, 48, key);
	menu_kk[0] = 0;
	limit_items(mm, &nmm, key, 10);
	show_menu(x, y);
}

static float menu_w(const mitem *m, int n)
{
	float w = 200;
	for (int i = 0; i < n; i++) {
		float k = tw(F_BODY, m[i].s) + 72;
		if (k > w) {
			w = k;
		}
	}
	return w;
}

static float menu_h(const mitem *m, int n)
{
	float h = 12;
	for (int i = 0; i < n; i++) {
		h += m[i].cmd == 0 && m[i].sub < 0 ? 9 : 32;
	}
	return h;
}

static void draw_mlist(const mitem *m, int n, float x, float y, float w, int base)
{
	float h = menu_h(m, n);
	fill_a(x - 2, y + 2, w + 4, h + 6, 12, 0x000000, 0.06f);
	fill_a(x, y + 3, w, h + 1, 10, 0x000000, 0.08f);
	fill(x, y, w, h, 10, PANEL);
	frame(x, y, w, h, 10, LINE, 1);
	float yy = y + 6;
	for (int i = 0; i < n; i++) {
		const mitem *t = &m[i];
		if (t->cmd == 0 && t->sub < 0) {
			fill(x + 12, yy + 4, w - 24, 1, 0, LINE2);
			yy += 9;
			continue;
		}
		bool open = base == MENU_HIT && t->sub >= 0 && t->sub == menu_sub;
		if (hov == base + i || open) {
			fill(x + 4, yy, w - 8, 32, 6, LINE2);
		}
		if (t->check) { // a tick
			line(x + 13, yy + 16, x + 17, yy + 20, ACC, 1.8f);
			line(x + 17, yy + 20, x + 24, yy + 11, ACC, 1.8f);
		}
		txt(F_BODY, t->s, x + 34, yy, w - 34 - 30, 32, L_, INK);
		if (t->sub >= 0) {
			line(x + w - 21, yy + 11, x + w - 16, yy + 16, MUTE, 1.6f);
			line(x + w - 16, yy + 16, x + w - 21, yy + 21, MUTE, 1.6f);
		}
		if (open) {
			msub_y = yy;
		}
		add_hit(x + 4, yy, w - 8, 32, base + i);
		yy += 32;
	}
}

static void draw_menu(void)
{
	if (!menu_on) {
		return;
	}
	layer = LY_MENU;
	float w = menu_w(mm, nmm), h = menu_h(mm, nmm);
	float x = menu_x + 2, y = menu_y + 2;
	if (x + w > pagew - 8) {
		x = menu_x - w - 2;
	}
	if (y + h > PAGE_H - 8) {
		y = PAGE_H - 8 - h;
	}
	draw_mlist(mm, nmm, x, y, w, MENU_HIT);
	if (menu_sub >= 0) {
		const mitem *m = ms[menu_sub];
		int n = nms[menu_sub];
		float sw = menu_w(m, n), sh = menu_h(m, n);
		float sx = x + w - 4, sy = msub_y - 6;
		if (sx + sw > pagew - 8) {
			sx = x - sw + 4;
		}
		if (sy + sh > PAGE_H - 8) {
			sy = PAGE_H - 8 - sh;
		}
		draw_mlist(m, n, sx, sy, sw, MENU_HIT + 50);
	}
	layer = LY_PAGE;
}

static void pop_fill(void);

static void menu_click(int id)
{
	int cmd;
	if (id < MENU_HIT + 50) {
		const mitem *t = &mm[id - MENU_HIT];
		if (t->sub >= 0) {
			menu_sub = t->sub;
			InvalidateRect(hw, NULL, FALSE);
			return;
		}
		cmd = t->cmd;
	} else {
		cmd = ms[menu_sub][id - MENU_HIT - 50].cmd;
	}
	menu_on = false;
	if (cmd >= 1 && cmd <= NK) {
		save_pref(L"Kinds", menu_key, cmd - 1, cmd - 1 == builtin_kind(menu_key)); // the list's own kind: no setting
	} else if (cmd >= 10 && cmd < 19) {
		save_pref(L"Limits", menu_key, LIMS[cmd - 10], LIMS[cmd - 10] == 0);
	} else if (cmd >= 30 && cmd < 39) {
		save_pref(L"Limits", menu_kk, LIMS[cmd - 30], LIMS[cmd - 30] == 0);
	} else if (cmd == 50) {
		save_pref(L"Hidden", menu_key, 1, false);
	} else if (cmd == 51) {
		RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Dwell\\Hidden");
	} else if (cmd == 52) {
		set_sound(!sound_on);
		InvalidateRect(hw, NULL, FALSE);
		return; // nothing to reload
	} else if (cmd == 53) {
		set_signin(!starts_at_signin());
		InvalidateRect(hw, NULL, FALSE);
		return;
	}
	hov = -1;
	tipi = -1;
	reload();
	InvalidateRect(hw, NULL, FALSE);
}

// ---- limit clocks ----

// A small clock face: the part of the day's limit used so far, filled from twelve o'clock.
static void pie(float cx, float cy, float r, double f, unsigned col)
{
	br->SetColor(D2D1::ColorF(col));
	rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), br, 1.3f);
	if (f >= 1) {
		rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r - 1.5f, r - 1.5f), br);
		return;
	}
	if (f <= 0) {
		line(cx, cy - r + 2.5f, cx, cy, col, 1.3f); // just the hand at twelve
		return;
	}
	float a = (float)(f * 2 * 3.14159265), q = r - 1.5f;
	ID2D1PathGeometry *g;
	if (FAILED(d2->CreatePathGeometry(&g))) {
		return;
	}
	ID2D1GeometrySink *s;
	if (SUCCEEDED(g->Open(&s))) {
		s->BeginFigure(D2D1::Point2F(cx, cy), D2D1_FIGURE_BEGIN_FILLED);
		s->AddLine(D2D1::Point2F(cx, cy - q));
		s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + q * sinf(a), cy - q * cosf(a)), D2D1::SizeF(q, q), 0,
			D2D1_SWEEP_DIRECTION_CLOCKWISE, f > 0.5 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
		s->EndFigure(D2D1_FIGURE_END_CLOSED);
		s->Close();
		s->Release();
		rt->FillGeometry(g, br);
	}
	g->Release();
}

// After an app's name: a clock for its own daily limit, and what is left of it today. Returns the
// width used, 0 when it has no limit.
static float limit_badge(float x, float y, int a)
{
	int li = pref_at(pl, npl, apps[a].key);
	if (li < 0 || pl[li].v == 0) {
		return 0;
	}
	double lim = pl[li].v * 60.0, used = lim_today[li];
	bool over = used > lim;
	wchar_t b[16], c[16], t[96];
	dur(b, fabs(lim - used));
	bool now = view == V_TODAY && doff == 0; // elsewhere the clock still counts today
	swprintf(t, 96, over ? (now ? L"over by %ls" : L"over by %ls today") : (now ? L"%ls left" : L"%ls left today"), b);
	pie(x + 7, y + 10, 6.5f, used / lim, over ? ACC : MUTE);
	float w = tw(F_XS, t);
	txt(F_XS, t, x + 18, y, w + 4, 20, L_, over ? ACC : MUTE);
	dur(b, lim);
	dur(c, used);
	swprintf(t, 96, L"Daily limit %ls  \x00B7  %ls used today", b, c);
	add_tip(x, y, w + 20, 20, t);
	return w + 22;
}

// ---- list popovers ----
// "Other" and "and N more apps" open the apps behind them; the clock button opens every limit.

static int pop_a[256], npop;

// Time in the period on screen.
static double pval(int a)
{
	return view == V_WEEK || view == V_APPS ? apps[a].h[1] : apps[a].v;
}

static void pop_fill(void)
{
	npop = 0;
	int site = 0;
	for (int j = 0; j < nord; j++) {
		int a = ord[j];
		if (pval(a) <= 0) {
			continue;
		}
		bool in = pop_kind == POP_OTHER ? bucket(a) == OTHER
			: pop_kind == POP_MORE      ? j >= pop_from
			: pop_kind == POP_SITES     ? apps[a].key[0] == '/' && site++ >= pop_from
										: false;
		if (in && npop < 256) {
			pop_a[npop++] = a;
		}
	}
	if (pop_off >= npop) {
		pop_off = 0;
	}
}

static void open_pop(int kind, int from)
{
	if (pop_on && pop_kind == kind && kind == POP_LIMITS) {
		pop_on = false; // the clock button toggles its list
	} else {
		pop_kind = kind;
		pop_from = from;
		pop_off = 0;
		pop_on = true;
		pop_fill();
	}
	hov = -1;
	tipi = -1;
	InvalidateRect(hw, NULL, FALSE);
}

static const wchar_t *period_name(void)
{
	switch (view) {
	case V_TODAY:
		return doff == 0 ? L"today" : L"that day";
	case V_YEAR:
		return L"this year";
	case V_RANGE:
		return L"in this range";
	default:
		return off == 0 ? L"this week" : L"that week";
	}
}

static const int POP_ROWS = 12; // rows in a column; two columns, then the wheel pages

static void pop_frame(float x, float y, float w, float h, const wchar_t *title, const wchar_t *sub)
{
	fill_a(x - 2, y + 2, w + 4, h + 8, 16, 0x000000, 0.06f);
	fill_a(x, y + 3, w, h + 2, 14, 0x000000, 0.08f);
	fill(x, y, w, h, 14, PANEL);
	frame(x, y, w, h, 14, LINE, 1);
	txt(F_H2, title, x + 24, y + 18, w - 80, 30, L_, INK);
	txt(F_S, sub, x + 24, y + 50, w - 48, 20, L_, MUTE);
	bool hv = hov == 7;
	if (hv) {
		fill(x + w - 46, y + 16, 30, 30, 8, LINE2);
	}
	line(x + w - 37, y + 25, x + w - 25, y + 37, hv ? INK : MUTE, 1.6f); // close
	line(x + w - 25, y + 25, x + w - 37, y + 37, hv ? INK : MUTE, 1.6f);
	add_hit(x + w - 46, y + 16, 30, 30, 7);
}

static void draw_pop_apps(void)
{
	wchar_t title[64], sub[120], b[24];
	const wchar_t *pn = period_name();
	if (pop_kind == POP_OTHER) {
		swprintf(title, 64, L"Other apps %ls", pn);
		wcscpy_s(sub, 120, L"The apps without a colour of their own, longest first. Click one for its kind and limit.");
	} else if (pop_kind == POP_SITES) {
		swprintf(title, 64, L"More sites %ls", pn);
		wcscpy_s(sub, 120, L"Longest first. Click one for its kind and limit.");
	} else {
		swprintf(title, 64, L"More apps %ls", pn);
		wcscpy_s(sub, 120, L"Longest first. Click one for its kind and limit.");
	}
	int n = npop - pop_off;
	if (n > 2 * POP_ROWS) {
		n = 2 * POP_ROWS;
	}
	int cols = n > POP_ROWS / 2 ? 2 : 1, rows = (n + cols - 1) / cols;
	const float CWP = 380, RHP = 38;
	float w = cols * CWP + (cols - 1) * 32 + 48, h = 96 + (rows > 0 ? rows : 1) * RHP + 44;
	float x = X0 + (CW - w) / 2, y = 96;
	pop_frame(x, y, w, h, title, sub);
	if (npop == 0) {
		txt(F_BODY, L"Nothing here now.", x + 24, y + 92, w - 48, 20, L_, DIM);
		return;
	}
	double vmax = pval(pop_a[0]);
	for (int i = 0; i < n; i++) {
		int a = pop_a[pop_off + i];
		float cx = x + 24 + (i / rows) * (CWP + 32), ry = y + 92 + (i % rows) * RHP;
		if (hov == APP_HIT + a) {
			fill(cx - 10, ry - 6, CWP + 20, RHP, 6, LINE2);
		}
		fill(cx, ry + 5, 10, 10, 2, bcol(bucket(a)));
		float nw = tw(F_BODY, apps[a].name);
		if (nw > CWP - 190) {
			nw = CWP - 190;
		}
		txt(F_BODY, apps[a].name, cx + 18, ry, nw + 2, 20, L_, INK);
		if (view == V_TODAY && doff == 0) {
			limit_badge(cx + 18 + nw + 8, ry, a);
		}
		dur(b, pval(a));
		txt(F_BODYB, b, cx + CWP - 90, ry, 90, 20, R_, INK);
		float bw = (float)((CWP - 18) * pval(a) / vmax);
		fill(cx + 18, ry + 25, bw < 4 ? 4 : bw, 3, 1.5f, bcol(bucket(a)));
		add_hit(cx, ry - 4, CWP, RHP, APP_HIT + a);
	}
	double all = 0;
	for (int i = 0; i < npop; i++) {
		all += pval(pop_a[i]);
	}
	dur(b, all);
	wchar_t foot[96];
	if (npop > n) {
		swprintf(foot, 96, L"%d to %d of %d, %ls together. Scroll for more.", pop_off + 1, pop_off + n, npop, b);
	} else {
		swprintf(foot, 96, npop == 1 ? L"%d app, %ls" : L"%d apps, %ls together", npop, b);
	}
	txt(F_S, foot, x + 24, y + h - 38, w - 48, 20, L_, MUTE);
}

static void draw_pop_limits(void)
{
	wchar_t sub[120], b1[16], b2[16], t[96];
	const float w = 480, RH = 58;
	int n = npl < 12 ? npl : 12;
	float h = 96 + (n > 0 ? n * RH : 60) + 50;
	float x = pop_bx, y = 74;
	if (x + w > X0 + CW) {
		x = X0 + CW - w;
	}
	wcscpy_s(sub, 120, L"Today so far. Click one to change or remove it.");
	pop_frame(x, y, w, h, L"Daily limits", sub);
	if (n == 0) {
		txt(F_BODY, L"No limits yet. Click or right-click any app or site to set one.", x + 24, y + 96, w - 48, 20, L_,
			DIM);
	}
	for (int i = 0; i < n; i++) {
		float ry = y + 88 + i * RH;
		double lim = pl[i].v * 60.0, used = lim_today[i];
		bool over = used > lim;
		if (hov == LIM_HIT + i) {
			fill(x + 10, ry, w - 20, RH - 4, 8, LINE2);
		}
		ring(x + 40, ry + RH / 2 - 2, 14, 4.5f, lim > 0 ? used / lim : 0, limit_col(i));
		wchar_t nm[48];
		limit_name(pl[i].key, nm);
		txt(F_SB, nm, x + 66, ry + 7, 260, 20, L_, INK);
		dur(b1, used);
		dur(b2, fabs(lim - used));
		swprintf(t, 96, over ? L"%ls today, over by %ls" : L"%ls today, %ls left", b1, b2);
		txt(over ? F_SB : F_S, t, x + 66, ry + 27, 280, 20, L_, over ? ACC : MUTE);
		lim_label(b1, (int)pl[i].v);
		txt(F_BODYB, b1, x + w - 160, ry + 7, 110, 40, R_, INK);
		line(x + w - 40, ry + 24, x + w - 36, ry + 28, MUTE, 1.4f); // a chevron: it opens the choices
		line(x + w - 36, ry + 28, x + w - 32, ry + 24, MUTE, 1.4f);
		add_hit(x + 10, ry, w - 20, RH - 4, LIM_HIT + i);
	}
	txt(F_XS, L"Passing a limit sends one Windows notification that day, from the tracker.", x + 24, y + h - 36, w - 48, 18,
		L_, MUTE);
}

static void draw_pop(void)
{
	if (!pop_on) {
		return;
	}
	layer = LY_POP;
	fill_a(0, 80, pagew, PAGE_H - 80, 0, BG, 0.6f);
	if (pop_kind == POP_LIMITS) {
		draw_pop_limits();
	} else {
		draw_pop_apps();
	}
	layer = LY_PAGE;
}

// ---- share card ----
// A card of the day or the week to post or send: the total, one chart, the top five apps and sites,
// and Dwell's mark. 4:5, the shape feeds show whole. It opens over the page with its controls
// beside it, so a screenshot of the card alone is clean; Copy and Save make the image at three
// times the card's size. The card shows the Today or Weekly review figures, so opening it moves the
// page behind it to that view, and closing it goes back.

static int share_k; // 0 the day, 1 the week
static int share_prev; // the view to go back to
static const float SCW = 480, SCH = 600;
static const float SHOT = 3; // image pixels per card unit
static float share_cx, share_cy; // the card on the page

// Dwell's icon, drawn, so it is sharp at any size: an ink tile, a cream dial, the hours so far in amber.
static void dwell_mark(float x, float y, float s)
{
	fill(x, y, s, s, s * 0.2f, 0x38240D);
	float cx = x + s / 2, cy = y + s / 2, r = s * 0.29f;
	pie(cx, cy, r, 0.375, 0xE3934C);
	br->SetColor(D2D1::ColorF(0xFDFBD4));
	rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), br, s * 0.075f);
	line(cx, cy, cx, cy - r * 0.78f, 0xFDFBD4, s * 0.06f);
	line(cx, cy, cx + r * 0.5f, cy + r * 0.5f, 0xFDFBD4, s * 0.06f);
}

// The card, its top left corner at x, y. No hit areas: nothing on it answers the pointer.
static void draw_card(float x, float y)
{
	const float M = 36, W = SCW - 2 * M;
	wchar_t label[64], big[16], sub[96], b1[16], b2[16];
	bool week = share_k == 1;
	bool sofar = week ? off == 0 : doff == 0;
	if (week) {
		swprintf(label, 64, L"Week of %d %ls", wk_day, MON[wk_mon]);
	} else if (doff == 0) {
		swprintf(label, 64, L"Today, %ls %d %ls", DAYL[dwday], dmday, MON[dmon]);
	} else {
		swprintf(label, 64, L"%ls %d %ls %d", DAYL[dwday], dmday, MON[dmon], dyear + 1900);
	}
	dur(big, tot);
	if (tot <= 0) {
		wcscpy_s(sub, 96, L"No screen time recorded");
	} else if (week) {
		int used = 0; // days with screen time: days before Dwell was installed, or away, do not count
		for (int i = 0; i < 7; i++) {
			used += day[i] > 0;
		}
		dur(b1, tot / (used > 0 ? used : 1));
		swprintf(sub, 96, used < nd ? L"of screen time, %ls a day on %d days" : L"of screen time, %ls a day", b1, used);
	} else {
		hm(b1, dfirst);
		hm(b2, dlast);
		swprintf(sub, 96, sofar ? L"of screen time so far, %ls to %ls" : L"of screen time, %ls to %ls", b1, b2);
	}
	txt(F_BODY, label, x + M, y + 30, W, 20, L_, MUTE);
	txt(F_CARD, big, x + M - 3, y + 52, W, 104, L_, INK);
	txt(F_BODY, sub, x + M, y + 158, W, 20, L_, INK);

	// the chart: each hour of the day, or each day of the week, stacked by app
	const float top_y = 212, base = 330;
	float ck = base - top_y;
	if (!week) {
		float slot = W / 24;
		fill(x + M, y + top_y, W, 1, 0, LINE2); // an hour of 60 minutes reaches this line
		txt(F_XS, L"60 min", x + M + W - 60, y + top_y - 20, 60, 16, R_, MUTE);
		for (int h = 0; h < 24; h++) {
			float bx = x + M + h * slot + 3;
			double hs = 0;
			for (int b = 0; b < NB; b++) {
				hs += hr[h][b];
			}
			if (hs > 0) {
				stack_v(bx, y + base, slot - 6, hr[h], ck / 3600, 2);
			} else {
				fill(bx, y + base - 2, slot - 6, 2, 0, LINE2);
			}
			if (h % 6 == 0) {
				swprintf(b1, 16, L"%02d:00", h);
				txt(F_XS, b1, bx - 3, y + base + 8, 60, 18, L_, MUTE);
			}
		}
	} else {
		double dmax = 0;
		for (int i = 0; i < 7; i++) {
			dmax = day[i] > dmax ? day[i] : dmax;
		}
		float slot = W / 7, bw = slot - 22, k = dmax > 0 ? (float)((ck - 22) / dmax) : 0;
		for (int i = 0; i < 7; i++) {
			float bx = x + M + i * slot + 11;
			bool now = off == 0 && i == nd - 1;
			if (i >= nd) { // still to come
				frame(bx, y + base - 14, bw, 14, 3, LINE2, 1);
			} else if (day[i] > 0) {
				float bh = stack_v(bx, y + base, bw, dayb[i], k, 3);
				dur(b1, day[i]);
				txt(F_XS, b1, bx - 11, y + base - bh - 20, slot, 16, C_, MUTE);
			} else {
				fill(bx, y + base - 2, bw, 2, 0, LINE2);
			}
			txt(now ? F_SB : F_S, DAYN[i], bx - 11, y + base + 8, slot, 18, C_, now ? INK : MUTE);
		}
	}
	fill(x + M, y + base, W, 1, 0, LINE);

	// the top five, apps and sites together, in their colours
	const float ry = 378, rp = 32;
	if (nord == 0 || tot <= 0) {
		txt(F_BODY, week ? L"Nothing recorded this week." : L"Nothing recorded on this day.", x + M, y + ry, W, 20, L_, MUTE);
	}
	double vmax = nord > 0 ? pval(ord[0]) : 0;
	for (int i = 0; i < nord && i < 5 && tot > 0; i++) {
		int a = ord[i];
		float yy = y + ry + i * rp;
		double v = pval(a);
		dur(b1, v);
		float dw = tw(F_BODYB, b1);
		txt(F_BODY, apps[a].name, x + M, yy, W - dw - 16, 20, L_, INK);
		txt(F_BODYB, b1, x + M + W - dw - 4, yy, dw + 4, 20, R_, INK);
		fill(x + M, yy + 23, W, 3, 1.5f, LINE2);
		fill(x + M, yy + 23, vmax > 0 ? (float)(W * v / vmax) : 0, 3, 1.5f, bcol(bucket(a)));
	}

	// the mark
	fill(x + M, y + SCH - 64, W, 1, 0, LINE2);
	dwell_mark(x + M, y + SCH - 46, 22);
	txt(F_SB, L"Dwell", x + M + 30, y + SCH - 47, 80, 24, L_, INK);
}

static void share_button(float x, float y, float w, const wchar_t *s, bool primary, bool on, int id)
{
	bool h = hov == id;
	if (primary) {
		fill(x, y, w, 40, 8, h ? ACC : INK);
	} else if (on || h) {
		fill(x, y, w, 40, 8, on ? LINE2 : HK[0]);
	}
	if (!primary) {
		frame(x, y, w, 40, 8, on ? INK : LINE, 1);
	}
	txt(primary ? F_BODYB : F_BODY, s, x, y, w, 40, C_, primary ? BG : INK);
	add_hit(x, y, w, 40, id);
}

static void draw_share(void)
{
	if (!share_on) {
		return;
	}
	layer = LY_SHARE;
	fill_a(0, 0, pagew, PAGE_H, 0, BG, 0.96f); // the page stays a hint: the card is the subject
	const float GW = 220, GAP = 40;
	share_cx = (pagew - (SCW + GAP + GW)) / 2;
	share_cy = (PAGE_H - SCH) / 2;
	float x = share_cx, y = share_cy;
	fill_a(x - 3, y + 4, SCW + 6, SCH + 10, 18, 0x000000, 0.06f);
	fill_a(x, y + 4, SCW, SCH + 2, 16, 0x000000, 0.09f);
	fill(x, y, SCW, SCH, 16, BG);
	frame(x, y, SCW, SCH, 16, LINE, 1);
	draw_card(x, y);

	float gx = x + SCW + GAP, gy = y + 24;
	txt(F_H2, L"Share", gx, gy, GW, 30, L_, INK);
	txt(F_S, L"Screenshot the card, or copy it", gx, gy + 32, GW, 20, L_, MUTE);
	txt(F_S, L"as an image to paste anywhere.", gx, gy + 52, GW, 20, L_, MUTE);
	share_button(gx, gy + 96, GW / 2 - 3, L"Day", false, share_k == 0, 35);
	share_button(gx + GW / 2 + 3, gy + 96, GW / 2 - 3, L"Week", false, share_k == 1, 36);
	share_button(gx, gy + 160, GW, L"Copy image", true, false, 37);
	share_button(gx, gy + 208, GW, L"Save image", false, false, 38);
	add_tip(gx, gy + 208, GW, 40, L"Save it as a PNG in Downloads");
	bool hv = hov == 39;
	const wchar_t *cl = L"Close";
	float cw = tw(F_S, cl);
	txt(F_S, cl, gx, gy + 266, cw + 4, 20, L_, hv ? INK : MUTE);
	fill(gx, gy + 284, cw, 1, 0, hv ? INK : LINE);
	add_hit(gx - 4, gy + 262, cw + 8, 28, 39);
	txt(F_XS, L"Esc closes, Ctrl+C copies", gx + cw + 14, gy + 266, GW, 20, L_, MUTE);
	layer = LY_PAGE;
}

// Open it on the day (0) or the week (1) around the chosen date, or switch it.
static void share_open(int k)
{
	if (!share_on) {
		share_prev = view;
	}
	share_on = true;
	share_k = k;
	pop_on = menu_on = cal_on = false;
	int v = k ? V_WEEK : V_TODAY;
	if (view != v) {
		view = v;
		reload();
	}
	hov = -1;
	tipi = -1;
	InvalidateRect(hw, NULL, FALSE);
}

static void share_close(void)
{
	share_on = false;
	if (view != share_prev) {
		view = share_prev;
		reload();
	}
	hov = -1;
	tipi = -1;
	InvalidateRect(hw, NULL, FALSE);
}

// The card as a PNG in memory (a global block, the way the clipboard takes it), and as pixels for
// the DIB format; NULL when something failed.
static HGLOBAL share_png(IWICBitmap **pix)
{
	*pix = NULL;
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED); // once is enough; later calls only count
	IWICImagingFactory *wic = NULL;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
		return NULL;
	}
	const UINT W = (UINT)(SCW * SHOT), H = (UINT)(SCH * SHOT);
	IWICBitmap *bmp = NULL;
	ID2D1RenderTarget *wrt = NULL;
	HGLOBAL out = NULL;
	D2D1_RENDER_TARGET_PROPERTIES rp = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
		D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
	if (SUCCEEDED(wic->CreateBitmap(W, H, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp))
		&& SUCCEEDED(d2->CreateWicBitmapRenderTarget(bmp, rp, &wrt))) {
		// draw with the image's target in place of the window's, then put the window's back
		ID2D1RenderTarget *rt0 = rt;
		ID2D1SolidColorBrush *br0 = br;
		ID2D1Layer *lay0 = lay;
		int nh0 = nh, ntip0 = ntip;
		rt = wrt;
		br = NULL;
		lay = NULL;
		bool ok = SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0), &br)) && SUCCEEDED(rt->CreateLayer(NULL, &lay));
		if (ok) {
			use_theme(dusk);
			rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); // no ClearType colour fringes
			rt->BeginDraw();
			rt->Clear(D2D1::ColorF(BG));
			rt->SetTransform(D2D1::Matrix3x2F::Scale(SHOT, SHOT));
			draw_card(0, 0);
			ok = SUCCEEDED(rt->EndDraw());
		}
		if (br) {
			br->Release();
		}
		if (lay) {
			lay->Release();
		}
		rt = rt0;
		br = br0;
		lay = lay0;
		nh = nh0;
		ntip = ntip0;
		IStream *st = NULL;
		IWICBitmapEncoder *enc = NULL;
		IWICBitmapFrameEncode *fr = NULL;
		WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA; // the card is opaque: no premultiplying to undo
		if (ok && SUCCEEDED(CreateStreamOnHGlobal(NULL, FALSE, &st))
			&& SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, NULL, &enc))
			&& SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, NULL))
			&& SUCCEEDED(fr->Initialize(NULL)) && SUCCEEDED(fr->SetSize(W, H)) && SUCCEEDED(fr->SetPixelFormat(&pf))
			&& SUCCEEDED(fr->WriteSource(bmp, NULL)) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit())) {
			GetHGlobalFromStream(st, &out);
		}
		if (fr) {
			fr->Release();
		}
		if (enc) {
			enc->Release();
		}
		if (st) {
			if (!out) {
				HGLOBAL g = NULL;
				GetHGlobalFromStream(st, &g);
				GlobalFree(g);
			}
			st->Release();
		}
		if (out) {
			*pix = bmp;
			bmp = NULL;
		}
	}
	if (wrt) {
		wrt->Release();
	}
	if (bmp) {
		bmp->Release();
	}
	wic->Release();
	return out;
}

// A 32-bit bottom-up DIB of the card's pixels, for apps that do not take PNG from the clipboard.
static HGLOBAL share_dib(IWICBitmap *pix)
{
	UINT W, H;
	if (FAILED(pix->GetSize(&W, &H))) {
		return NULL;
	}
	UINT stride = W * 4;
	HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + (SIZE_T)stride * H);
	BYTE *p = g ? (BYTE *)GlobalLock(g) : NULL;
	if (!p) {
		GlobalFree(g);
		return NULL;
	}
	BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)p;
	ZeroMemory(bi, sizeof(*bi));
	bi->biSize = sizeof(*bi);
	bi->biWidth = (LONG)W;
	bi->biHeight = (LONG)H;
	bi->biPlanes = 1;
	bi->biBitCount = 32;
	bi->biCompression = BI_RGB;
	BYTE *px = p + sizeof(*bi);
	bool ok = true;
	for (UINT r = 0; r < H && ok; r++) {
		WICRect rc = { 0, (INT)r, (INT)W, 1 };
		ok = SUCCEEDED(pix->CopyPixels(&rc, stride, stride, px + (SIZE_T)(H - 1 - r) * stride));
	}
	GlobalUnlock(g);
	if (!ok) {
		GlobalFree(g);
		return NULL;
	}
	return g;
}

static void share_toast(const wchar_t *s)
{
	wcscpy_s(toast_s, 200, s);
	toast_on = true;
	SetTimer(hw, 2, 10000, NULL);
	InvalidateRect(hw, NULL, FALSE);
}

static void share_copy(void)
{
	IWICBitmap *pix;
	HGLOBAL png = share_png(&pix);
	HGLOBAL dib = pix ? share_dib(pix) : NULL;
	if (pix) {
		pix->Release();
	}
	bool ok = false;
	if (png && OpenClipboard(hw)) {
		EmptyClipboard();
		ok = SetClipboardData(RegisterClipboardFormatW(L"PNG"), png) != NULL;
		if (ok) {
			png = NULL; // the clipboard owns it now
		}
		if (dib && SetClipboardData(CF_DIB, dib)) {
			dib = NULL;
			ok = true;
		}
		CloseClipboard();
	}
	GlobalFree(png);
	GlobalFree(dib);
	toast_path[0] = 0;
	share_toast(ok ? L"Copied the card. Paste it into a post or a chat." : L"Could not copy the card");
}

static void share_save(void)
{
	IWICBitmap *pix;
	HGLOBAL png = share_png(&pix);
	if (pix) {
		pix->Release();
	}
	static const GUID DOWNLOADS = { 0x374de290, 0x123f, 0x4565, { 0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b } };
	wchar_t *dl = NULL, name[64], msg[200];
	time_t a = share_k ? wb[0] : hb[0];
	tm x = tm_of(a);
	swprintf(name, 64, share_k ? L"dwell-week-of-%04d-%02d-%02d.png" : L"dwell-%04d-%02d-%02d.png", x.tm_year + 1900,
		x.tm_mon + 1, x.tm_mday);
	bool ok = false;
	toast_path[0] = 0;
	if (png && SUCCEEDED(SHGetKnownFolderPath(DOWNLOADS, 0, NULL, &dl))) {
		swprintf(toast_path, MAX_PATH, L"%ls\\%ls", dl, name);
		FILE *f = _wfopen(toast_path, L"wb");
		void *p = GlobalLock(png);
		if (f && p) {
			SIZE_T n = GlobalSize(png);
			ok = fwrite(p, 1, n, f) == n;
		}
		if (p) {
			GlobalUnlock(png);
		}
		if (f) {
			ok = fclose(f) == 0 && ok;
		}
	}
	CoTaskMemFree(dl);
	GlobalFree(png);
	if (!ok) {
		toast_path[0] = 0;
	}
	swprintf(msg, 200, ok ? L"Saved %ls to Downloads" : L"Could not save %ls to Downloads", name);
	share_toast(msg);
}

// ---- input ----
// Mouse and keys, the window procedure, then WinMain.

// Left clicks on the menu, the popovers and their openers; the rest go to click().
static void press(int id)
{
	if (id >= APP_HIT && pop_on) { // a row in a list: its menu, as a right-click gives
		open_menu(id - APP_HIT, mvx, mvy);
	} else if (id >= APP_HIT) {
		click(id);
	} else if (id >= LIM_HIT) {
		open_limit_menu(pl[id - LIM_HIT].key, mvx, mvy);
	} else if (id >= MENU_HIT) {
		menu_click(id);
	} else if (id >= MORE_HIT) {
		open_pop(id >= MORE_HIT + 50 ? POP_SITES : POP_MORE, id >= MORE_HIT + 50 ? id - MORE_HIT - 50 : id - MORE_HIT);
	} else if (id == OTHER_HIT) {
		open_pop(POP_OTHER, 0);
	} else if (id == 6) {
		open_pop(POP_LIMITS, 0);
	} else if (id == 8) {
		share_open(view == V_TODAY ? 0 : 1);
	} else if (id == 35 || id == 36) {
		share_open(id - 35);
	} else if (id == 37) {
		share_copy();
	} else if (id == 38) {
		share_save();
	} else if (id == 39) {
		share_close();
	} else if (id == 7) {
		pop_on = false;
		hov = -1;
		InvalidateRect(hw, NULL, FALSE);
	} else {
		click(id);
	}
}

// Left clicks: an app in a list, or in the Apps table when the panel shows it.
static bool clickable(int id)
{
	return id >= 0 && (id < APP_HIT || top_layer() == LY_POP || (view == V_APPS && wide && top_layer() == LY_PAGE));
}

static LRESULT CALLBACK wndproc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_PAINT:
		paint();
		ValidateRect(w, NULL);
		return 0;
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		if (hrt) {
			hrt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
		}
		InvalidateRect(w, NULL, FALSE);
		return 0;
	case WM_GETMINMAXINFO: {
		MINMAXINFO *mm = (MINMAXINFO *)lp;
		int k = GetDpiForWindow(w);
		mm->ptMinTrackSize.x = 760 * k / 96;
		mm->ptMinTrackSize.y = 600 * k / 96;
		return 0;
	}
	case WM_TIMER: {
		if (wp == 2) { // the export toast goes
			KillTimer(w, 2);
			toast_on = false;
			InvalidateRect(w, NULL, FALSE);
			return 0;
		}
		float t = (GetTickCount64() - anim_t0) / ANIM_MS;
		if (t >= 1) {
			t = 1;
			anim = false;
			KillTimer(w, 1);
		}
		anim_p = t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; // ease in and out
		InvalidateRect(w, NULL, FALSE);
		return 0;
	}
	case WM_MOUSEMOVE: {
		TRACKMOUSEEVENT te = { sizeof(te), TME_LEAVE, w, 0 };
		TrackMouseEvent(&te);
		int id = hit_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
		to_page(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &mvx, &mvy);
		int ti = tip_at(mvx, mvy);
		if (menu_on && id >= MENU_HIT && id < MENU_HIT + 50 && mm[id - MENU_HIT].sub != menu_sub
			&& (mm[id - MENU_HIT].sub >= 0 || mm[id - MENU_HIT].cmd != 0)) {
			menu_sub = mm[id - MENU_HIT].sub; // resting on an item opens its submenu, or closes another
			InvalidateRect(w, NULL, FALSE);
		}
		if (id != hov || ti != tipi || ti >= 0) { // a tip follows the pointer
			hov = id;
			tipi = ti;
			InvalidateRect(w, NULL, FALSE);
		}
		return 0;
	}
	case WM_MOUSELEAVE:
		if (hov != -1 || tipi != -1) {
			hov = -1;
			tipi = -1;
			InvalidateRect(w, NULL, FALSE);
		}
		return 0;
	case WM_SETCURSOR:
		if (LOWORD(lp) == HTCLIENT) {
			POINT p;
			GetCursorPos(&p);
			ScreenToClient(w, &p);
			SetCursor(LoadCursor(NULL, clickable(hit_at(p.x, p.y)) ? IDC_HAND : IDC_ARROW));
			return TRUE;
		}
		break;
	case WM_RBUTTONUP: {
		if (cal_on || share_on) {
			return 0;
		}
		if (menu_on) { // a second right-click puts the menu away
			menu_on = false;
			InvalidateRect(w, NULL, FALSE);
			return 0;
		}
		int id = hit_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
		to_page(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &mvx, &mvy);
		open_menu(id >= APP_HIT ? id - APP_HIT : -1, mvx, mvy);
		play(SND_CLICK);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		int id = hit_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
		if (clickable(id)) {
			if (id != 2) { // the theme switch has its own sound
				play(SND_CLICK);
			}
			press(id);
		} else if (share_on) { // a click beside the card puts it away
			float vx, vy;
			to_page(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &vx, &vy);
			if (vx < share_cx || vx >= share_cx + SCW || vy < share_cy || vy >= share_cy + SCH) {
				play(SND_CLICK);
				share_close();
			}
		} else if (menu_on || pop_on) { // a click beside the menu or a list puts it away
			play(SND_CLICK);
			if (menu_on) {
				menu_on = false;
			} else {
				pop_on = false;
			}
			hov = -1;
			InvalidateRect(w, NULL, FALSE);
		} else if (cal_on) {
			play(SND_CLICK);
			open_cal(false); // a click beside the calendar closes it
		}
		return 0;
	}
	case WM_MOUSEWHEEL:
		if (menu_on) {
		} else if (pop_on && pop_kind != POP_LIMITS) { // the wheel pages a long list
			int k = pop_off + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -2 * POP_ROWS : 2 * POP_ROWS);
			if (k >= 0 && k < npop) {
				pop_off = k;
				InvalidateRect(w, NULL, FALSE);
			}
		} else if (cal_on) { // the wheel pages the calendar's months
			cal_month(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1);
		}
		return 0;
	case WM_KEYDOWN:
		if (share_on) { // the card takes the keys while it is open
			if (wp == VK_ESCAPE) {
				share_close();
			} else if (wp == 'C' && GetKeyState(VK_CONTROL) < 0) {
				share_copy();
			} else if (wp == VK_LEFT || wp == VK_RIGHT) { // its day or week, one back or on
				if (wp == VK_LEFT || cur_off() > 0) {
					shift(wp == VK_LEFT ? -1 : 1);
					reload();
					InvalidateRect(w, NULL, FALSE);
				}
			} else if (wp == 'D') {
				toggle_dusk();
			}
		} else if (wp == VK_ESCAPE && (menu_on || pop_on)) { // Esc closes the top thing first
			if (menu_on) {
				menu_on = false;
			} else {
				pop_on = false;
			}
			hov = -1;
			InvalidateRect(w, NULL, FALSE);
		} else if (menu_on) {
		} else if (wp == VK_ESCAPE && cal_on) {
			if (cal_pick) { // first Esc drops a half-picked range, the next closes
				cal_pick = 0;
				InvalidateRect(w, NULL, FALSE);
			} else {
				open_cal(false);
			}
		} else if (wp >= '1' && wp < '1' + NV) {
			cal_on = false;
			set_view((int)(wp - '1'));
		} else if (wp == 'D') {
			toggle_dusk();
		} else if (wp == 'S') {
			share_open(view == V_TODAY ? 0 : 1);
		} else if (wp == 'M') {
			set_sound(!sound_on);
		} else if (wp == VK_HOME) {
			pick(today_mid());
		} else if (wp == VK_LEFT) {
			click(0);
		} else if (wp == VK_RIGHT && cur_off() > 0) {
			click(1);
		}
		return 0;
	case WM_ACTIVATE:
		// the tracker writes every minute: reread when brought back to front, unless just read
		if (LOWORD(wp) != WA_INACTIVE && GetTickCount64() - loaded_at > 2000) {
			reload();
			InvalidateRect(w, NULL, FALSE);
		}
		break;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(w, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int)
{
	SetProcessDPIAware();
	if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2))) {
		return 1;
	}
	if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&dw))) {
		return 1;
	}
	for (int i = 0; i < F_N; i++) {
		dw->CreateTextFormat(fdefs[i].fam, NULL, fdefs[i].wt, DWRITE_FONT_STYLE_NORMAL, fdefs[i].st, fdefs[i].sz,
			L"en-us", &fm[i]);
		// the hero sentence sits on the figures below it, whether it takes one line or two
		fm[i]->SetParagraphAlignment(i == F_LEAD ? DWRITE_PARAGRAPH_ALIGNMENT_FAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
		if (i != F_LEAD) {
			fm[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
			// long app names end in an ellipsis instead of running into the next column
			IDWriteInlineObject *ell;
			if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(fm[i], &ell))) {
				DWRITE_TRIMMING tr = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
				fm[i]->SetTrimming(&tr, ell);
				ell->Release();
			}
		}
	}
	d2->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), NULL, 0, &ss);
	static const float dashes[2] = { 2.5f, 2 }; // in stroke widths
	d2->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
							  D2D1_LINE_JOIN_ROUND, 10, D2D1_DASH_STYLE_CUSTOM, 0),
		dashes, 2, &sdash);

	DWORD v = 0, sz = sizeof(v);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Dusk", RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS) {
		dusk = v ? 1 : 0;
	}
	sz = sizeof(v);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Sound", RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS) {
		sound_on = v != 0;
	}
	wchar_t me[MAX_PATH]; // where the browser extension's "Open Dwell" finds the viewer
	DWORD ml = GetModuleFileNameW(NULL, me, MAX_PATH);
	if (ml > 0 && ml < MAX_PATH) {
		RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\Dwell", L"Viewer", REG_SZ, me, (ml + 1) * sizeof(wchar_t));
	}
	// arguments: a view number ("viewer 1" opens on Today), "dusk" or "light" for this run only
	for (int i = 1; i < __argc; i++) {
		if (__argv[i][0] >= '1' && __argv[i][0] < '1' + NV && !__argv[i][1]) {
			view = __argv[i][0] - '1';
		} else if (!strcmp(__argv[i], "dusk")) {
			dusk = 1;
		} else if (!strcmp(__argv[i], "light")) {
			dusk = 0;
		}
	}
	use_theme(dusk);
	set_sel(today_mid());
	set_range(add_days(today_mid(), -29), today_mid()); // the Range view starts on the last 30 days
	reload();

	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.lpszClassName = L"DwellViewer";
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
		GetSystemMetrics(SM_CYICON), 0); // dwell.rc
	wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
		GetSystemMetrics(SM_CYSMICON), 0);
	if (!RegisterClassExW(&wc)) {
		return 1;
	}
	// as tall as the work area allows, as wide as the page needs at that height
	RECT wa;
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
	int k = GetDpiForSystem();
	int h = (int)((PAGE_H + 40) * k / 96);
	if (h > wa.bottom - wa.top) {
		h = wa.bottom - wa.top;
	}
	hw = CreateWindowW(wc.lpszClassName, L"Dwell", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 800, h, 0, 0,
		inst, 0);
	if (!hw) {
		return 1;
	}
	RECT wr, cr;
	GetWindowRect(hw, &wr);
	GetClientRect(hw, &cr);
	int fw = (wr.right - wr.left) - cr.right;
	int w = (int)(cr.bottom * WIDE_W / PAGE_H) + fw; // the wide page, with its side panel, where it fits
	if (w > wa.right - wa.left) {
		w = wa.right - wa.left;
	}
	SetWindowPos(hw, NULL, wa.left + (wa.right - wa.left - w) / 2, wa.top + (wa.bottom - wa.top - h) / 2, w, h,
		SWP_NOZORDER);
	set_caption();
	// hidden from the screen until the first frame is drawn, so it never opens blank
	BOOL cloak = TRUE;
	DwmSetWindowAttribute(hw, DWMWA_CLOAK, &cloak, sizeof(cloak));
	ShowWindow(hw, SW_SHOW);
	UpdateWindow(hw);
	cloak = FALSE;
	DwmSetWindowAttribute(hw, DWMWA_CLOAK, &cloak, sizeof(cloak));

	MSG m;
	while (GetMessageW(&m, 0, 0, 0) > 0) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	return 0;
}
