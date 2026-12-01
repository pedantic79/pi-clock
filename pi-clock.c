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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>

#define SIDE_SCALE 0.44 /* AM/PM + seconds column, relative to H:MM digits */
#define DATE_SCALE 0.30 /* date size relative to the H:MM digits */
#define FILL_W 0.92     /* max fraction of screen width the clock may use */
#define FILL_H 0.85     /* max fraction of screen height */

static struct {
	const char *font, *datefont, *fg, *datefg, *bg, *datefmt;
	int h24, seconds, date;
} opt = {
	.font = "ABeeZee",
	.datefont = "ABeeZee",
	.fg = "#ff0000",
	.datefg = "#b20000",
	.bg = "#000000",
	.datefmt = "%A - %B %-d",
	.h24 = 0, .seconds = 1, .date = 1,
};

static Display *dpy;
static int scr, W, H;
static Window root, win;
static Pixmap pix;
static XftDraw *xd;
static XftColor c_fg, c_date, c_bg;
static XftFont *f_time, *f_side, *f_date;

/* layout metrics, recomputed whenever the screen size changes */
static int cell_w, colon_w, date_gap;
static int side_cell, side_gap, side_top; /* the AM/PM-over-seconds column */
static int digit_top, digit_h, base_y, date_base_y;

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
	f_time = f_side = f_date = NULL;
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

/* Open fonts with the H:MM digits at `px` pixels; return the size of the
 * widest possible clock line and of the whole (clock + date) block.
 *
 *   H:MM  AM        big hours and minutes, with a small column on the right:
 *         ss        AM/PM top-aligned, seconds baseline-aligned
 *   Weekday - Month day
 */
static void open_fonts(double px, int *bw, int *bh)
{
	XGlyphInfo e;

	close_fonts();
	f_time = font_at(opt.font, px);
	f_side = font_at(opt.font, px * SIDE_SCALE);
	f_date = font_at(opt.datefont, px * DATE_SCALE);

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
	*bh = digit_h;
	date_gap = 0;
	if (opt.date) {
		date_gap = digit_h * 0.30;
		*bh += date_gap + f_date->ascent + f_date->descent;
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
	date_base_y = top + digit_h + date_gap + (opt.date ? f_date->ascent : 0);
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
		XftDrawStringUtf8(xd, &c_fg, f, x + (w - extents(f, s).xOff) / 2, y,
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

static void render(const char *hm, const char *ampm, const char *secs, const char *date)
{
	int tw = 0, x;

	XftDrawRect(xd, &c_bg, 0, 0, W, H);

	for (const char *p = hm; *p; p++)
		tw += *p == ':' ? colon_w : cell_w;
	x = (W - (tw + (ampm || secs ? side_gap + side_width(ampm, secs) : 0))) / 2;
	draw_cells(f_time, cell_w, x, base_y, hm);
	x += tw + side_gap;

	if (ampm) /* top-aligned with the big digits */
		XftDrawStringUtf8(xd, &c_fg, f_side, x, base_y - digit_top + side_top,
		                  (const FcChar8 *)ampm, strlen(ampm));
	if (secs) /* baseline-aligned with the big digits */
		draw_cells(f_side, side_cell, x, base_y, secs);
	if (date) {
		int dw = extents(f_date, date).xOff;
		XftDrawStringUtf8(xd, &c_date, f_date, (W - dw) / 2, date_base_y,
		                  (const FcChar8 *)date, strlen(date));
	}
	show();
}

/* Redraw if the displayed text changed (or `force`). */
static void tick(int force)
{
	static char last_t[32], last_d[256];
	char t[32], hm[16], secs[4], d[256] = "";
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

	if (!force && !strcmp(t, last_t) && !strcmp(d, last_d))
		return;
	snprintf(last_t, sizeof last_t, "%s", t);
	snprintf(last_d, sizeof last_d, "%s", d);
	render(hm, ampm, opt.seconds ? secs : NULL, opt.date ? d : NULL);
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
		else usage();

		if (val) {
			if (++i >= argc) usage();
			*val = argv[i];
		}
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
