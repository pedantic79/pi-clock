/*
 * pi-clock: a full-screen, border-less, cursor-less clock for bare X11.
 *
 * Needs no window manager or browser. Draws the time (and optionally the date)
 * centred on the screen, scaled to fill it, and keeps the screen from blanking.
 *
 * Build: make        Run: pi-clock [options]   (see -h)
 */
#define _DEFAULT_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <X11/extensions/dpms.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>

#define SIDE_SCALE 0.44 /* AM/PM + seconds column, relative to H:MM digits */
#define DATE_SCALE 0.30 /* date size relative to the H:MM digits */
#define SUN_SCALE 0.12  /* sunrise/sunset line size relative to the H:MM digits */
#define FILL_W 0.92     /* max fraction of screen width the clock may use */
#define FILL_H 0.85     /* max fraction of screen height */

static struct {
	const char *font, *datefont, *fg, *datefg, *dayfg, *daydatefg, *bg, *datefmt;
	const char *lat_s, *lon_s;
	double lat, lon;
	int h24, seconds, date, sun, suntimes;
} opt = {
	.font = "ABeeZee",
	.datefont = "ABeeZee",
	.fg = "#ff0000",
	.datefg = "#b20000",
	.dayfg = "#0088f8",
	.daydatefg = "#005fae",
	.bg = "#000000",
	.datefmt = "%A - %B %-d",
	.h24 = 0, .seconds = 1, .date = 1, .sun = 0, .suntimes = 1,
};

static Display *dpy;
static int scr, W, H;
static Window root, win;
static Pixmap pix;
static XftDraw *xd;
static XftColor c_fg, c_date, c_dayfg, c_daydate, c_bg;
static XftColor *cur_fg = &c_fg, *cur_date = &c_date; /* night or day colors */
static XftFont *f_time, *f_side, *f_date, *f_sun;

/* layout metrics, recomputed whenever the screen size changes */
static int cell_w, colon_w;
static int side_cell, side_gap, side_top; /* the AM/PM-over-seconds column */
static int digit_top, digit_h, base_y, date_base_y, sun_base_y;

static void die(const char *msg, const char *arg)
{
	fprintf(stderr, "pi-clock: %s%s\n", msg, arg ? arg : "");
	exit(1);
}

static XftFont *font_at(const char *name, double px)
{
	char buf[512];
	XftFont *f;

	snprintf(buf, sizeof buf, "%s:pixelsize=%.1f", name, px);
	if (!(f = XftFontOpenName(dpy, scr, buf)))
		die("cannot open font ", buf);
	return f;
}

static XGlyphInfo extents(XftFont *f, const char *s)
{
	XGlyphInfo e;
	XftTextExtentsUtf8(dpy, f, (const FcChar8 *)s, strlen(s), &e);
	return e;
}

static void close_fonts(void)
{
	if (f_time) XftFontClose(dpy, f_time);
	if (f_side) XftFontClose(dpy, f_side);
	if (f_date) XftFontClose(dpy, f_date);
	if (f_sun) XftFontClose(dpy, f_sun);
	f_time = f_side = f_date = f_sun = NULL;
}

static int max_digit_w(XftFont *f)
{
	int max = 0;

	for (char d = '0'; d <= '9'; d++) {
		char s[2] = { d, 0 };
		int w = extents(f, s).xOff;
		if (w > max) max = w;
	}
	return max;
}

static int has_side(void) { return !opt.h24 || opt.seconds; }
static int has_sunline(void) { return opt.sun && opt.suntimes; }

/* Open fonts with the H:MM digits at `px` pixels; return the size of the
 * widest possible clock line and of the whole (clock + date) block.
 *
 *   H:MM  AM        big hours and minutes, with a small column on the right:
 *         ss        AM/PM top-aligned, seconds baseline-aligned
 *   Weekday - Month day
 *   Sunset 5:32 PM               (or the next sunrise, after dark)
 */
