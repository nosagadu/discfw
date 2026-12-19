#include "ui.h"

#include <disc/paths.h>
#include <disc/settings.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define UNLOCK_PX 60
#define BAT_Y 24
#define CLOCK_Y 54
#define SONG_Y 268
#define HINT_GAP 14
#define GAP 6
#define COVER_R 12
#define EDGE 4

static lv_obj_t *lock, *clock_lbl, *date_lbl, *bat_lbl, *song_lbl, *artist_lbl, *cover_box, *cover_img, *hint;
static int press_y, date_y = -1, cover_y = -1, cover_s = -1;
static const lv_image_dsc_t *cover_src;

static bool shown(lv_obj_t *o)
{
	return !lv_obj_is_hidden(o);
}

static int line_h(lv_obj_t *o)
{
	return lv_font_get_line_height(lv_obj_get_style_text_font(o, 0));
}

static int fit(int top, int bottom, int *y)
{
	const int c = SCR_W / 2, r = c - EDGE - COVER_R;

	for (int s = bottom - top; s > 0; s--) {
		int t = LV_CLAMP(top, c - s / 2, bottom - s);
		int dx = s / 2 - COVER_R, dy = LV_MAX(c - t, t + s - c) - COVER_R;

		if (dx * dx + dy * dy <= r * r) {
			*y = t;
			return s;
		}
	}
	*y = top;
	return 0;
}

static void layout(const lv_image_dsc_t *c)
{
	int top = BAT_Y, y = CLOCK_Y, bottom, s;

	if (shown(bat_lbl))
		top = BAT_Y + line_h(bat_lbl) + GAP;
	if (shown(clock_lbl)) {
		y += line_h(clock_lbl);
		top = y + GAP;
	}
	if (shown(date_lbl))
		top = y + line_h(date_lbl) + GAP;
	if (y != date_y) {
		date_y = y;
		lv_obj_align(date_lbl, LV_ALIGN_TOP_MID, 0, y);
	}
	bottom = shown(song_lbl) ? SONG_Y - GAP : SCR_H - HINT_GAP - line_h(hint) - GAP;
	s = fit(top, bottom, &y);
	if (s != cover_s || y != cover_y) {
		cover_s = s;
		cover_y = y;
		lv_obj_set_size(cover_box, s, s);
		lv_obj_align(cover_box, LV_ALIGN_TOP_MID, 0, y);
		cover_src = NULL;
	}
	if (c == cover_src)
		return;
	cover_src = c;
	if (c) {
		lv_image_set_src(cover_img, c);
		lv_image_set_scale(cover_img, 256 * s / (c->header.w ? c->header.w : 360));
		lv_obj_center(cover_img);
	}
}

int lock_cover_px(int *y)
{
	*y = cover_y;
	return lock && shown(lock) && shown(cover_box) ? cover_s : 0;
}

static void refresh(void)
{
	char buf[64];
	time_t now = time(NULL);
	struct tm tm;
	bool synced = access(disc_run_path("time.synced"), F_OK) == 0, valid;
	const char *unsynced = set_get("lock.unsynced");
	const lv_image_dsc_t *c;

	if (!lock || lv_obj_is_hidden(lock))
		return;
	localtime_r(&now, &tm);
	valid = tm.tm_year >= 125 && (synced || strcmp(unsynced, "hide"));
	lv_obj_set_hidden(clock_lbl, !valid || !set_get_bool("lock.time"));
	if (shown(clock_lbl)) {
		strftime(buf, sizeof(buf), set_get_bool("time.24h") ? "%H:%M" : "%I:%M", &tm);
		if (!synced && !strcmp(unsynced, "mark"))
			strcat(buf, "?");
		lv_label_set_text(clock_lbl, buf);
	}
	lv_obj_set_hidden(date_lbl, !valid || !set_get_bool("lock.date"));
	strftime(buf, sizeof(buf), "%A, %d %B", &tm);
	lv_label_set_text(date_lbl, buf);
	lv_obj_set_hidden(bat_lbl, !set_get_bool("lock.battery") || (!app.bat.valid && app.sys.bt_bat < 0));
	buf[0] = 0;
	if (app.bat.valid)
		snprintf(buf, sizeof(buf), "%s%d%%", !strcmp(app.bat.state, "charging") ? LV_SYMBOL_CHARGE " " : "", app.bat.cap);
	if (app.sys.bt_bat >= 0)
		snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "%s" LV_SYMBOL_BLUETOOTH " %d%%", buf[0] ? "   " : "", app.sys.bt_bat);
	lv_label_set_text(bat_lbl, buf);
	bool song = set_get_bool("lock.song") && app.mpd.cur.uri[0];
	lv_obj_set_hidden(song_lbl, !song);
	lv_obj_set_hidden(artist_lbl, !song);
	lv_label_set_text(song_lbl, app.mpd.cur.title);
	lv_label_set_text(artist_lbl, app.mpd.cur.artist);
	c = cover_current();
	lv_obj_set_hidden(cover_box, !set_get_bool("lock.cover") || !c);
	layout(c);
}

