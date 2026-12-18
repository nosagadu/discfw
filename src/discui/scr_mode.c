#include "ui.h"

#include <disc/paths.h>
#include <disc/settings.h>
#include <stdio.h>
#include <string.h>

#define ALWAYS "Starts at every power-on."

enum kind { K_STORAGE, K_USBDAC, K_BTRX, K_AIRPLAY, K_RTP };

static lv_obj_t *status, *detail, *vol, *title, *artist, *controls, *play_lbl, *pair, *wifi, *mode_icon;

static void accent_cb(uint32_t evs, void *ctx)
{
	(void)evs;
	(void)ctx;
	if (mode_icon)
		lv_obj_set_style_text_color(mode_icon, app.accent, 0);
}
static enum kind kind;

static void rate_text(char *buf, size_t len, int r)
{
	if (r % 1000)
		snprintf(buf, len, "%d.%d kHz", r / 1000, r % 1000 / 100);
	else
		snprintf(buf, len, "%d kHz", r / 1000);
}

static void refresh_btrx(bool spdif)
{
	bool phone = app.sys.bt_dev[0] != 0;
	char line[160], rate[16];

	lv_label_set_text(title, phone && app.sys.bt_name[0] ? app.sys.bt_name : "Bluetooth receiver");
	if (!phone) {
		if (app.sys.rx.visible)
			snprintf(line, sizeof(line), "Pair from the phone: %s", app.sys.rx.name[0] ? app.sys.rx.name : "this player");
		else
			snprintf(line, sizeof(line), "Waiting for a phone");
	} else if (app.sys.rx.rate) {
		rate_text(rate, sizeof(rate), app.sys.rx.rate);
		snprintf(line, sizeof(line), "%s · %s", app.sys.bt_codec[0] ? app.sys.bt_codec : "?", rate);
	} else {
		snprintf(line, sizeof(line), "Connected");
	}
	lv_label_set_text(status, line);
	lv_label_set_text(detail, app.sys.rx.title[0] ? app.sys.rx.title : phone ? "" : spdif ? "S/PDIF, fixed level" : "");
	lv_label_set_text(artist, app.sys.rx.artist);
	lv_label_set_text(play_lbl, !strcmp(app.sys.rx.status, "playing") ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
	lv_obj_set_hidden(controls, !phone);
	lv_obj_set_hidden(pair, phone || app.sys.rx.visible);
}

static void wifi_line(const char *ssid, const char *ip)
{
	char line[160];

	if (ip[0])
		snprintf(line, sizeof(line), "Wi-Fi: %s · %s", ssid[0] ? ssid : "?", ip);
	else
		snprintf(line, sizeof(line), "Connecting to Wi-Fi…");
	lv_label_set_text(wifi, line);
}

static void refresh_rtp(bool spdif)
{
	const char *st = app.sys.rtp.state, *who = app.sys.rtp.peer[0] ? app.sys.rtp.peer : "a PC";
	bool idle = !st[0] || !strcmp(st, "idle"), held = !strcmp(st, "held");
	char line[160], rate[16];

	lv_label_set_text(title, app.sys.rtp.name[0] ? app.sys.rtp.name : "RTP receiver");
	if (idle)
		snprintf(line, sizeof(line), "Waiting for a PC");
	else
		snprintf(line, sizeof(line), "%s %s", held ? "Paused ·" : "Playing from", who);
	lv_label_set_text(status, line);
	if (!idle && app.sys.rtp.rate) {
		rate_text(rate, sizeof(rate), app.sys.rtp.rate);
		snprintf(line, sizeof(line), "%s · %d-bit%s", rate, app.sys.rtp.bits ? app.sys.rtp.bits : 24, spdif ? " · S/PDIF" : "");
	} else {
		snprintf(line, sizeof(line), "%s", spdif ? "S/PDIF, fixed level" : "");
	}
	lv_label_set_text(detail, line);
	lv_label_set_text(artist, "");
	lv_label_set_text(play_lbl, held ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE);
	lv_obj_set_hidden(controls, idle);
	wifi_line(app.sys.rtp.ssid, app.sys.rtp.ip);
	lv_obj_set_hidden(wifi, !idle);
}

static void refresh_airplay(bool spdif)
{
	bool idle = !strcmp(app.sys.ap.state, "idle") || !app.sys.ap.state[0];
	bool show_controls = !idle && app.sys.ap.remote;
	const char *who = app.sys.ap.client[0] ? app.sys.ap.client : "a Mac or iPhone";
	char line[160];

	lv_label_set_text(title, app.sys.ap.name[0] ? app.sys.ap.name : "AirPlay");
	if (idle)
		snprintf(line, sizeof(line), "Waiting for a Mac or iPhone");
	else if (!strcmp(app.sys.ap.state, "paused"))
		snprintf(line, sizeof(line), "Paused · %s", who);
	else
		snprintf(line, sizeof(line), "Playing from %s", who);
	lv_label_set_text(status, line);
	lv_label_set_text(detail, app.sys.ap.title[0] ? app.sys.ap.title : idle && spdif ? "S/PDIF, fixed level" : "");
	lv_label_set_text(artist, app.sys.ap.artist);
	lv_label_set_text(play_lbl, !strcmp(app.sys.ap.state, "playing") ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
	lv_obj_set_hidden(controls, !show_controls);
	wifi_line(app.sys.ap.ssid, app.sys.ap.ip);
	lv_obj_set_hidden(wifi, show_controls);
}

static void refresh(uint32_t evs, void *ctx)
{
	char line[48];
	int r = app.sys.uac_rate;
	bool spdif = set_get_bool("audio.spdif");

	(void)evs;
	(void)ctx;
	if (kind == K_STORAGE) {
		lv_label_set_text(status, app.sys.usb ? "USB connected" : "Plug into a computer");
		lv_label_set_text_fmt(detail, "%sEject on the computer before unplugging.", app.sys.mode_always ? ALWAYS "\n" : "");
		return;
	}
	lv_obj_set_hidden(vol, spdif);
	if (!lv_obj_has_state(vol, LV_STATE_PRESSED))
		lv_slider_set_value(vol, app.sys.volume, LV_ANIM_OFF);
	if (kind == K_BTRX) {
		refresh_btrx(spdif);
		return;
	}
	if (kind == K_AIRPLAY) {
		refresh_airplay(spdif);
		return;
	}
	if (kind == K_RTP) {
		refresh_rtp(spdif);
		return;
	}
	if (r)
		rate_text(line, sizeof(line), r);
	else
		snprintf(line, sizeof(line), "%s", app.sys.usb ? "Idle" : "Plug into a computer");
	lv_label_set_text(status, line);
	lv_label_set_text_fmt(detail, "%s%s", spdif ? "S/PDIF, fixed level" : "Internal DAC", app.sys.mode_always ? "\n" ALWAYS : "");
}

static void leave(void *ctx)
{
	(void)ctx;
	sysc_send("mode player");
}

static void on_leave(lv_event_t *e)
{
	(void)e;
	if (kind == K_STORAGE && app.sys.usb)
		ui_confirm("Eject the drive on the computer first. Back to player?", "Restart", leave, NULL);
	else if (app.sys.mode_always)
		ui_confirm("Leave for good and restart as a player?", "Restart", leave, NULL);
	else
		ui_confirm("Restart as a player?", "Restart", leave, NULL);
}

static void vol_changed(lv_event_t *e)
{
	sysc_send("vol %d", (int)lv_slider_get_value(lv_event_get_target_obj(e)));
}

static void on_ctl(lv_event_t *e)
{
	sysc_send("action %s", (const char *)lv_event_get_user_data(e));
}

static void on_pair(lv_event_t *e)
{
	(void)e;
	sysc_send("bt visible on");
}

static lv_obj_t *centered_label(lv_obj_t *scr, const lv_font_t *f, int width, int y)
{
	lv_obj_t *l = ui_label(scr, f, "");

	lv_obj_set_size(l, width, lv_font_get_line_height(f));
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
	lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
	return l;
}

static void create_btrx(lv_obj_t *scr)
{
	lv_obj_t *b;

	title = centered_label(scr, app.font.title, 240, 84);
	status = centered_label(scr, app.font.s, 270, 118);
	lv_obj_set_style_text_color(status, lv_color_hex(0x9a9a9a), 0);
	detail = centered_label(scr, app.font.l, 280, 146);
	artist = centered_label(scr, app.font.s, 250, 178);
	lv_obj_set_style_text_color(artist, lv_color_hex(0xb0b0b0), 0);
	controls = lv_obj_create(scr);
	lv_obj_remove_style_all(controls);
	lv_obj_set_size(controls, 200, 60);
	lv_obj_align(controls, LV_ALIGN_TOP_MID, 0, 202);
	lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(controls, false);
	if (kind != K_RTP)
		ui_round_button(controls, LV_SYMBOL_PREV, 46, on_ctl, "prev");
	b = ui_round_button(controls, LV_SYMBOL_PLAY, 56, on_ctl, "play_pause");
	play_lbl = lv_obj_get_child(b, 0);
	if (kind != K_RTP)
		ui_round_button(controls, LV_SYMBOL_NEXT, 46, on_ctl, "next");
	if (kind == K_AIRPLAY || kind == K_RTP) {
		wifi = centered_label(scr, app.font.s, 270, 222);
		lv_obj_set_style_text_color(wifi, lv_color_hex(0x9a9a9a), 0);
		return;
	}
	pair = ui_text_button(scr, "Pair a phone", on_pair, NULL);
	lv_obj_align(pair, LV_ALIGN_TOP_MID, 0, 206);
}

static lv_obj_t *create(void *arg)
{
	lv_obj_t *scr = ui_screen("", NULL), *icon, *t, *b;
	const char *m = disc_boot_mode();
	bool rx_layout;

	(void)arg;
	kind = !strcmp(m, "storage")   ? K_STORAGE
	       : !strcmp(m, "btrx")    ? K_BTRX
	       : !strcmp(m, "airplay") ? K_AIRPLAY
	       : !strcmp(m, "rtp")     ? K_RTP
				       : K_USBDAC;
	rx_layout = kind != K_STORAGE && kind != K_USBDAC;
	icon = ui_label(scr, app.font.icon_big,
			kind == K_STORAGE ? LV_SYMBOL_USB : kind == K_BTRX ? LV_SYMBOL_BLUETOOTH : kind == K_AIRPLAY || kind == K_RTP ? LV_SYMBOL_WIFI : LV_SYMBOL_AUDIO);
	lv_obj_set_style_text_color(icon, app.accent, 0);
	mode_icon = icon;
	app_listen(scr, EV_ACCENT, accent_cb, NULL);
	lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, rx_layout ? 34 : 50);
	if (rx_layout) {
		create_btrx(scr);
	} else {
		t = ui_label(scr, app.font.title, kind == K_STORAGE ? "USB storage" : "USB DAC");
		lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 110);
		status = ui_label(scr, app.font.m, "");
		lv_obj_align(status, LV_ALIGN_TOP_MID, 0, 146);
		detail = ui_label(scr, app.font.s, "");
		lv_obj_set_width(detail, 270);
		lv_label_set_long_mode(detail, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_style_text_align(detail, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_style_text_color(detail, lv_color_hex(0x9a9a9a), 0);
		lv_obj_align(detail, LV_ALIGN_TOP_MID, 0, 178);
	}
	if (kind != K_STORAGE) {
		vol = lv_slider_create(scr);
		lv_obj_set_width(vol, rx_layout ? 180 : 200);
		lv_slider_set_range(vol, 0, 100);
		lv_obj_align(vol, LV_ALIGN_TOP_MID, 0, rx_layout ? 274 : 232);
		lv_obj_add_event_cb(vol, vol_changed, LV_EVENT_VALUE_CHANGED, NULL);
	}
	b = ui_text_button(scr, "Back to player", on_leave, NULL);
	lv_obj_align(b, LV_ALIGN_BOTTOM_MID, 0, rx_layout ? -24 : -44);
	app_listen(scr, EV_SYS | EV_VOLUME | EV_SETTINGS, refresh, NULL);
	refresh(0, NULL);
	return scr;
}

static bool back(lv_obj_t *scr)
{
	(void)scr;
	return true;
}

const struct screen_ops scr_mode = { .name = "mode", .create = create, .back = back };