static void open_fonts(double px, int *bw, int *bh)
{
	XGlyphInfo e;

	close_fonts();
	f_time = font_at(opt.font, px);
	f_side = font_at(opt.font, px * SIDE_SCALE);
	f_date = font_at(opt.datefont, px * DATE_SCALE);
	if (has_sunline())
		f_sun = font_at(opt.datefont, px * SUN_SCALE);

	/* Every digit gets the same cell width so the clock doesn't jitter. */
	cell_w = max_digit_w(f_time);
	colon_w = extents(f_time, ":").xOff;
	e = extents(f_time, "0123456789");
	digit_top = e.y;
	digit_h = e.height;
	*bw = 4 * cell_w + colon_w;

	if (has_side()) {
		int w = 0;
		side_cell = max_digit_w(f_side);
		side_top = extents(f_side, opt.h24 ? "0123456789" : "AMP0123456789").y;
		side_gap = px * 0.12;
		if (opt.seconds)
			w = 2 * side_cell;
		if (!opt.h24) {
			int a = extents(f_side, "AM").xOff, p = extents(f_side, "PM").xOff;
			if (a > w) w = a;
			if (p > w) w = p;
		}
		*bw += side_gap + w;
	}
	/* Baselines below are offsets from the top of the block; layout() adds it. */
	*bh = digit_h;
	if (opt.date) {
		date_base_y = *bh + digit_h * 0.30 + f_date->ascent;
		*bh = date_base_y + f_date->descent;
	}
	if (has_sunline()) {
		sun_base_y = *bh + digit_h * (opt.date ? 0.12 : 0.30) + f_sun->ascent;
		*bh = sun_base_y + f_sun->descent;
	}
}

static void layout(void)
{
	double maxw = W * FILL_W, maxh = H * FILL_H, px = 100, sw, sh;
	int bw, bh, top;

	open_fonts(px, &bw, &bh);
	sw = maxw / bw;
	sh = maxh / bh;
	px *= sw < sh ? sw : sh;
	/* Glyph metrics don't scale perfectly linearly; shrink until it fits. */
	for (int i = 0; i < 20; i++) {
		open_fonts(px, &bw, &bh);
		if (bw <= maxw && bh <= maxh)
			break;
		px *= 0.97;
	}
	top = (H - bh) / 2;
	base_y = top + digit_top;
	date_base_y += top;
	sun_base_y += top;
}

static void make_surface(void)
{
	if (xd) XftDrawDestroy(xd);
	if (pix) XFreePixmap(dpy, pix);
	pix = XCreatePixmap(dpy, win, W, H, DefaultDepth(dpy, scr));
	xd = XftDrawCreate(dpy, pix, DefaultVisual(dpy, scr), DefaultColormap(dpy, scr));
	layout();
}

static void show(void)
{
	XCopyArea(dpy, pix, win, DefaultGC(dpy, scr), 0, 0, W, H, 0, 0);
	XFlush(dpy);
}

static void draw_cells(XftFont *f, int cell, int x, int y, const char *t)
{
	for (const char *p = t; *p; p++) {
		char s[2] = { *p, 0 };
		int w = *p == ':' ? colon_w : cell;
		XftDrawStringUtf8(xd, cur_fg, f, x + (w - extents(f, s).xOff) / 2, y,
		                  (const FcChar8 *)s, 1);
		x += w;
	}
}

static int side_width(const char *ampm, const char *secs)
{
	int w = secs ? 2 * side_cell : 0;
	if (ampm && extents(f_side, ampm).xOff > w)
		w = extents(f_side, ampm).xOff;
	return w;
}

static void center_text(XftColor *c, XftFont *f, int y, const char *s)
{
	XftDrawStringUtf8(xd, c, f, (W - extents(f, s).xOff) / 2, y,
	                  (const FcChar8 *)s, strlen(s));
}

static void render(const char *hm, const char *ampm, const char *secs, const char *date,
                   const char *sun)
{
	int tw = 0, x;

	XftDrawRect(xd, &c_bg, 0, 0, W, H);

	for (const char *p = hm; *p; p++)
		tw += *p == ':' ? colon_w : cell_w;
	x = (W - (tw + (ampm || secs ? side_gap + side_width(ampm, secs) : 0))) / 2;
	draw_cells(f_time, cell_w, x, base_y, hm);
	x += tw + side_gap;

	if (ampm) /* top-aligned with the big digits */
		XftDrawStringUtf8(xd, cur_fg, f_side, x, base_y - digit_top + side_top,
		                  (const FcChar8 *)ampm, strlen(ampm));
	if (secs) /* baseline-aligned with the big digits */
		draw_cells(f_side, side_cell, x, base_y, secs);
	if (date)
		center_text(cur_date, f_date, date_base_y, date);
	if (sun && *sun)
		center_text(cur_date, f_sun, sun_base_y, sun);
	show();
}

