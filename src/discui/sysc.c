#include "app.h"
#include "fsdir.h"
#include "ui.h"

#include <disc/conn.h>
#include <disc/kv.h>
#include <disc/settings.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct lconn conn = { .fd = -1 };
static lv_timer_t *retry;

static void update_events(void)
{
	if (conn.fd >= 0)
		loop_events(conn.fd, POLLIN | (lc_pending(&conn) ? POLLOUT : 0));
}

void sysc_send(const char *fmt, ...)
{
	char buf[1024];
	va_list ap;

	if (conn.fd < 0)
		return;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	va_end(ap);
	strcat(buf, "\n");
	lc_puts(&conn, buf);
	update_events();
}

void sysc_send_line(const char *line)
{
	if (conn.fd < 0) {
		ui_toast("System service not running");
		return;
	}
	lc_puts(&conn, line);
	lc_puts(&conn, "\n");
	update_events();
}

void sysc_set(const char *key, const char *val)
{
	if (conn.fd < 0) {
		ui_toast("System service not running");
		return;
	}
	sysc_send("set %s %s", key, val);
}

void sysc_set_int(const char *key, int val)
{
	char num[16];
	snprintf(num, sizeof(num), "%d", val);
	sysc_set(key, num);
}

static void parse_screen(const char *line, const char *key)
{
	char st[8];
	bool was_on = app.sys.screen_on;

	kv_get(line, key, st, sizeof(st));
	app.sys.screen_on = strcmp(st, "off") != 0;
	app.sys.dimmed = !strcmp(st, "dim");
	app.sys.locked = kv_get_int(line, "locked", 0);
	disp_set_active(app.sys.screen_on);
	lock_update();
	if (app.sys.screen_on && !was_on) {
		app_notify(EV_SYS | EV_STATUS | EV_SECOND);
		lv_refr_now(NULL);
	}
	if (app.sys.screen_on)
		sysc_send("drawn");
	else
		state_save();
}

static void parse_bat(const char *line)
{
	app.bat.valid = true;
	app.bat.cap = kv_get_int(line, "cap", -1);
	app.bat.mv = kv_get_int(line, "mv", 0);
	app.bat.ma = kv_get_int(line, "ma", 0);
	app.bat.temp = kv_get_int(line, "temp", 0);
	app.bat.skip = kv_get_int(line, "skip", 0);
	kv_get(line, "state", app.bat.state, sizeof(app.bat.state));
	kv_get(line, "vbus", app.bat.vbus, sizeof(app.bat.vbus));
	kv_get(line, "stage", app.bat.stage, sizeof(app.bat.stage));
	app.bat.valid = app.bat.cap >= 0;
	app_notify(EV_BAT);
}

static void parse_bt(const char *line, const char *name_key, const char *bat_key, const char *codec_key)
{
	kv_get(line, name_key, app.sys.bt_name, sizeof(app.sys.bt_name));
	kv_get(line, codec_key, app.sys.bt_codec, sizeof(app.sys.bt_codec));
	app.sys.bt_bat = kv_get_int(line, bat_key, -1);
}

static void rx_str(const char *line, const char *prefix, const char *name, char *out, size_t len)
{
	char key[24];

	snprintf(key, sizeof(key), "%s%s", prefix, name);
	if (!kv_get(line, key, out, len))
		out[0] = 0;
}

static void parse_rx(const char *line, const char *prefix)
{
	char key[24];

	rx_str(line, prefix, "status", app.sys.rx.status, sizeof(app.sys.rx.status));
	rx_str(line, prefix, "title", app.sys.rx.title, sizeof(app.sys.rx.title));
	rx_str(line, prefix, "artist", app.sys.rx.artist, sizeof(app.sys.rx.artist));
	rx_str(line, prefix, "album", app.sys.rx.album, sizeof(app.sys.rx.album));
	rx_str(line, prefix, "name", app.sys.rx.name, sizeof(app.sys.rx.name));
	snprintf(key, sizeof(key), "%srate", prefix);
	app.sys.rx.rate = kv_get_int(line, key, 0);
	snprintf(key, sizeof(key), "%svisible", prefix);
	app.sys.rx.visible = kv_get_int(line, key, 0);
}

