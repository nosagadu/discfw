#include "mpdc.h"
#include "ui.h"

#include <disc/lyrics.h>
#include <disc/settings.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARC_R 171
#define ARC_SEG 64
#define ARC_A0 125 /* degrees (0 = east, clockwise): between prev and play, elapsed side */
#define ARC_A1 415 /* 55° + 360: between play and next; sweep passes the top */
#define COVER 172
#define VINYL 180
#define LABEL 86
#define SRC 360
#define SCRUB_MS_PER_TURN 60000

struct np {
	lv_obj_t *scr, *ring, *prog, *bar, *time, *time_l, *time_r, *fmt, *box, *img, *disc, *title, *artist, *play_lbl, *seek_lbl;
	lv_obj_t *btn[5];
	lv_obj_t *arc_t[48], *arc_a[48];
	int arc_tn, arc_an;
	bool arc_mode;
	lv_point_precise_t track_pts[ARC_SEG + 1], prog_pts[ARC_SEG + 1];
	lv_timer_t *anim;
	int angle, mode;
	bool scrub;
	unsigned scrub_start, scrub_target;
	float scrub_last, scrub_acc;
};

enum { CM_NONE, CM_STATIC, CM_ROTATING, CM_VINYL };

static unsigned total_ms(void)
{
	return app.mpd.total_ms ? app.mpd.total_ms : app.mpd.cur.duration_ms;
}

/* Top edge arc from the elapsed side (ARC_A0) over the top of the
   screen to the total side (ARC_A1 + 360). A polyline, not lv_arc:
   lv_arc only sweeps clockwise from its rotation, which would fill
   this segment right-to-left; the line fills left-to-right as asked. */
static int arc_fill(struct np *n, lv_point_precise_t *pts, float frac)
{
	int cnt = (int)(frac * ARC_SEG + 0.5f);

	(void)n;
	if (cnt < 1)
		cnt = 1;
	for (int i = 0; i <= cnt; i++) {
		float a = (ARC_A0 + (ARC_A1 - ARC_A0) * frac * (cnt ? (float)i / cnt : 0.0f)) * (float)M_PI / 180.0f;

		pts[i].x = SCR_R + (lv_coord_t)(ARC_R * cosf(a) + 0.5f);
		pts[i].y = SCR_R + (lv_coord_t)(ARC_R * sinf(a) + 0.5f);
	}
	return cnt + 1;
}

static void arc_set(struct np *n, int permille)
{
	lv_line_set_points(n->prog, n->prog_pts, arc_fill(n, n->prog_pts, permille / 1000.0f));
}

static int utf8_len1(const char *p)
{
	unsigned char c = (unsigned char)*p;

	return c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 1;
}

/* Text bent along a circle: one label per character, centred on
   mid_deg (0 = east, clockwise with y down), travelling dir (+1 top
   arc, -1 bottom arc so it still reads left-to-right). Replaces the
   previous group in objs. */