enum { SUN_RISES, SUN_ALWAYS_UP, SUN_ALWAYS_DOWN };

/* Sunrise and sunset on the calendar day `day`, for opt.lat/opt.lon.
 * Uses the sunrise equation (as in NOAA's calculator), good to about a minute.
 * https://en.wikipedia.org/wiki/Sunrise_equation */
static int sun_times(const struct tm *day, time_t *rise, time_t *set)
{
	const double rad = M_PI / 180, j2000 = 946728000; /* 2000-01-01 12:00 UTC */
	struct tm noon = { .tm_year = day->tm_year, .tm_mon = day->tm_mon,
	                   .tm_mday = day->tm_mday, .tm_hour = 12 };
	double n = round((timegm(&noon) - j2000) / 86400); /* days since J2000 */
	double j = n + 0.0008 - opt.lon / 360;            /* mean solar noon */
	double m = fmod(357.5291 + 0.98560028 * j, 360);  /* mean anomaly */
	double c = 1.9148 * sin(m * rad) + 0.0200 * sin(2 * m * rad) + 0.0003 * sin(3 * m * rad);
	double l = fmod(m + c + 180 + 102.9372, 360);      /* ecliptic longitude */
	double transit = j + 0.0053 * sin(m * rad) - 0.0069 * sin(2 * l * rad);
	double sin_d = sin(l * rad) * sin(23.4397 * rad);  /* declination */
	double cos_d = sqrt(1 - sin_d * sin_d);
	double cos_w = (sin(-0.833 * rad) - sin(opt.lat * rad) * sin_d) /
	               (cos(opt.lat * rad) * cos_d);
	double w;

	if (cos_w > 1)
		return SUN_ALWAYS_DOWN;
	if (cos_w < -1)
		return SUN_ALWAYS_UP;
	w = acos(cos_w) / rad / 360; /* half the day length, in days */
	*rise = j2000 + (transit - w) * 86400;
	*set = j2000 + (transit + w) * 86400;
	return SUN_RISES;
}

static void fmt_event(char *line, size_t len, const char *what, time_t t)
{
	struct tm tm;
	char hm[32];

	localtime_r(&t, &tm);
	strftime(hm, sizeof hm, opt.h24 ? "%H:%M" : "%-I:%M %p", &tm);
	snprintf(line, len, "%s %s", what, hm);
}

/* Is the sun up now? Also puts the next sunrise or sunset into `line`
 * (empty during polar day or night). Looks at yesterday, today and tomorrow
 * so the answer is right even when the local calendar day and the solar day
 * don't line up. */
static int sun_up(time_t now, const struct tm *tm, char *line, size_t len)
{
	static int last_year = -1, last_yday = -1, kind[3];
	static time_t rise[3], set[3];
	const char *what = NULL;
	time_t next = 0;
	int up = 0;

	if (tm->tm_year != last_year || tm->tm_yday != last_yday) {
		last_year = tm->tm_year;
		last_yday = tm->tm_yday;
		for (int i = 0; i < 3; i++) {
			struct tm d = *tm;
			d.tm_mday += i - 1; /* timegm() in sun_times() normalizes this */
			kind[i] = sun_times(&d, &rise[i], &set[i]);
		}
	}
	for (int i = 0; i < 3; i++) {
		if (kind[i] != SUN_RISES)
			continue;
		if (now >= rise[i] && now < set[i])
			up = 1;
		if (rise[i] > now && (!what || rise[i] < next))
			what = "Sunrise", next = rise[i];
		if (set[i] > now && (!what || set[i] < next))
			what = "Sunset", next = set[i];
	}
	line[0] = 0;
	if (what)
		fmt_event(line, len, what, next);
	return up || kind[1] == SUN_ALWAYS_UP;
}