static void on_event(uint32_t evs, void *ctx)
{
	(void)evs;
	(void)ctx;
	refresh();
}

void lock_update(void)
{
	bool show = app.sys.locked && app.sys.screen_on && app.sys.connected;

	if (!lock)
		return;
	lv_obj_set_hidden(lock, !show);
	status_refresh();
	if (show) {
		ui_modal_close_all();
		shade_close();
		lv_obj_move_foreground(lock);
		cover_src = NULL;
		refresh();
	}
}

static void touch(lv_event_t *e)
{
	lv_point_t p;
	lv_event_code_t c = lv_event_get_code(e);

	lv_indev_get_point(lv_indev_active(), &p);
	if (c == LV_EVENT_PRESSED) {
		press_y = p.y;
		sysc_send("screen activity");
	} else if (c == LV_EVENT_RELEASED && press_y - p.y >= UNLOCK_PX) {
		app.sys.locked = false;
		lock_update();
		sysc_send("screen unlock");
	}
}

void lock_init(void)
{
	lock = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(lock);
	lv_obj_set_size(lock, SCR_W, SCR_H);
	lv_obj_set_style_bg_color(lock, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(lock, LV_OPA_COVER, 0);
	lv_obj_set_scrollable(lock, false);
	lv_obj_add_event_cb(lock, touch, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(lock, touch, LV_EVENT_RELEASED, NULL);

	bat_lbl = ui_label(lock, &lv_font_montserrat_16, "");
	lv_obj_align(bat_lbl, LV_ALIGN_TOP_MID, 0, BAT_Y);
	clock_lbl = ui_label(lock, app.font.clock, "");
	lv_obj_align(clock_lbl, LV_ALIGN_TOP_MID, 0, CLOCK_Y);
	date_lbl = ui_label(lock, app.font.m, "");
	lv_obj_set_style_text_color(date_lbl, lv_color_hex(0xb0b0b0), 0);
	cover_box = lv_obj_create(lock);
	lv_obj_remove_style_all(cover_box);
	lv_obj_set_style_radius(cover_box, COVER_R, 0);
	lv_obj_set_style_clip_corner(cover_box, true, 0);
	lv_obj_set_clickable(cover_box, false);
	cover_img = lv_image_create(cover_box);
	song_lbl = ui_label(lock, app.font.m, "");
	lv_obj_set_size(song_lbl, 250, lv_font_get_line_height(app.font.m));
	lv_obj_set_style_text_align(song_lbl, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(song_lbl, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
	lv_obj_align(song_lbl, LV_ALIGN_TOP_MID, 0, SONG_Y);
	artist_lbl = ui_label(lock, app.font.s, "");
	lv_obj_set_size(artist_lbl, 220, lv_font_get_line_height(app.font.s));
	lv_obj_set_style_text_align(artist_lbl, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(artist_lbl, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
	lv_obj_set_style_text_color(artist_lbl, lv_color_hex(0xb0b0b0), 0);
	lv_obj_align(artist_lbl, LV_ALIGN_TOP_MID, 0, 292);
	hint = ui_label(lock, &lv_font_montserrat_14, LV_SYMBOL_UP " swipe up");
	lv_obj_set_style_text_color(hint, lv_color_hex(0x707070), 0);
	lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -HINT_GAP);
	app_listen(lock, EV_SECOND | EV_SONG | EV_BAT | EV_SYS | EV_COVER | EV_SETTINGS, on_event, NULL);
	lv_obj_set_hidden(lock, true);
}