static void parse_ap(const char *line)
{
	kv_get(line, "apstate", app.sys.ap.state, sizeof(app.sys.ap.state));
	kv_get(line, "apclient", app.sys.ap.client, sizeof(app.sys.ap.client));
	kv_get(line, "aptitle", app.sys.ap.title, sizeof(app.sys.ap.title));
	kv_get(line, "apartist", app.sys.ap.artist, sizeof(app.sys.ap.artist));
	kv_get(line, "apalbum", app.sys.ap.album, sizeof(app.sys.ap.album));
	kv_get(line, "apname", app.sys.ap.name, sizeof(app.sys.ap.name));
	kv_get(line, "apssid", app.sys.ap.ssid, sizeof(app.sys.ap.ssid));
	kv_get(line, "apip", app.sys.ap.ip, sizeof(app.sys.ap.ip));
	app.sys.ap.remote = kv_get_int(line, "apremote", 0);
}

static void parse_rtp(const char *line)
{
	kv_get(line, "rtpstate", app.sys.rtp.state, sizeof(app.sys.rtp.state));
	kv_get(line, "rtpname", app.sys.rtp.name, sizeof(app.sys.rtp.name));
	kv_get(line, "rtppeer", app.sys.rtp.peer, sizeof(app.sys.rtp.peer));
	kv_get(line, "rtpssid", app.sys.rtp.ssid, sizeof(app.sys.rtp.ssid));
	kv_get(line, "rtpip", app.sys.rtp.ip, sizeof(app.sys.rtp.ip));
	kv_get(line, "rtpout", app.sys.rtp.out, sizeof(app.sys.rtp.out));
	app.sys.rtp.rate = kv_get_int(line, "rtprate", 0);
	app.sys.rtp.bits = kv_get_int(line, "rtpbits", 0);
}

static void parse_ota(const char *line)
{
	kv_get(line, "ota", app.sys.ota.state, sizeof(app.sys.ota.state));
	kv_get(line, "otalabel", app.sys.ota.label, sizeof(app.sys.ota.label));
	kv_get(line, "otaerr", app.sys.ota.err, sizeof(app.sys.ota.err));
	app.sys.ota.size = kv_get_int(line, "otasize", 0);
	app.sys.ota.notes = kv_get_int(line, "otanotes", 0);
	app.sys.ota.pct = kv_get_int(line, "otapct", 0);
	app.sys.ota.need = kv_get_int(line, "otaneed", 0);
	kv_get(line, "otaphase", app.sys.ota.phase, sizeof(app.sys.ota.phase));
	kv_get(line, "otamap", app.sys.ota.map, sizeof(app.sys.ota.map));
	app.sys.ota.blocks = kv_get_int(line, "otablocks", 0);
	app.sys.ota.done = kv_get_int(line, "otadone", 0);
	app.sys.ota.dur = kv_get_int(line, "otadur", 0);
	app.sys.ota.left = kv_get_int(line, "otaleft", 0);
	ota_overlay_update();
}

static void parse_power(const char *line)
{
	app.sys.powered = kv_get_int(line, "powered", 0);
	kv_get(line, "profile", app.sys.profile, sizeof(app.sys.profile));
	app.sys.lowbat = kv_get_int(line, "lowbat", 0);
	app.bat.skip = kv_get_int(line, "batskip", app.bat.skip);
	if (kv_get_int(line, "cap", -1) >= 0 && !app.bat.valid) {
		app.bat.valid = true;
		app.bat.cap = kv_get_int(line, "cap", -1);
		kv_get(line, "batstate", app.bat.state, sizeof(app.bat.state));
	}
	lowbat_update();
	app_notify(EV_SYS | EV_BAT);
}