/* Redraw if the displayed text changed (or `force`). */
static void tick(int force)
{
	static char last_t[32], last_d[256], last_sun[64];
	static int last_day = -1;
	char t[32], hm[16], secs[4], d[256] = "", sun[64] = "";
	int day = 0;
	const char *ampm = NULL;
	time_t now = time(NULL);
	struct tm tm;

	localtime_r(&now, &tm);
	if (opt.h24) {
		snprintf(hm, sizeof hm, "%02d:%02d", tm.tm_hour, tm.tm_min);
	} else {
		snprintf(hm, sizeof hm, "%d:%02d", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12, tm.tm_min);
		ampm = tm.tm_hour < 12 ? "AM" : "PM";
	}
	snprintf(secs, sizeof secs, "%02d", tm.tm_sec);
	snprintf(t, sizeof t, "%s %s %s", hm, ampm ? ampm : "", opt.seconds ? secs : "");
	if (opt.date)
		strftime(d, sizeof d, opt.datefmt, &tm);

	if (opt.sun)
		day = sun_up(now, &tm, sun, sizeof sun);
	cur_fg = day ? &c_dayfg : &c_fg;
	cur_date = day ? &c_daydate : &c_date;

	if (!force && !strcmp(t, last_t) && !strcmp(d, last_d) && !strcmp(sun, last_sun) &&
	    day == last_day)
		return;
	snprintf(last_t, sizeof last_t, "%s", t);
	snprintf(last_d, sizeof last_d, "%s", d);
	snprintf(last_sun, sizeof last_sun, "%s", sun);
	last_day = day;
	render(hm, ampm, opt.seconds ? secs : NULL, opt.date ? d : NULL,
	       has_sunline() ? sun : NULL);
}

static void color(const char *name, XftColor *c)
{
	if (!XftColorAllocName(dpy, DefaultVisual(dpy, scr), DefaultColormap(dpy, scr), name, c))
		die("cannot allocate color ", name);
}

static void hide_cursor(void)
{
	static char zero[1];
	XColor black = { 0 };
	Pixmap bm = XCreateBitmapFromData(dpy, win, zero, 1, 1);
	Cursor c = XCreatePixmapCursor(dpy, bm, bm, &black, &black, 0, 0);
	XDefineCursor(dpy, win, c);
	XFreePixmap(dpy, bm);
}

static void no_blanking(void)
{
	int ev, err;

	XSetScreenSaver(dpy, 0, 0, DontPreferBlanking, AllowExposures);
	if (DPMSQueryExtension(dpy, &ev, &err) && DPMSCapable(dpy))
		DPMSDisable(dpy);
}

static void usage(void)
{
	fputs("usage: pi-clock [options]\n"
	      "  -24            24-hour time (default: 12-hour with AM/PM)\n"
	      "  -noseconds     hide seconds\n"
	      "  -nodate        hide the date\n"
	      "  -datefmt FMT   strftime(3) date format (default \"%A - %B %-d\")\n"
	      "  -font PAT      fontconfig pattern for the time (default \"ABeeZee\")\n"
	      "  -datefont PAT  fontconfig pattern for the date (default \"ABeeZee\")\n"
	      "  -fg COLOR      time color (default #ff0000)\n"
	      "  -datefg COLOR  date color (default #b20000)\n"
	      "  -bg COLOR      background color (default #000000)\n"
	      "  -lat DEG -lon DEG\n"
	      "                 your location (north and east positive): use the day colors\n"
	      "                 between sunrise and sunset, and show the next one under the date\n"
	      "  -dayfg COLOR   daytime time color (default #0088f8)\n"
	      "  -daydatefg COLOR\n"
	      "                 daytime date color (default #005fae)\n"
	      "  -nosuntimes    keep the day colors but hide the next sunrise/sunset\n"
	      "Press q or Escape to quit.\n", stderr);
	exit(2);
}