static void arc_text_build(lv_obj_t *scr, const lv_font_t *font, lv_color_t color, int cx, int cy, int radius,
			   float mid_deg, int dir, const char *text, lv_obj_t **objs, int *outn, int max)
{
	lv_point_t sz;
	float total_ang, adv = 0, start;
	const char *p = text;
	int n = 0;

	for (int i = 0; i < *outn; i++)
		lv_obj_delete(objs[i]);
	*outn = 0;
	lv_text_get_size(&sz, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	total_ang = (float)sz.x / radius;
	start = mid_deg * (float)M_PI / 180.0f - dir * total_ang / 2.0f;
	while (*p && n < max) {
		int len = utf8_len1(p);
		char ch[5];
		lv_point_t csz;
		lv_obj_t *l;
		float ang, x, y;
		int w, h;

		if (len > 4)
			len = 4;
		memcpy(ch, p, len);
		ch[len] = 0;
		lv_text_get_size(&csz, ch, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
		{
			/* Spaces get a fixed advance: a lone-space label (and its
			   measured width) collapses to zero, merging words. */
			float chw = (float)csz.x / radius;

			if (len == 1 && ch[0] == ' ')
				chw = lv_font_get_line_height(font) * 0.34f / radius;
			ang = start + dir * (adv + chw / 2.0f);
			adv += chw;
		}
		if (len == 1 && ch[0] == ' ') {
			p += len;
			continue;
		}
		x = cx + radius * cosf(ang);
		y = cy + radius * sinf(ang);
		l = lv_label_create(scr);
		lv_obj_set_style_text_font(l, font, 0);
		lv_obj_set_style_text_color(l, color, 0);
		lv_label_set_text(l, ch);
		lv_obj_set_clickable(l, false);
		lv_obj_update_layout(l);
		w = lv_obj_get_width(l);
		h = lv_obj_get_height(l);
		lv_obj_set_pos(l, (int)(x - w / 2.0f), (int)(y - h / 2.0f));
		lv_obj_set_style_transform_pivot_x(l, LV_PCT(50), 0);
		lv_obj_set_style_transform_pivot_y(l, LV_PCT(50), 0);
		lv_obj_set_style_transform_rotation(l, (int32_t)((ang * 180.0f / (float)M_PI - mid_deg) * 10.0f), 0);
		objs[n++] = l;
		p += len;
	}
	*outn = n;
}

/* Title over the cover circle, artist under it, both bent along it. */
static void arc_update_texts(struct np *n, const char *title, const char *artist)
{
	lv_point_t sz;
	const lv_font_t *tf = app.font.l;

	if (!n->arc_mode)
		return;
	lv_text_get_size(&sz, title, tf, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	if (sz.x > 102 * 2.4f) /* too wide for the arc: drop a font size */
		tf = app.font.m;
	arc_text_build(n->scr, tf, lv_color_white(), SCR_R, SCR_R - 30, 102, 270, 1, title, n->arc_t, &n->arc_tn, 48);
	arc_text_build(n->scr, app.font.s, lv_color_hex(0xb0b0b0), SCR_R, SCR_R - 30, 102, 90, -1, artist, n->arc_a, &n->arc_an, 48);
}

static void update_time(struct np *n)
{
	char a[16], b[16];
	unsigned e = mpd_elapsed_now(), t = total_ms();
	int permille = t ? (int)((uint64_t)e * 1000 / t) : 0;

	if (n->scrub)
		return;
	if (app.mpd.state == PS_STOP || app.mpd.state == PS_UNKNOWN) {
		lv_label_set_text(n->time, "");
		lv_label_set_text(n->time_l, "");
		lv_label_set_text(n->time_r, "");
		arc_set(n, 0);
		lv_bar_set_value(n->bar, 0, LV_ANIM_OFF);
		return;
	}
	lv_label_set_text_fmt(n->time, "%s / %s", fmt_time(a, sizeof(a), e), t ? fmt_time(b, sizeof(b), t) : "--:--");
	lv_label_set_text_fmt(n->time_l, "%s", fmt_time(a, sizeof(a), e));
	lv_label_set_text_fmt(n->time_r, "%s", t ? fmt_time(b, sizeof(b), t) : "--:--");
	arc_set(n, permille);
	lv_bar_set_value(n->bar, permille, LV_ANIM_OFF);
}

static const char *rate_bits(char *buf, size_t len)
{
	unsigned b = app.mpd.bits;
	int n = snprintf(buf, len, "%u.%u kHz", app.mpd.rate / 1000, app.mpd.rate % 1000 / 100);

	if (b == MPD_SAMPLE_FORMAT_FLOAT)
		snprintf(buf + n, len - n, " / float");
	else if (b && b <= 32)
		snprintf(buf + n, len - n, " / %u bit", b);
	return buf;
}

static void update_format(struct np *n)
{
	const char *uri = app.mpd.cur.uri, *dot = strrchr(uri, '.');
	char ext[8] = "", rb[48], buf[128];

	if (dot && strlen(dot) < sizeof(ext))
		for (int i = 0; dot[i + 1]; i++)
			ext[i] = (char)(dot[i + 1] >= 'a' && dot[i + 1] <= 'z' ? dot[i + 1] - 32 : dot[i + 1]), ext[i + 1] = 0;
	if (n->arc_mode) {
		/* Straight two-liner between prev/next: format, then rate. */
		if (!app.mpd.rate)
			snprintf(buf, sizeof(buf), "%s", ext);
		else if (ext[0]) {
			const char *r = rate_bits(rb, sizeof(rb));
			char compact[48];
			int o = 0;

			for (const char *p = r; *p && o < (int)sizeof(compact) - 1; p++)
				if (*p != ' ')
					compact[o++] = *p;
			compact[o] = 0;
			snprintf(buf, sizeof(buf), "%s\n%s %s", ext, compact, ui_out_symbol());
		}
		else
			snprintf(buf, sizeof(buf), "%s %s", rate_bits(rb, sizeof(rb)), ui_out_symbol());
	} else if (!app.mpd.rate) {
		snprintf(buf, sizeof(buf), "%s", ext);
	} else {
		snprintf(buf, sizeof(buf), "%s  %s  %s", ext, rate_bits(rb, sizeof(rb)), ui_out_symbol());
	}
	lv_label_set_text(n->fmt, buf);
}

static bool animate(struct np *n)
{
	char key[48];

	snprintf(key, sizeof(key), "power.%s.anim", app.sys.profile[0] ? app.sys.profile : "balanced");
	return !n->scrub && (n->mode == CM_ROTATING || n->mode == CM_VINYL) && app.mpd.state == PS_PLAY && app.sys.screen_on &&
	       lv_screen_active() == n->scr && !ui_modal_active() && set_get_bool(key);
}

static void anim_cb(lv_timer_t *t)
{
	struct np *n = lv_timer_get_user_data(t);
	int fps = set_get_int("ui.anim_fps");
	int per_s = n->mode == CM_VINYL ? 2000 : 300;

	if (!animate(n))
		return;
	n->angle = (n->angle + per_s / (fps > 0 ? fps : 10)) % 3600;
	lv_image_set_rotation(n->img, n->angle);
}

static void update_anim(struct np *n)
{
	int fps = set_get_int("ui.anim_fps");

	if (animate(n)) {
		if (!n->anim)
			n->anim = lv_timer_create(anim_cb, 1000 / (fps > 0 ? fps : 10), n);
	} else if (n->anim) {
		lv_timer_delete(n->anim);
		n->anim = NULL;
	}
}

static void update_cover(struct np *n)
{
	const lv_image_dsc_t *c = cover_current();
	int size = n->mode == CM_VINYL ? LABEL : COVER;

	{
		lv_color_t na = np_accent();
		bool cov = set_get_enum("ui.accent_cover") != 0;

		lv_obj_set_style_line_color(n->prog, na, 0);
		lv_obj_set_style_bg_color(n->bar, na, LV_PART_INDICATOR);
		for (int i = 0; i < 3; i++) {
			lv_obj_t *b = n->btn[i];

			if (!b)
				continue;
			if (i != 1 && n->arc_mode) {
				/* prev/next in arc mode: transparent resting bg,
				   icon in the accent, translucent accent flash. */
				lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
				lv_obj_set_style_bg_color(b, na, LV_STATE_PRESSED);
				lv_obj_set_style_bg_opa(b, LV_OPA_40, LV_STATE_PRESSED);
				lv_obj_set_style_text_color(lv_obj_get_child(b, 0), na, 0);
				continue;
			}
			lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
			lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_white(), 0);
			lv_obj_set_style_bg_color(b, cov ? na : lv_color_hex(0x2a2a2a), 0);
			lv_obj_set_style_bg_color(b, cov ? na : app.accent, LV_STATE_PRESSED);
			lv_obj_set_style_bg_opa(b, cov ? LV_OPA_70 : LV_OPA_COVER, LV_STATE_PRESSED);
		}
		for (int i = 3; i < 5; i++)
			if (n->btn[i])
				lv_obj_set_style_bg_color(n->btn[i], app.accent, LV_STATE_PRESSED);
	}
	if (n->mode == CM_NONE)
		return;
	if (!c)
		c = n->mode == CM_VINYL ? vinyl_label() : cover_placeholder();
	lv_image_set_src(n->img, c);
	lv_image_set_pivot(n->img, c->header.w / 2, c->header.h / 2);
	lv_image_set_scale(n->img, 256 * size / (c->header.w ? c->header.w : SRC));
	lv_obj_center(n->img);
}

static void layout_mode(struct np *n)
{
	bool bar = set_get_enum("ui.progress") == 1;

	n->mode = set_get_enum("ui.cover_mode");
	lv_obj_set_hidden(n->box, n->mode == CM_NONE);
	lv_obj_set_hidden(n->disc, n->mode != CM_VINYL);
	lv_obj_set_hidden(n->ring, bar);
	lv_obj_set_hidden(n->prog, bar);
	lv_obj_set_hidden(n->bar, !bar);
	lv_obj_set_hidden(n->time, !bar);
	lv_obj_set_hidden(n->time_l, bar);
	lv_obj_set_hidden(n->time_r, bar);
	n->arc_mode = !bar;
	lv_obj_set_hidden(n->title, !bar);
	lv_obj_set_hidden(n->artist, !bar);
	for (int i = 0; i < n->arc_tn; i++)
		lv_obj_set_hidden(n->arc_t[i], bar);
	for (int i = 0; i < n->arc_an; i++)
		lv_obj_set_hidden(n->arc_a[i], bar);
	if (n->mode == CM_VINYL) {
		lv_obj_set_size(n->box, LABEL, LABEL);
		lv_obj_set_style_radius(n->box, LV_RADIUS_CIRCLE, 0);
		lv_image_set_src(n->disc, vinyl_disc());
		lv_image_set_scale(n->disc, 256 * VINYL / vinyl_disc()->header.w);
	} else {
		lv_obj_set_size(n->box, COVER, COVER);
		lv_obj_set_style_radius(n->box, n->mode == CM_STATIC ? 14 : LV_RADIUS_CIRCLE, 0);
	}
	if (bar) {
		lv_obj_align(n->bar, LV_ALIGN_CENTER, 0, n->mode == CM_NONE ? 14 : 96);
		lv_obj_align(n->box, LV_ALIGN_CENTER, 0, -52);
		lv_obj_align(n->disc, LV_ALIGN_CENTER, 0, -52);
		lv_obj_set_width(n->title, n->mode == CM_NONE ? 280 : 250);
		lv_obj_align(n->title, LV_ALIGN_CENTER, 0, n->mode == CM_NONE ? -40 : 48);
		lv_obj_align(n->artist, LV_ALIGN_CENTER, 0, n->mode == CM_NONE ? -8 : 74);
		lv_obj_align(n->time, LV_ALIGN_TOP_MID, 0, 26);
		lv_obj_set_width(n->fmt, LV_SIZE_CONTENT);
		lv_obj_align(n->fmt, LV_ALIGN_TOP_MID, 0, 46);
		lv_obj_align(n->btn[0], LV_ALIGN_CENTER, -68, 134);
		lv_obj_align(n->btn[1], LV_ALIGN_CENTER, 0, 134);
		lv_obj_align(n->btn[2], LV_ALIGN_CENTER, 68, 134);
	} else {
		/* Arc layout: curved title/artist along the cover circle,
		   edge-to-edge top arc with split times at its ends,
		   straight format line between prev/next, play lowest. */
		lv_obj_align(n->box, LV_ALIGN_CENTER, 0, -30);
		lv_obj_align(n->disc, LV_ALIGN_CENTER, 0, -30);
		lv_obj_set_width(n->fmt, 128);
		lv_obj_align(n->fmt, LV_ALIGN_CENTER, 0, 100);
		lv_obj_align(n->time_l, LV_ALIGN_CENTER, -86, 123);
		lv_obj_align(n->time_r, LV_ALIGN_CENTER, 86, 123);
		lv_obj_align(n->btn[0], LV_ALIGN_CENTER, -88, 72);
		lv_obj_align(n->btn[1], LV_ALIGN_CENTER, 0, 148);
		lv_obj_align(n->btn[2], LV_ALIGN_CENTER, 88, 72);
		arc_update_texts(n, lv_label_get_text(n->title), lv_label_get_text(n->artist));
	}
	n->angle = 0;
	lv_image_set_rotation(n->img, 0);
	update_cover(n);
}

static void update_song(struct np *n)
{
	char line[600];
	const struct song *s = &app.mpd.cur;

	if (!s->uri[0]) {
		const char *t = app.mpd.connected ? "Nothing playing" : "Music service starting…";

		lv_label_set_text(n->title, t);
		lv_label_set_text(n->artist, "");
		arc_update_texts(n, t, "");
		return;
	}
	if (strcmp(lv_label_get_text(n->title), s->title))
		lv_label_set_text(n->title, s->title);
	snprintf(line, sizeof(line), "%s%s%s", s->artist, s->artist[0] && s->album[0] ? " — " : "", s->album);
	lv_label_set_text(n->artist, line);
	arc_update_texts(n, lv_label_get_text(n->title), line);
}

static void update_state(struct np *n)
{
	lv_label_set_text(n->play_lbl, app.mpd.state == PS_PLAY ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
	update_time(n);
	update_format(n);
	update_anim(n);
}

static void on_event(uint32_t evs, void *ctx)
{
	struct np *n = ctx;

	if ((evs & EV_SYS) && lv_screen_active() == n->scr)
		status_set_visible(false); /* lock_update re-shows it on unlock */
	if (evs & EV_SETTINGS)
		layout_mode(n);
	if (evs & EV_SONG)
		update_song(n);
	if (evs & (EV_COVER | EV_ACCENT))
		update_cover(n);
	if (evs & (EV_STATUS | EV_SYS | EV_SETTINGS | EV_VOLUME))
		update_state(n);
	if (evs & EV_SECOND)
		update_time(n);
}

static void on_ctl(lv_event_t *e)
{
	switch ((int)(intptr_t)lv_event_get_user_data(e)) {
	case 0:
		mpdc_prev();
		break;
	case 1:
		mpdc_toggle();
		break;
	case 2:
		mpdc_next();
		break;
	}
}

static float touch_angle(struct np *n)
{
	lv_point_t p;
	lv_area_t a;

	lv_indev_get_point(lv_indev_active(), &p);
	lv_obj_get_coords(n->box, &a);
	return atan2f(p.y - (a.y1 + a.y2) / 2.0f, p.x - (a.x1 + a.x2) / 2.0f);
}

static void scrub_end(struct np *n, bool commit)
{
	if (!n->scrub)
		return;
	n->scrub = false;
	if (commit)
		mpdc_seek_ms(n->scrub_target);
	lv_image_set_rotation(n->img, n->angle);
	lv_obj_set_hidden(n->seek_lbl, true);
	update_state(n);
}

static void scrub(lv_event_t *e)
{
	struct np *n = lv_event_get_user_data(e);
	lv_event_code_t code = lv_event_get_code(e);
	char a[16], b[24];

	if (code == LV_EVENT_LONG_PRESSED) {
		if (!total_ms() || app.mpd.state == PS_STOP || app.mpd.state == PS_UNKNOWN)
			return;
		n->scrub = true;
		n->scrub_last = touch_angle(n);
		n->scrub_acc = 0;
		n->scrub_start = n->scrub_target = mpd_elapsed_now();
		lv_label_set_text(n->seek_lbl, fmt_time(a, sizeof(a), n->scrub_target));
		lv_obj_set_hidden(n->seek_lbl, false);
		update_anim(n);
		return;
	}
	if (!n->scrub)
		return;
	if (code == LV_EVENT_PRESSING) {
		float ang = touch_angle(n), d = ang - n->scrub_last;
		int64_t t;
		if (d > (float)M_PI)
			d -= 2 * (float)M_PI;
		else if (d < -(float)M_PI)
			d += 2 * (float)M_PI;
		n->scrub_last = ang;
		n->scrub_acc += d;
		t = (int64_t)n->scrub_start + (int64_t)(n->scrub_acc / (2 * (float)M_PI) * SCRUB_MS_PER_TURN);
		if (t < 0)
			t = 0;
		if (t > (int64_t)total_ms() - 1000)
			t = total_ms() > 1000 ? total_ms() - 1000 : 0;
		n->scrub_target = (unsigned)t;
		lv_image_set_rotation(n->img, n->angle + (int)(n->scrub_acc * 1800 / (float)M_PI));
		lv_label_set_text(n->seek_lbl, fmt_time(a, sizeof(a), n->scrub_target));
		unsigned delta = n->scrub_target > n->scrub_start ? n->scrub_target - n->scrub_start : n->scrub_start - n->scrub_target;
		snprintf(b, sizeof(b), "%s%s", n->scrub_target >= n->scrub_start ? ">> +" : "<< -", fmt_time(a, sizeof(a), delta));
		lv_label_set_text(n->time, b);
		lv_label_set_text_fmt(n->time_l, "%s", fmt_time(a, sizeof(a), n->scrub_target));
		arc_set(n, (int)((uint64_t)n->scrub_target * 1000 / total_ms()));
		lv_bar_set_value(n->bar, (int)((uint64_t)n->scrub_target * 1000 / total_ms()), LV_ANIM_OFF);
	} else if (code == LV_EVENT_RELEASED) {
		scrub_end(n, true);
	} else if (code == LV_EVENT_PRESS_LOST) {
		scrub_end(n, false);
	}
}

static void cover_click(lv_event_t *e)
{
	(void)e;
	if (cover_current() || lyrics_current() || lyrics_pending())
		coverview_open(-1);
}

static const char *const orders[] = { "seq", "random", "noloop", "single", "once" };
static const char *const order_labels[] = { "Sequential", "Shuffle", "Sequential, no loop", "Repeat one", "Single track" };

static void order_picked(int idx, void *ctx)
{
	(void)ctx;
	mpdc_set_order(orders[idx]);
}

static const char *const cover_modes[] = { "none", "static", "rotating", "vinyl" };
static const char *const cover_labels[] = { "None", "Static", "Rotating", "Vinyl" };

static void cover_picked(int idx, void *ctx)
{
	(void)ctx;
	sysc_set("ui.cover_mode", cover_modes[idx]);
}

static const int sleep_mins[] = { 0, 15, 30, 45, 60, 90, 120 };

static void sleep_picked(int idx, void *ctx)
{
	(void)ctx;
	sysc_send("sleep %d", sleep_mins[idx]);
}

static void info_line(char *buf, size_t len, const char *label, const char *val)
{
	size_t n = strlen(buf);

	if (val[0] && n < len)
		snprintf(buf + n, len - n, "%s: %s\n", label, val);
}

static void song_info(void)
{
	const struct song *s = &app.mpd.cur;
	const struct lyr_found *l = lyrics_current();
	char buf[3200] = "", d[16], lyr[400], out[96], fmt[96] = "", rb[48], ch[24], kbps[16] = "";

	if (app.sys.out == OUT_USB)
		snprintf(out, sizeof(out), "USB DAC (%s)", app.sys.usb_name);
	else
		snprintf(out, sizeof(out), "%s", app.sys.out == OUT_BT ? "Bluetooth" : "DAC");
	if (l)
		snprintf(lyr, sizeof(lyr), "%s, %s, %s, %d lines%s%s", l->l.synced ? "synced" : "plain", l->src, l->cs,
			 l->l.n, l->file[0] ? "\n" : "", l->file);
	else
		snprintf(lyr, sizeof(lyr), "%s", lyrics_pending() ? "looking…" : "none");
	if (app.mpd.channels > 2)
		snprintf(ch, sizeof(ch), ", %u channels", app.mpd.channels);
	else
		snprintf(ch, sizeof(ch), "%s", app.mpd.channels == 1 ? ", mono" : app.mpd.channels == 2 ? ", stereo" : "");
	if (app.mpd.rate)
		snprintf(fmt, sizeof(fmt), "%s%s", rate_bits(rb, sizeof(rb)), ch);
	if (app.mpd.kbps)
		snprintf(kbps, sizeof(kbps), "%u kbps", app.mpd.kbps);
	info_line(buf, sizeof(buf), "Title", s->title);
	info_line(buf, sizeof(buf), "Artist", s->artist);
	info_line(buf, sizeof(buf), "Album", s->album);
	info_line(buf, sizeof(buf), "Album artist", s->albumartist);
	info_line(buf, sizeof(buf), "Date", s->date);
	info_line(buf, sizeof(buf), "Genre", s->genre);
	info_line(buf, sizeof(buf), "Track", s->track);
	info_line(buf, sizeof(buf), "Disc", s->disc);
	info_line(buf, sizeof(buf), "Length", fmt_time(d, sizeof(d), total_ms()));
	info_line(buf, sizeof(buf), "Format", fmt);
	info_line(buf, sizeof(buf), "Bitrate", kbps);
	info_line(buf, sizeof(buf), "Output", out);
	info_line(buf, sizeof(buf), "Lyrics", lyr);
	snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "\n%s", s->uri);
	ui_info("Song info", buf);
}

static void add_to_playlist(void)
{
	char *u = app.mpd.cur.uri;

	if (!u[0] || !strncmp(u, "file://", 7) || u[0] == '/') {
		ui_toast("Song not in library yet");
		return;
	}
	playlist_add_uris(&u, 1, "");
}

static void menu_picked(int idx, void *ctx)
{
	const char *const sleep_labels[] = { "Off", "15 min", "30 min", "45 min", "1 hour", "1.5 hours", "2 hours" };
	int cur = 0;

	(void)ctx;
	switch (idx) {
	case 0:
		for (int i = 0; i < 5; i++)
			if (!strcmp(orders[i], mpdc_order()))
				cur = i;
		ui_pick("Play order", order_labels, 5, cur, order_picked, NULL);
		break;
	case 1:
		nav_push(&scr_queue, NULL);
		break;
	case 2:
		add_to_playlist();
		break;
	case 3:
		folders_open_uri(app.mpd.cur.uri);
		break;
	case 4:
		if (lyrics_current() || lyrics_pending())
			coverview_open(1);
		else
			ui_toast("No lyrics for this song");
		break;
	case 5:
		song_info();
		break;
	case 6:
		ui_pick("Cover", cover_labels, 4, set_get_enum("ui.cover_mode"), cover_picked, NULL);
		break;
	case 7:
		ui_pick("Sleep timer", sleep_labels, 7, -1, sleep_picked, NULL);
		break;
	}
}

static void open_menu(lv_event_t *e)
{
	static const char *const items[] = { "Play order", "Queue", "Add to playlist…", "Go to folder", "Lyrics", "Song info",
					     "Cover style", "Sleep timer" };
	(void)e;
	ui_menu("Now playing", items, 8, menu_picked, NULL);
}

static void open_queue(lv_event_t *e)
{
	(void)e;
	nav_push(&scr_queue, NULL);
}

static void on_delete(lv_event_t *e)
{
	struct np *n = lv_event_get_user_data(e);

	if (n->anim)
		lv_timer_delete(n->anim);
	free(n);
}

static lv_obj_t *create(void *arg)
{
	struct np *n = calloc(1, sizeof(*n));
	lv_obj_t *b;

	(void)arg;
	n->scr = ui_screen("", NULL);
	lv_obj_set_user_data(n->scr, n);

	n->ring = lv_line_create(n->scr);
	lv_obj_set_pos(n->ring, 0, 0);
	lv_obj_set_size(n->ring, SCR_W, SCR_H);
	lv_obj_set_style_line_width(n->ring, 6, 0);
	lv_obj_set_style_line_color(n->ring, lv_color_hex(0x2a2a2a), 0);
	lv_obj_set_clickable(n->ring, false);
	arc_fill(n, n->track_pts, 1.0f);
	lv_line_set_points(n->ring, n->track_pts, ARC_SEG + 1);

	n->prog = lv_line_create(n->scr);
	lv_obj_set_pos(n->prog, 0, 0);
	lv_obj_set_size(n->prog, SCR_W, SCR_H);
	lv_obj_set_style_line_width(n->prog, 6, 0);
	lv_obj_set_style_line_color(n->prog, app.accent, 0);
	lv_obj_set_clickable(n->prog, false);
	arc_set(n, 0);

	n->bar = lv_bar_create(n->scr);
	lv_obj_set_size(n->bar, 220, 6);
	lv_obj_set_style_radius(n->bar, 3, LV_PART_MAIN);
	lv_obj_set_style_radius(n->bar, 3, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(n->bar, lv_color_hex(0x2a2a2a), LV_PART_MAIN);
	lv_obj_set_style_bg_color(n->bar, app.accent, LV_PART_INDICATOR);
	lv_bar_set_range(n->bar, 0, 1000);
	lv_obj_set_clickable(n->bar, false);

	n->time = ui_label(n->scr, app.font.s, "");
	lv_obj_align(n->time, LV_ALIGN_TOP_MID, 0, 26);
	n->fmt = ui_label(n->scr, &lv_font_montserrat_14, "");
	lv_obj_set_style_text_align(n->fmt, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(n->fmt, lv_color_hex(0x8a8a8a), 0);
	lv_obj_align(n->fmt, LV_ALIGN_TOP_MID, 0, 46);
	n->time_l = ui_label(n->scr, app.font.s, "");
	lv_obj_set_style_text_color(n->time_l, lv_color_hex(0xb0b0b0), 0);
	n->time_r = ui_label(n->scr, app.font.s, "");
	lv_obj_set_style_text_color(n->time_r, lv_color_hex(0xb0b0b0), 0);

	n->disc = lv_image_create(n->scr);
	lv_obj_set_clickable(n->disc, false);
	n->box = lv_obj_create(n->scr);
	lv_obj_remove_style_all(n->box);
	lv_obj_set_style_clip_corner(n->box, true, 0);
	lv_obj_set_style_bg_color(n->box, lv_color_hex(0x202020), 0);
	lv_obj_set_style_bg_opa(n->box, LV_OPA_COVER, 0);
	lv_obj_set_scrollable(n->box, false);
	lv_obj_add_event_cb(n->box, cover_click, LV_EVENT_SHORT_CLICKED, n);
	lv_obj_set_press_lock(n->box, true);
	lv_obj_add_event_cb(n->box, scrub, LV_EVENT_LONG_PRESSED, n);
	lv_obj_add_event_cb(n->box, scrub, LV_EVENT_PRESSING, n);
	lv_obj_add_event_cb(n->box, scrub, LV_EVENT_RELEASED, n);
	lv_obj_add_event_cb(n->box, scrub, LV_EVENT_PRESS_LOST, n);
	n->img = lv_image_create(n->box);
	lv_obj_set_clickable(n->img, false);

	n->title = ui_label(n->scr, app.font.l, "");
	lv_obj_set_style_text_align(n->title, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(n->title, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
	n->artist = ui_label(n->scr, app.font.s, "");
	lv_obj_set_size(n->artist, 240, lv_font_get_line_height(app.font.s));
	lv_obj_set_style_text_align(n->artist, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(n->artist, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
	lv_obj_set_style_text_color(n->artist, lv_color_hex(0xb0b0b0), 0);

	n->btn[0] = ui_round_button(n->scr, LV_SYMBOL_PREV, 48, on_ctl, (void *)0);
	b = ui_round_button(n->scr, LV_SYMBOL_PLAY, 62, on_ctl, (void *)1);
	n->btn[1] = b;
	n->play_lbl = lv_obj_get_child(b, 0);
	n->btn[2] = ui_round_button(n->scr, LV_SYMBOL_NEXT, 48, on_ctl, (void *)2);

	b = ui_round_button(n->scr, LV_SYMBOL_LIST, 40, open_queue, n);
	n->btn[3] = b;
	lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
	lv_obj_align(b, LV_ALIGN_CENTER, -128, -30);
	b = ui_round_button(n->scr, LV_SYMBOL_BARS, 40, open_menu, n);
	n->btn[4] = b;
	lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
	lv_obj_align(b, LV_ALIGN_CENTER, 128, -30);

	n->seek_lbl = ui_label(n->scr, app.font.clock, "");
	lv_obj_set_style_bg_color(n->seek_lbl, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(n->seek_lbl, LV_OPA_80, 0);
	lv_obj_set_style_radius(n->seek_lbl, 16, 0);
	lv_obj_set_style_pad_hor(n->seek_lbl, 12, 0);
	lv_obj_center(n->seek_lbl);
	lv_obj_set_hidden(n->seek_lbl, true);

	layout_mode(n);
	update_song(n);
	update_state(n);
	app_listen(n->scr, EV_STATUS | EV_SONG | EV_COVER | EV_ACCENT | EV_SECOND | EV_SETTINGS | EV_SYS | EV_VOLUME, on_event, n);
	lv_obj_add_event_cb(n->scr, on_delete, LV_EVENT_DELETE, n);
	return n->scr;
}

static void shown(lv_obj_t *scr)
{
	struct np *n = lv_obj_get_user_data(scr);

	status_set_visible(false); /* no battery/bluetooth bar over the artwork */
	update_state(n);
}

const struct screen_ops scr_np = { .name = "nowplaying", .create = create, .shown = shown };

bool np_continue(bool current)
{
	if (!current || (app.mpd.state != PS_PLAY && app.mpd.state != PS_PAUSE))
		return false;
	if (app.mpd.state == PS_PAUSE)
		mpdc_toggle();
	nav_back_or_push(&scr_np);
	return true;
}