static void on_line(struct lconn *c, char *line, void *arg)
{
	char tag[16], v[512];

	(void)c;
	(void)arg;
	kv_word(line, 0, tag, sizeof(tag));
	if ((!strcmp(tag, "!state") || !strcmp(tag, "!vol")) && kv_get(line, "out", v, sizeof(v)))
		app.sys.out = !strcmp(v, "usb") ? OUT_USB : !strcmp(v, "bt") ? OUT_BT : OUT_DAC;
	if (!strcmp(tag, "!ping")) {
		sysc_send("pong %ld", kv_get_int(line, "n", 0));
	} else if (!strcmp(tag, "!state")) {
		parse_screen(line, "screen");
		app.sys.volume = kv_get_int(line, "vol", 0);
		app.sys.jack = kv_get_int(line, "jack", 35);
		kv_get(line, "usbname", app.sys.usb_name, sizeof(app.sys.usb_name));
		kv_get(line, "btdev", app.sys.bt_dev, sizeof(app.sys.bt_dev));
		parse_bt(line, "btname", "btbat", "btcodec");
		app.sys.usb = kv_get_int(line, "usb", 0);
		app.sys.mode_always = kv_get_int(line, "always", 0);
		app.sys.uac_rate = kv_get_int(line, "uacrate", 0);
		parse_rx(line, "rx");
		parse_ap(line);
		parse_rtp(line);
		app.sys.sleep_left = kv_get_int(line, "sleep", 0);
		parse_ota(line);
		parse_power(line);
	} else if (!strcmp(tag, "!ota")) {
		parse_ota(line);
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!screen")) {
		parse_screen(line, "state");
	} else if (!strcmp(tag, "!vol")) {
		app.sys.volume = kv_get_int(line, "pct", 0);
		app_notify(EV_VOLUME);
		kv_get(line, "src", v, sizeof(v));
		if (!strcmp(v, "headset") || !strcmp(v, "phone"))
			ui_volume_overlay();
	} else if (!strcmp(tag, "!bat")) {
		parse_bat(line);
	} else if (!strcmp(tag, "!bt")) {
		kv_get(line, "dev", app.sys.bt_dev, sizeof(app.sys.bt_dev));
		parse_bt(line, "name", "battery", "codec");
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!jack")) {
		app.sys.jack = kv_get_int(line, "jack", 35);
		app_notify(EV_SYS | EV_EQ);
	} else if (!strcmp(tag, "!usbdac")) {
		kv_get(line, "usbname", app.sys.usb_name, sizeof(app.sys.usb_name));
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!btrx")) {
		parse_rx(line, "");
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!airplay")) {
		parse_ap(line);
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!rtp")) {
		parse_rtp(line);
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!mode")) {
		app.sys.usb = kv_get_int(line, "usb", 0);
		app.sys.mode_always = kv_get_int(line, "always", 0);
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!uac")) {
		app.sys.uac_rate = kv_get_int(line, "rate", 0);
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!power")) {
		parse_power(line);
	} else if (!strcmp(tag, "!sleep")) {
		app.sys.sleep_left = kv_get_int(line, "left", 0);
		app_notify(EV_SYS);
	} else if (!strcmp(tag, "!toast")) {
		kv_get(line, "text", v, sizeof(v));
		ui_toast(v);
	} else if (!strcmp(tag, "!set")) {
		char key[64];
		kv_get(line, "key", key, sizeof(key));
		kv_get(line, "val", v, sizeof(v));
		set_put(key, v);
		if (!strcmp(key, "ui.accent_cover"))
			accent_cover_changed();
		if (!strcmp(key, "ui.font") || !strcmp(key, "ui.accent"))
			ui_restart();
		else if (!strcmp(key, "ui.rotation"))
			disp_set_rotation(set_get_int(key));
		else if (!strcmp(key, "lyrics.charset"))
			lyrics_invalidate();
		app_notify(EV_SETTINGS);
	} else if (!strcmp(tag, "!eq")) {
		app_notify(EV_EQ);
	} else if (!strcmp(tag, "!mount")) {
		fsdir_invalidate();
		lyrics_invalidate();
		app_notify(EV_MOUNT);
	} else if (!strcmp(tag, "!shutdown")) {
		app.sys.shutting_down = true;
		state_save();
		ui_shutdown_overlay(kv_get_int(line, "reboot", 0));
	} else if (!strcmp(tag, "!key")) {
		kv_get(line, "action", v, sizeof(v));
		if (!strncmp(v, "vol_", 4))
			ui_volume_overlay();
	} else if (!strcmp(tag, "err")) {
		kv_get(line, "msg", v, sizeof(v));
		ui_toast(v);
	}
}

static void disconnect(void);

static void on_fd(int fd, short revents, void *ctx)
{
	(void)fd;
	(void)ctx;
	if (revents & POLLOUT)
		lc_flush(&conn);
	if (revents & (POLLIN | POLLHUP | POLLERR))
		lc_read(&conn, on_line, NULL);
	if (conn.dead || conn.eof)
		disconnect();
	else
		update_events();
}

static void try_connect(lv_timer_t *t)
{
	int fd = unix_connect(DISCSYS_SOCK, 1000);

	(void)t;
	if (fd < 0)
		return;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	lc_init(&conn, fd, 256 * 1024);
	loop_watch(fd, POLLIN, on_fd, NULL);
	app.sys.connected = true;
	lv_timer_pause(retry);
	sysc_send("hello ui");
}

static void disconnect(void)
{
	loop_unwatch(conn.fd);
	lc_close(&conn);
	conn.fd = -1;
	app.sys.connected = false;
	app.sys.bt_bat = -1;
	if (!app.sys.screen_on) {
		app.sys.screen_on = true;
		disp_set_active(true);
	}
	lv_timer_resume(retry);
}

void sysc_init(void)
{
	app.sys.screen_on = true;
	app.sys.bt_bat = -1;
	retry = lv_timer_create(try_connect, 2000, NULL);
	try_connect(NULL);
}