static void parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char **val = NULL;

		if (!strcmp(a, "-24")) opt.h24 = 1;
		else if (!strcmp(a, "-noseconds")) opt.seconds = 0;
		else if (!strcmp(a, "-nodate")) opt.date = 0;
		else if (!strcmp(a, "-datefmt")) val = &opt.datefmt;
		else if (!strcmp(a, "-font")) val = &opt.font;
		else if (!strcmp(a, "-datefont")) val = &opt.datefont;
		else if (!strcmp(a, "-fg")) val = &opt.fg;
		else if (!strcmp(a, "-datefg")) val = &opt.datefg;
		else if (!strcmp(a, "-bg")) val = &opt.bg;
		else if (!strcmp(a, "-dayfg")) val = &opt.dayfg;
		else if (!strcmp(a, "-daydatefg")) val = &opt.daydatefg;
		else if (!strcmp(a, "-lat")) val = &opt.lat_s;
		else if (!strcmp(a, "-lon")) val = &opt.lon_s;
		else if (!strcmp(a, "-nosuntimes")) opt.suntimes = 0;
		else usage();

		if (val) {
			if (++i >= argc) usage();
			*val = argv[i];
		}
	}

	if (!opt.lat_s != !opt.lon_s)
		die("-lat and -lon must be given together", NULL);
	if (opt.lat_s) {
		char *end1, *end2;
		opt.lat = strtod(opt.lat_s, &end1);
		opt.lon = strtod(opt.lon_s, &end2);
		if (*end1 || *end2 || end1 == opt.lat_s || end2 == opt.lon_s ||
		    fabs(opt.lat) > 90 || fabs(opt.lon) > 180)
			die("bad -lat/-lon: ", opt.lat_s);
		opt.sun = 1;
	}
}

int main(int argc, char **argv)
{
	XSetWindowAttributes wa;
	XClassHint ch = { "pi-clock", "PiClock" };
	int fd;

	setlocale(LC_ALL, "");
	parse_args(argc, argv);

	if (!(dpy = XOpenDisplay(NULL)))
		die("cannot open display ", getenv("DISPLAY"));
	scr = DefaultScreen(dpy);
	root = RootWindow(dpy, scr);
	W = DisplayWidth(dpy, scr);
	H = DisplayHeight(dpy, scr);

	color(opt.fg, &c_fg);
	color(opt.datefg, &c_date);
	color(opt.dayfg, &c_dayfg);
	color(opt.daydatefg, &c_daydate);
	color(opt.bg, &c_bg);

	/* override_redirect: no window manager decorations, even if one runs. */
	wa.override_redirect = True;
	wa.background_pixel = c_bg.pixel;
	wa.event_mask = ExposureMask | KeyPressMask;
	win = XCreateWindow(dpy, root, 0, 0, W, H, 0, CopyFromParent, InputOutput,
	                    CopyFromParent, CWOverrideRedirect | CWBackPixel | CWEventMask, &wa);
	XStoreName(dpy, win, "pi-clock");
	XSetClassHint(dpy, win, &ch);
	XSelectInput(dpy, root, StructureNotifyMask); /* screen resize (xrandr) */
	hide_cursor();
	no_blanking();
	XMapRaised(dpy, win);
	XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);

	make_surface();
	tick(1);

	fd = ConnectionNumber(dpy);
	for (;;) {
		struct timeval now, tv;
		fd_set fds;

		while (XPending(dpy)) {
			XEvent ev;
			XNextEvent(dpy, &ev);
			if (ev.type == Expose && ev.xexpose.count == 0) {
				show();
			} else if (ev.type == KeyPress) {
				KeySym k = XLookupKeysym(&ev.xkey, 0);
				if (k == XK_q || k == XK_Escape)
					goto out;
			} else if (ev.type == ConfigureNotify && ev.xconfigure.window == root &&
			           (ev.xconfigure.width != W || ev.xconfigure.height != H)) {
				W = ev.xconfigure.width;
				H = ev.xconfigure.height;
				XMoveResizeWindow(dpy, win, 0, 0, W, H);
				make_surface();
				tick(1);
			}
		}
		tick(0);

		/* Sleep until just after the next whole second, or an X event. */
		gettimeofday(&now, NULL);
		tv.tv_sec = 0;
		tv.tv_usec = 1000000 - now.tv_usec + 2000;
		if (tv.tv_usec >= 1000000) {
			tv.tv_sec = 1;
			tv.tv_usec -= 1000000;
		}
		FD_ZERO(&fds);
		FD_SET(fd, &fds);
		select(fd + 1, &fds, NULL, NULL, &tv);
	}
out:
	close_fonts();
	XCloseDisplay(dpy);
	return 0;
}
