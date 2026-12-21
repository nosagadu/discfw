#include "discsys.h"

#include <disc/settings.h>
#include <errno.h>
#include <gio/gio.h>
#include <mpd/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#define AGENT_PATH "/org/discfw/agent"
#define PLAYER_PATH "/org/discfw/player"
#define PLAYER_IFACE "org.mpris.MediaPlayer2.Player"
#define A2DP_SINK "0000110b-0000-1000-8000-00805f9b34fb"
#define A2DP_SOURCE "0000110a-0000-1000-8000-00805f9b34fb"
#define BA_PCM "org.bluealsa.PCM1"
#define TRANSPORT_IFACE "org.bluez.MediaTransport1"
#define CONTROL_IFACE "org.bluez.MediaControl1"
#define MEDIA_PLAYER_IFACE "org.bluez.MediaPlayer1"
#define FAKE_MAC "00:11:22:33:44:55"
#define CALL_MS 30000
#define UPDATE_MS 200
#define HEADSET_LOW_PCT 20
#define SWITCH_MS 15000
#define RESUME_POLL_MS 250
#define RESUME_SETTLE_MS 1000
#define RESUME_WAIT_MS 20000
#define SWITCH_SETTLE_MS 2000
#define SWITCH_RETRY_MS 3000
#define CODECS_REFRESH_MS 500
#define SWITCH_TRIES 2
#define RECONNECT_MS 3000
#define RECONNECT_TRIES 3
#define ABS_SETTLE_MS 1000
#define RX_VISIBLE_S 180
#define RX_BOOT_TRIES 30

static GDBusObjectManager *om, *ba_om;
static GDBusConnection *bus;
static guint agent_id, player_id, scan_src, update_src, resume_src, sync_src, codecs_src;
static gint64 pair_until;
static char player_adapter[64], lost_mac[24];
static int reconnect_tries;

static struct {
	char mac[24], path[160], codec[16], codecs[64], tried[16];
	gint64 since, resume_until;
	int tries, rate;
	bool switching;
} a2dp;

static struct {
	bool valid;
	char title[128], artist[128], album[128];
	unsigned no, total, dur_ms;
} trk;

static struct {
	char path[160];
	int level;
	gint64 control_since;
	bool ready;
	guint src;
} tr = { .level = -1 };

static const char *const best_codecs[] = { "aptX-HD", "aptX", "AAC", "SBC" };
static const char *const all_codecs[] = { "LDAC", "aptX-HD", "aptX", "AAC", "Opus", "SBC" };

static const char agent_xml[] = "<node><interface name='org.bluez.Agent1'>"
				"<method name='Release'/>"
				"<method name='RequestPinCode'><arg type='o' direction='in'/><arg type='s' direction='out'/></method>"
				"<method name='DisplayPinCode'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
				"<method name='RequestPasskey'><arg type='o' direction='in'/><arg type='u' direction='out'/></method>"
				"<method name='DisplayPasskey'><arg type='o' direction='in'/><arg type='u' direction='in'/>"
				"<arg type='q' direction='in'/></method>"
				"<method name='RequestConfirmation'><arg type='o' direction='in'/><arg type='u' direction='in'/></method>"
				"<method name='RequestAuthorization'><arg type='o' direction='in'/></method>"
				"<method name='AuthorizeService'><arg type='o' direction='in'/><arg type='s' direction='in'/></method>"
				"<method name='Cancel'/>"
				"</interface></node>";

static bool rx(void)
{
	return sys.mode == MODE_BTRX;
}

static bool audio_service(const char *uuid)
{
	return !g_ascii_strncasecmp(uuid, "0000110", 7) && uuid[7] && strchr("abcdefABCDEF", uuid[7]);
}

static void agent_call(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface, const gchar *method,
		       GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
	const char *uuid = "";

	(void)c;
	(void)sender;
	(void)path;
	(void)iface;
	(void)data;
	if (strcmp(method, "Release") && strcmp(method, "Cancel") && g_get_monotonic_time() > pair_until) {
		logmsg(LOG_WARNING, "bluetooth: rejected %s outside a pairing window", method);
		g_dbus_method_invocation_return_dbus_error(inv, "org.bluez.Error.Rejected", "not pairing");
		return;
	}
	if (!strcmp(method, "AuthorizeService"))
		g_variant_get(params, "(&o&s)", NULL, &uuid);
	if (rx() && uuid[0] && !audio_service(uuid)) {
		logmsg(LOG_WARNING, "bluetooth: rejected service %s in receiver mode", uuid);
		g_dbus_method_invocation_return_dbus_error(inv, "org.bluez.Error.Rejected", "not an audio service");
		return;
	}
	if (!strcmp(method, "RequestPinCode"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(s)", "0000"));
	else if (!strcmp(method, "RequestPasskey"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", 0));
	else
		g_dbus_method_invocation_return_value(inv, NULL);
}

static const GDBusInterfaceVTable agent_vtable = { .method_call = agent_call };

static const char player_xml[] = "<node><interface name='" PLAYER_IFACE "'>"
				 "<method name='Play'/><method name='Pause'/><method name='PlayPause'/><method name='Stop'/>"
				 "<method name='Next'/><method name='Previous'/>"
				 "</interface></node>";

static void player_call(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface, const gchar *method,
			GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
	bool playing = sys.play == PS_PLAY;

	(void)c;
	(void)sender;
	(void)path;
	(void)iface;
	(void)params;
	(void)data;
	logmsg(LOG_INFO, "bluetooth: headset %s", method);
	if (!strcmp(method, "Next"))
		action_run("next");
	else if (!strcmp(method, "Previous"))
		action_run("prev");
	else if (!strcmp(method, "PlayPause") || (!strcmp(method, "Play") ? !playing : playing))
		action_run("play_pause");
	g_dbus_method_invocation_return_value(inv, NULL);
}

static const GDBusInterfaceVTable player_vtable = { .method_call = player_call };

static void add_status(GVariantBuilder *b)
{
	g_variant_builder_add(b, "{sv}", "PlaybackStatus",
			      g_variant_new_string(sys.play == PS_PLAY ? "Playing" : sys.play == PS_PAUSE ? "Paused" : "Stopped"));
}

static void track_add(GVariantBuilder *b)
{
	GVariantBuilder t;

	g_variant_builder_init(&t, G_VARIANT_TYPE("a{sv}"));
	if (trk.valid) {
		if (trk.title[0])
			g_variant_builder_add(&t, "{sv}", "xesam:title", g_variant_new_string(trk.title));
		if (trk.artist[0]) {
			GVariantBuilder a;

			g_variant_builder_init(&a, G_VARIANT_TYPE("as"));
			g_variant_builder_add(&a, "s", trk.artist);
			g_variant_builder_add(&t, "{sv}", "xesam:artist", g_variant_builder_end(&a));
		}
		if (trk.album[0])
			g_variant_builder_add(&t, "{sv}", "xesam:album", g_variant_new_string(trk.album));
		if (trk.no)
			g_variant_builder_add(&t, "{sv}", "xesam:trackNumber", g_variant_new_int32((gint32)trk.no));
		if (trk.dur_ms)
			g_variant_builder_add(&t, "{sv}", "mpris:length", g_variant_new_int64((gint64)trk.dur_ms * 1000));
	}
	g_variant_builder_add(b, "{sv}", "Metadata", g_variant_builder_end(&t));
}

static void call_done(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &e);

	if (v)
		g_variant_unref(v);
	if (e) {
		logmsg(LOG_WARNING, "bluez %s: %s", (const char *)data, e->message);
		g_error_free(e);
	}
}

static void register_agent(void)
{
	if (!bus)
		return;
	g_dbus_connection_call(bus, "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent",
			       g_variant_new("(os)", AGENT_PATH, "NoInputNoOutput"), NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
			       call_done, "RegisterAgent");
	g_dbus_connection_call(bus, "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent",
			       g_variant_new("(o)", AGENT_PATH), NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, call_done,
			       "RequestDefaultAgent");
}

static void position_add(GVariantBuilder *b)
{
	struct mpd_connection *c = mpdc();
	struct mpd_status *s;

	if (!trk.dur_ms || !c || !(s = mpd_run_status(c)))
		return;
	g_variant_builder_add(b, "{sv}", "Position", g_variant_new_int64((gint64)mpd_status_get_elapsed_ms(s) * 1000));
	mpd_status_free(s);
}

static void register_player(const char *adapter_path)
{
	static const char *const caps[] = { "CanControl", "CanPlay", "CanPause", "CanGoNext", "CanGoPrevious" };
	GVariantBuilder b;

	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	add_status(&b);
	track_add(&b);
	position_add(&b);
	for (size_t i = 0; i < G_N_ELEMENTS(caps); i++)
		g_variant_builder_add(&b, "{sv}", caps[i], g_variant_new_boolean(TRUE));
	g_variant_builder_add(&b, "{sv}", "Identity", g_variant_new_string("discfw"));
	g_dbus_connection_call(bus, "org.bluez", adapter_path, "org.bluez.Media1", "RegisterPlayer",
			       g_variant_new("(o@a{sv})", PLAYER_PATH, g_variant_builder_end(&b)), NULL, G_DBUS_CALL_FLAGS_NONE,
			       5000, NULL, call_done, "RegisterPlayer");
}

static void player_sync(void)
{
	GList *objs = om && player_id && !rx() ? g_dbus_object_manager_get_objects(om) : NULL;
	const char *path = NULL;

	for (GList *l = objs; l && !path; l = l->next) {
		GDBusInterface *i = g_dbus_object_get_interface(l->data, "org.bluez.Media1");
		if (i) {
			path = g_dbus_object_get_object_path(l->data);
			g_object_unref(i);
		}
	}
	if (!path) {
		player_adapter[0] = 0;
	} else if (strcmp(path, player_adapter)) {
		snprintf(player_adapter, sizeof(player_adapter), "%s", path);
		logmsg(LOG_INFO, "bluetooth: registering the headset button player on %s", path);
		register_player(path);
	}
	g_list_free_full(objs, g_object_unref);
}

void bt_play_state(void)
{
	GVariantBuilder b;

	if (!bus || !player_adapter[0])
		return;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	add_status(&b);
	g_dbus_connection_emit_signal(bus, NULL, PLAYER_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
				      g_variant_new("(sa{sv}as)", PLAYER_IFACE, &b, NULL), NULL);
}

static void utf8_trim(char *s)
{
	const char *end;

	if (!g_utf8_validate(s, -1, &end))
		*(char *)end = '\0';
}

void bt_track(const struct bt_track *t)
{
	GVariantBuilder b;
	bool changed;

	if (!t || !t->valid) {
		changed = trk.valid;
		trk.valid = false;
		trk.title[0] = trk.artist[0] = trk.album[0] = 0;
		trk.no = trk.total = trk.dur_ms = 0;
	} else {
		changed = !trk.valid || strcmp(trk.title, t->title) || strcmp(trk.artist, t->artist) ||
			  strcmp(trk.album, t->album) || trk.no != t->no || trk.total != t->total ||
			  trk.dur_ms != t->dur_ms;
		trk.valid = true;
		snprintf(trk.title, sizeof(trk.title), "%s", t->title);
		snprintf(trk.artist, sizeof(trk.artist), "%s", t->artist);
		snprintf(trk.album, sizeof(trk.album), "%s", t->album);
		utf8_trim(trk.title);
		utf8_trim(trk.artist);
		utf8_trim(trk.album);
		trk.no = t->no;
		trk.total = t->total;
		trk.dur_ms = t->dur_ms;
	}
	if (!changed || !bus || !player_adapter[0])
		return;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	track_add(&b);
	g_dbus_connection_emit_signal(bus, NULL, PLAYER_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
				      g_variant_new("(sa{sv}as)", PLAYER_IFACE, &b, NULL), NULL);
}

void bt_position(int ms)
{
	GVariantBuilder b;

	if (!bus || !player_adapter[0] || !trk.dur_ms)
		return;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&b, "{sv}", "Position", g_variant_new_int64((gint64)ms * 1000));
	g_dbus_connection_emit_signal(bus, NULL, PLAYER_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
				      g_variant_new("(sa{sv}as)", PLAYER_IFACE, &b, NULL), NULL);
}

static GDBusProxy *iface_of(GDBusObject *o, const char *name)
{
	return G_DBUS_PROXY(g_dbus_object_get_interface(o, name));
}

static GDBusProxy *adapter(void)
{
	GList *objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	GDBusProxy *p = NULL;

	for (GList *l = objs; l && !p; l = l->next)
		p = iface_of(l->data, "org.bluez.Adapter1");
	g_list_free_full(objs, g_object_unref);
	return p;
}

static bool prop_bool(GDBusProxy *p, const char *name)
{
	GVariant *v = g_dbus_proxy_get_cached_property(p, name);
	bool r = v && g_variant_get_boolean(v);

	if (v)
		g_variant_unref(v);
	return r;
}

static void prop_str(GDBusProxy *p, const char *name, char *out, size_t len)
{
	GVariant *v = g_dbus_proxy_get_cached_property(p, name);

	snprintf(out, len, "%s", v ? g_variant_get_string(v, NULL) : "");
	if (v)
		g_variant_unref(v);
}

static int prop_int(GDBusProxy *p, const char *name, int def)
{
	GVariant *v = g_dbus_proxy_get_cached_property(p, name);
	int r = def;

	if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_INT16))
		r = g_variant_get_int16(v);
	else if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_BYTE))
		r = g_variant_get_byte(v);
	else if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_UINT16))
		r = g_variant_get_uint16(v);
	else if (v && g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32))
		r = (int)g_variant_get_uint32(v);
	if (v)
		g_variant_unref(v);
	return r;
}

static bool has_uuid(GDBusProxy *p, const char *uuid)
{
	GVariant *v = g_dbus_proxy_get_cached_property(p, "UUIDs");
	bool r = false;

	if (v) {
		const gchar **uuids = g_variant_get_strv(v, NULL);
		for (int i = 0; uuids && uuids[i]; i++)
			if (!g_ascii_strcasecmp(uuids[i], uuid))
				r = true;
		g_free(uuids);
		g_variant_unref(v);
	}
	return r;
}

static bool is_audio(GDBusProxy *d)
{
	char icon[48];

	if (rx())
		return has_uuid(d, A2DP_SOURCE);
	prop_str(d, "Icon", icon, sizeof(icon));
	return !strncmp(icon, "audio", 5) || has_uuid(d, A2DP_SINK);
}

static int battery_of(GDBusObject *o)
{
	GDBusProxy *b = iface_of(o, "org.bluez.Battery1");
	int r = b ? prop_int(b, "Percentage", -1) : -1;

	if (b)
		g_object_unref(b);
	return r;
}

static void codec_key(const char *mac, char *key, size_t len)
{
	snprintf(key, len, "bt.codec.%s", mac);
	for (char *p = key + strlen("bt.codec."); *p; p++)
		*p = g_ascii_toupper(*p);
}

static const char *codec_pref(const char *mac)
{
	char key[48];

	codec_key(mac, key, sizeof(key));
	return state_get_str(key);
}

static bool offered(const char *name)
{
	char list[sizeof(a2dp.codecs) + 2], item[24];

	snprintf(list, sizeof(list), ",%s,", a2dp.codecs);
	snprintf(item, sizeof(item), ",%s,", name);
	return strstr(list, item) != NULL;
}

static const char *codec_wanted(void)
{
	const char *pref = codec_pref(a2dp.mac);

	if (pref && offered(pref))
		return pref;
	for (size_t i = 0; i < G_N_ELEMENTS(best_codecs); i++)
		if (offered(best_codecs[i]))
			return best_codecs[i];
	return NULL;
}

static const char *codec_label(const char *name)
{
	return !strcmp(name, "aptX-HD") ? "aptX HD" : name;
}

static void headset_set(const char *mac, const char *name, int bat)
{
	static bool warned;
	struct kvbuf b;
	char msg[96];
	const char *codec = a2dp.path[0] && !g_ascii_strcasecmp(mac, a2dp.mac) ? a2dp.codec : "";
	bool renamed = strcmp(name, sys.bt_name);

	if (strcmp(mac, sys.bt_dev)) {
		snprintf(sys.bt_dev, sizeof(sys.bt_dev), "%s", mac);
		a2dp.tried[0] = 0;
		a2dp.tries = 0;
		volume_device_changed(OUT_BT);
		output_update();
	}
	if (!renamed && bat == sys.bt_bat && !strcmp(codec, sys.bt_codec))
		return;
	snprintf(sys.bt_name, sizeof(sys.bt_name), "%s", name);
	snprintf(sys.bt_codec, sizeof(sys.bt_codec), "%s", codec);
	sys.bt_bat = bat;
	if (renamed)
		eq_bt_changed();
	kv_init(&b);
	kv_raw(&b, "!bt");
	kv_str(&b, "dev", mac);
	kv_str(&b, "name", name);
	kv_int(&b, "battery", bat);
	kv_str(&b, "codec", codec);
	ev_kv(&b);
	if (bat < 0 || bat > HEADSET_LOW_PCT) {
		warned = false;
	} else if (!warned) {
		warned = true;
		snprintf(msg, sizeof(msg), "Headphones battery low: %d%%", bat);
		ev_toast(msg);
	}
}

static void transport_scan(void);
static void rx_update(void);

static gboolean headset_update(gpointer data)
{
	GList *objs;
	char mac[24] = "", name[64] = "";
	int bat = -1;
	bool found = false;

	(void)data;
	update_src = 0;
	if (rx()) {
		rx_update();
		return G_SOURCE_REMOVE;
	}
	objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	for (GList *l = objs; l && !found; l = l->next) {
		GDBusProxy *d = iface_of(l->data, "org.bluez.Device1");
		if (!d)
			continue;
		if (prop_bool(d, "Connected") && is_audio(d)) {
			found = true;
			prop_str(d, "Address", mac, sizeof(mac));
			prop_str(d, "Alias", name, sizeof(name));
			bat = battery_of(l->data);
		}
		g_object_unref(d);
	}
	g_list_free_full(objs, g_object_unref);
	headset_set(mac, name, bat);
	transport_scan();
	return G_SOURCE_REMOVE;
}

static void schedule_update(void)
{
	if (sys.fake_hw)
		headset_set(FAKE_MAC, rx() ? "Fake phone" : "Fake headset", rx() ? -1 : 60);
	else if (!update_src)
		update_src = g_timeout_add(UPDATE_MS, headset_update, NULL);
}

static gboolean resume_poll(gpointer data)
{
	struct mpd_connection *c;
	gint64 t = g_get_monotonic_time();

	(void)data;
	if (t > a2dp.resume_until) {
		logmsg(LOG_WARNING, "bluetooth: codec switch: no Bluetooth output to resume on");
		resume_src = 0;
		return G_SOURCE_REMOVE;
	}
	if (a2dp.switching || !a2dp.path[0] || t - a2dp.since < RESUME_SETTLE_MS * 1000 || sys.output != OUT_BT)
		return G_SOURCE_CONTINUE;
	resume_src = 0;
	if ((c = mpdc()) && !mpd_run_pause(c, false))
		mpdc_report("pause");
	return G_SOURCE_REMOVE;
}

static void codec_sync(void);

static gboolean sync_due(gpointer data)
{
	(void)data;
	sync_src = 0;
	a2dp.switching = false;
	codec_sync();
	return G_SOURCE_REMOVE;
}

static void sync_later(gint64 ms)
{
	if (sync_src)
		g_source_remove(sync_src);
	sync_src = g_timeout_add((guint)ms, sync_due, NULL);
}

static void select_done(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GVariant *v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &e);
	char msg[160];

	(void)data;
	if (v)
		g_variant_unref(v);
	if (e && a2dp.tries < SWITCH_TRIES) {
		logmsg(LOG_WARNING, "bluetooth: codec %s: %s, retrying", a2dp.tried, e->message);
		g_error_free(e);
		a2dp.tried[0] = 0;
		sync_later(SWITCH_RETRY_MS);
		return;
	}
	a2dp.switching = false;
	output_update();
	if (e) {
		const char *m = strrchr(e->message, ':');
		logmsg(LOG_WARNING, "bluetooth: codec %s: %s", a2dp.tried, e->message);
		snprintf(msg, sizeof(msg), "%s failed%s%s", codec_label(a2dp.tried), m ? ":" : "", m ? m + 1 : "");
		g_error_free(e);
	} else {
		snprintf(msg, sizeof(msg), "Bluetooth codec: %s", codec_label(a2dp.tried));
	}
	ev_toast(msg);
}

static void codec_sync(void)
{
	struct mpd_connection *c;
	GDBusInterface *i;
	const char *want;
	gint64 age = (g_get_monotonic_time() - a2dp.since) / 1000;

	if (rx() || !a2dp.path[0] || a2dp.switching || !(want = codec_wanted()) || !strcmp(want, a2dp.codec) || !strcmp(want, a2dp.tried))
		return;
	if (!sys.fake_hw && age < SWITCH_SETTLE_MS) {
		sync_later(SWITCH_SETTLE_MS - age);
		return;
	}
	if (sys.fake_hw) {
		snprintf(a2dp.codec, sizeof(a2dp.codec), "%s", want);
		schedule_update();
		return;
	}
	if (!ba_om || !(i = g_dbus_object_manager_get_interface(ba_om, a2dp.path, BA_PCM)))
		return;
	logmsg(LOG_INFO, "bluetooth: codec %s -> %s", a2dp.codec, want);
	snprintf(a2dp.tried, sizeof(a2dp.tried), "%s", want);
	a2dp.tries++;
	if (sys.play == PS_PLAY && sys.output == OUT_BT && (c = mpdc())) {
		if (!mpd_run_pause(c, true))
			mpdc_report("pause");
		else if (!resume_src)
			resume_src = g_timeout_add(RESUME_POLL_MS, resume_poll, NULL);
		a2dp.resume_until = g_get_monotonic_time() + (gint64)RESUME_WAIT_MS * 1000;
	}
	a2dp.switching = true;
	g_dbus_proxy_call(G_DBUS_PROXY(i), "SelectCodec", g_variant_new("(sa{sv})", want, NULL), G_DBUS_CALL_FLAGS_NONE, SWITCH_MS,
			  NULL, select_done, NULL);
	g_object_unref(i);
}

static void codecs_done(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GVariant *v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &e), *props;
	GVariantIter *it;
	const char *name;
	size_t n = 0;

	(void)data;
	if (!v) {
		logmsg(LOG_WARNING, "bluetooth: GetCodecs: %s", e->message);
		g_error_free(e);
		return;
	}
	if (!strcmp(g_dbus_proxy_get_object_path(G_DBUS_PROXY(src)), a2dp.path)) {
		a2dp.codecs[0] = 0;
		g_variant_get(v, "(a{sa{sv}})", &it);
		while (g_variant_iter_next(it, "{&s@a{sv}}", &name, &props)) {
			if (n < sizeof(a2dp.codecs))
				n += snprintf(a2dp.codecs + n, sizeof(a2dp.codecs) - n, "%s%s", n ? "," : "", name);
			g_variant_unref(props);
		}
		g_variant_iter_free(it);
		codec_sync();
	}
	g_variant_unref(v);
}

static gboolean codecs_refresh(gpointer data)
{
	GDBusInterface *i;

	(void)data;
	codecs_src = 0;
	if (!rx() && ba_om && a2dp.path[0] && (i = g_dbus_object_manager_get_interface(ba_om, a2dp.path, BA_PCM))) {
		g_dbus_proxy_call(G_DBUS_PROXY(i), "GetCodecs", NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, codecs_done, NULL);
		g_object_unref(i);
	}
	return G_SOURCE_REMOVE;
}

static void sep_changed(GDBusObject *o)
{
	const char *dev = strstr(g_dbus_object_get_object_path(o), "/dev_"), *pcm = strstr(a2dp.path, "/dev_");
	size_t n = strlen("/dev_00_00_00_00_00_00");

	if (!dev || !pcm || strncmp(dev, pcm, n) || !g_str_has_prefix(dev + n, "/sep"))
		return;
	if (codecs_src)
		g_source_remove(codecs_src);
	codecs_src = g_timeout_add(CODECS_REFRESH_MS, codecs_refresh, NULL);
}

static void pcm_seen(GDBusObject *o)
{
	const char *path = g_dbus_object_get_object_path(o), *dev = strstr(path, "/dev_");
	GDBusProxy *p;

	if (!dev || !g_str_has_suffix(path, rx() ? "/a2dpsnk/source" : "/a2dpsrc/sink") || !(p = iface_of(o, BA_PCM)))
		return;
	snprintf(a2dp.mac, sizeof(a2dp.mac), "%.17s", dev + strlen("/dev_"));
	g_strdelimit(a2dp.mac, "_", ':');
	snprintf(a2dp.path, sizeof(a2dp.path), "%s", path);
	prop_str(p, "Codec", a2dp.codec, sizeof(a2dp.codec));
	a2dp.rate = prop_int(p, "Sampling", 0);
	a2dp.codecs[0] = 0;
	a2dp.since = g_get_monotonic_time();
	logmsg(LOG_INFO, "bluetooth: A2DP %s, codec %s, %d Hz", a2dp.mac, a2dp.codec, a2dp.rate);
	if (!rx())
		g_dbus_proxy_call(p, "GetCodecs", NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, codecs_done, NULL);
	g_object_unref(p);
	schedule_update();
	output_update();
}

static void ba_added(GDBusObjectManager *m, GDBusObject *o, gpointer data)
{
	(void)m;
	(void)data;
	pcm_seen(o);
}

static void ba_removed(GDBusObjectManager *m, GDBusObject *o, gpointer data)
{
	(void)m;
	(void)data;
	if (strcmp(g_dbus_object_get_object_path(o), a2dp.path))
		return;
	a2dp.path[0] = a2dp.codec[0] = a2dp.codecs[0] = 0;
	a2dp.rate = 0;
	schedule_update();
	output_update();
}

static void ba_props(GDBusObjectManagerClient *m, GDBusObjectProxy *o, GDBusProxy *p, GVariant *changed,
		     const gchar *const *invalidated, gpointer data)
{
	(void)m;
	(void)o;
	(void)changed;
	(void)invalidated;
	(void)data;
	if (strcmp(g_dbus_proxy_get_object_path(p), a2dp.path) || strcmp(g_dbus_proxy_get_interface_name(p), BA_PCM))
		return;
	prop_str(p, "Codec", a2dp.codec, sizeof(a2dp.codec));
	a2dp.rate = prop_int(p, "Sampling", a2dp.rate);
	schedule_update();
}

static void ba_ready(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GList *objs;

	(void)src;
	(void)data;
	ba_om = g_dbus_object_manager_client_new_for_bus_finish(res, &e);
	if (!ba_om) {
		logmsg(LOG_ERR, "bluealsa object manager: %s", e->message);
		g_error_free(e);
		return;
	}
	g_signal_connect(ba_om, "object-added", G_CALLBACK(ba_added), NULL);
	g_signal_connect(ba_om, "object-removed", G_CALLBACK(ba_removed), NULL);
	g_signal_connect(ba_om, "interface-proxy-properties-changed", G_CALLBACK(ba_props), NULL);
	objs = g_dbus_object_manager_get_objects(ba_om);
	for (GList *l = objs; l; l = l->next)
		pcm_seen(l->data);
	g_list_free_full(objs, g_object_unref);
}

static int codec_set(const char *mac, const char *name, char *err, size_t errlen)
{
	const char *c = NULL;
	char key[48];

	for (size_t i = 0; name && i < G_N_ELEMENTS(all_codecs); i++)
		if (!g_ascii_strcasecmp(name, all_codecs[i]))
			c = all_codecs[i];
	if (!mac || !mac[0] || !name || (!c && g_ascii_strcasecmp(name, "auto"))) {
		snprintf(err, errlen, "usage: bt codec MAC auto|SBC|AAC|aptX|aptX-HD|LDAC|Opus");
		return -1;
	}
	codec_key(mac, key, sizeof(key));
	if (c)
		state_set_str(key, c);
	else
		state_del(key);
	if (!g_ascii_strcasecmp(mac, a2dp.mac)) {
		a2dp.tried[0] = 0;
		a2dp.tries = 0;
		codec_sync();
	}
	return 0;
}

static void codec_fields(struct kvbuf *b, const char *mac)
{
	const char *pref = codec_pref(mac);

	kv_str(b, "codec_pref", pref ? pref : "auto");
	if (a2dp.path[0] && !g_ascii_strcasecmp(mac, a2dp.mac)) {
		kv_str(b, "codec", a2dp.codec);
		kv_str(b, "codecs", a2dp.codecs);
		kv_str(b, "absvol", volume_abs_status());
	}
}

static void on_object(GDBusObjectManager *m, GDBusObject *o, gpointer data)
{
	(void)m;
	(void)data;
	sep_changed(o);
	player_sync();
	schedule_update();
}

static void on_iface(GDBusObjectManager *m, GDBusObject *o, GDBusInterface *i, gpointer data)
{
	(void)i;
	on_object(m, o, data);
}

static void rx_scan(void);

static void on_props(GDBusObjectManagerClient *m, GDBusObjectProxy *o, GDBusProxy *p, GVariant *changed,
		     const gchar *const *invalidated, gpointer data)
{
	const char *name = g_dbus_proxy_get_interface_name(p);

	(void)m;
	(void)o;
	(void)changed;
	(void)invalidated;
	(void)data;
	if (!strcmp(name, "org.bluez.Device1") || !strcmp(name, "org.bluez.Battery1"))
		schedule_update();
	else if (!strcmp(name, TRANSPORT_IFACE) || !strcmp(name, CONTROL_IFACE))
		transport_scan();
	if (rx() && (!strcmp(name, CONTROL_IFACE) || !strcmp(name, MEDIA_PLAYER_IFACE) || !strcmp(name, "org.bluez.Adapter1")))
		rx_scan();
}

static gboolean reconnect(gpointer data);
static gboolean rx_boot(gpointer data);

static void on_owner(GObject *obj, GParamSpec *spec, gpointer data)
{
	gchar *owner = g_dbus_object_manager_client_get_name_owner(G_DBUS_OBJECT_MANAGER_CLIENT(obj));

	(void)spec;
	(void)data;
	if (owner) {
		logmsg(LOG_INFO, "bluetoothd up, registering agent");
		register_agent();
		player_sync();
		if (rx())
			g_timeout_add_seconds(2, rx_boot, GINT_TO_POINTER(RX_BOOT_TRIES));
		else if (lost_mac[0]) {
			reconnect_tries = 0;
			g_timeout_add(RECONNECT_MS, reconnect, NULL);
		}
	} else if (sys.bt_dev[0]) {
		logmsg(LOG_WARNING, "bluetoothd gone while %s was connected", sys.bt_dev);
		snprintf(lost_mac, sizeof(lost_mac), "%s", sys.bt_dev);
	}
	g_free(owner);
	schedule_update();
}

static void om_ready(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GDBusNodeInfo *info;

	(void)src;
	(void)data;
	om = g_dbus_object_manager_client_new_for_bus_finish(res, &e);
	if (!om) {
		logmsg(LOG_ERR, "bluez object manager: %s", e->message);
		g_error_free(e);
		return;
	}
	bus = g_dbus_object_manager_client_get_connection(G_DBUS_OBJECT_MANAGER_CLIENT(om));
	info = g_dbus_node_info_new_for_xml(agent_xml, NULL);
	agent_id = g_dbus_connection_register_object(bus, AGENT_PATH, info->interfaces[0], &agent_vtable, NULL, NULL, &e);
	g_dbus_node_info_unref(info);
	if (!agent_id) {
		logmsg(LOG_ERR, "agent export: %s", e->message);
		g_clear_error(&e);
	}
	info = g_dbus_node_info_new_for_xml(player_xml, NULL);
	player_id = g_dbus_connection_register_object(bus, PLAYER_PATH, info->interfaces[0], &player_vtable, NULL, NULL, &e);
	g_dbus_node_info_unref(info);
	if (!player_id) {
		logmsg(LOG_ERR, "player export: %s", e->message);
		g_clear_error(&e);
	}
	g_signal_connect(om, "notify::name-owner", G_CALLBACK(on_owner), NULL);
	g_signal_connect(om, "object-added", G_CALLBACK(on_object), NULL);
	g_signal_connect(om, "object-removed", G_CALLBACK(on_object), NULL);
	g_signal_connect(om, "interface-added", G_CALLBACK(on_iface), NULL);
	g_signal_connect(om, "interface-removed", G_CALLBACK(on_iface), NULL);
	g_signal_connect(om, "interface-proxy-properties-changed", G_CALLBACK(on_props), NULL);
	on_owner(G_OBJECT(om), NULL, NULL);
}

void bt_init(void)
{
	sys.bt_bat = -1;
	if (sys.mode == MODE_AIRPLAY || sys.mode == MODE_RTP)
		return;
	if (sys.fake_hw && rx()) {
		snprintf(sys.bt_dev, sizeof(sys.bt_dev), FAKE_MAC);
		snprintf(sys.bt_name, sizeof(sys.bt_name), "Fake phone");
		snprintf(a2dp.mac, sizeof(a2dp.mac), FAKE_MAC);
		snprintf(a2dp.path, sizeof(a2dp.path), "/fake");
		snprintf(a2dp.codec, sizeof(a2dp.codec), "AAC");
		snprintf(sys.bt_codec, sizeof(sys.bt_codec), "AAC");
		a2dp.rate = sys.rx.rate = 44100;
		snprintf(sys.rx.status, sizeof(sys.rx.status), "playing");
		snprintf(sys.rx.title, sizeof(sys.rx.title), "Fake song 1");
		snprintf(sys.rx.artist, sizeof(sys.rx.artist), "Fake artist");
		snprintf(sys.rx.album, sizeof(sys.rx.album), "Fake album");
		snprintf(sys.rx.name, sizeof(sys.rx.name), "Fake");
		tr.level = 64;
		return;
	}
	if (sys.fake_hw) {
		snprintf(sys.bt_dev, sizeof(sys.bt_dev), FAKE_MAC);
		snprintf(sys.bt_name, sizeof(sys.bt_name), "Fake headset");
		sys.bt_bat = 60;
		snprintf(a2dp.mac, sizeof(a2dp.mac), FAKE_MAC);
		snprintf(a2dp.path, sizeof(a2dp.path), "/fake");
		snprintf(a2dp.codecs, sizeof(a2dp.codecs), "SBC,aptX,aptX-HD,LDAC");
		snprintf(a2dp.codec, sizeof(a2dp.codec), "%s", codec_wanted());
		snprintf(sys.bt_codec, sizeof(sys.bt_codec), "%s", a2dp.codec);
		tr.level = 64;
		return;
	}
	g_dbus_object_manager_client_new_for_bus(G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_NONE, "org.bluez", "/",
						 NULL, NULL, NULL, NULL, om_ready, NULL);
	g_dbus_object_manager_client_new_for_bus(G_BUS_TYPE_SYSTEM, G_DBUS_OBJECT_MANAGER_CLIENT_FLAGS_DO_NOT_AUTO_START,
						 "org.bluealsa", "/org/bluealsa", NULL, NULL, NULL, NULL, ba_ready, NULL);
}

static GDBusProxy *device(const char *mac)
{
	GList *objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	GDBusProxy *found = NULL;
	char addr[24];

	for (GList *l = objs; l && !found; l = l->next) {
		GDBusProxy *d = iface_of(l->data, "org.bluez.Device1");
		if (!d)
			continue;
		prop_str(d, "Address", addr, sizeof(addr));
		if (!g_ascii_strcasecmp(addr, mac))
			found = d;
		else
			g_object_unref(d);
	}
	g_list_free_full(objs, g_object_unref);
	return found;
}

static void set_prop(GDBusProxy *p, const char *iface, const char *name, GVariant *v)
{
	g_dbus_proxy_call(p, "org.freedesktop.DBus.Properties.Set", g_variant_new("(ssv)", iface, name, v), G_DBUS_CALL_FLAGS_NONE,
			  5000, NULL, NULL, NULL);
}

static void trust(GDBusProxy *d)
{
	set_prop(d, "org.bluez.Device1", "Trusted", g_variant_new_boolean(TRUE));
}

static void rx_announce(void)
{
	struct kvbuf b;

	kv_init(&b);
	kv_raw(&b, "!btrx");
	kv_str(&b, "status", sys.rx.status);
	kv_str(&b, "title", sys.rx.title);
	kv_str(&b, "artist", sys.rx.artist);
	kv_str(&b, "album", sys.rx.album);
	kv_int(&b, "rate", sys.rx.rate);
	kv_int(&b, "visible", sys.rx.visible);
	kv_str(&b, "name", sys.rx.name);
	ev_kv(&b);
}

static bool rx_discoverable(char *name, size_t len)
{
	GDBusProxy *a;
	bool on;

	if (name)
		snprintf(name, len, "%s", sys.fake_hw ? "Fake" : "");
	if (sys.fake_hw)
		return sys.rx.visible;
	if (!(a = adapter()))
		return false;
	on = prop_bool(a, "Discoverable");
	if (name)
		prop_str(a, "Alias", name, len);
	g_object_unref(a);
	return on;
}

static void rx_visible(bool on)
{
	GDBusProxy *a;

	if (on)
		pair_until = g_get_monotonic_time() + (gint64)RX_VISIBLE_S * 1000000;
	if (sys.fake_hw) {
		sys.rx.visible = on;
		rx_announce();
		return;
	}
	if (!(a = adapter()))
		return;
	logmsg(LOG_INFO, "bluetooth: receiver %s", on ? "visible, pairing open" : "hidden");
	if (on)
		set_prop(a, "org.bluez.Adapter1", "Pairable", g_variant_new_boolean(TRUE));
	set_prop(a, "org.bluez.Adapter1", "Discoverable", g_variant_new_boolean(on));
	g_object_unref(a);
}

static bool rx_player(char *out, size_t len)
{
	GDBusProxy *d = om && sys.bt_dev[0] ? device(sys.bt_dev) : NULL;
	GDBusInterface *c;
	GVariant *v;
	const char *dev;
	size_t n;

	out[0] = 0;
	if (!d)
		return false;
	dev = g_dbus_proxy_get_object_path(d);
	n = strlen(dev);
	if ((c = g_dbus_object_manager_get_interface(om, dev, CONTROL_IFACE))) {
		if ((v = g_dbus_proxy_get_cached_property(G_DBUS_PROXY(c), "Player"))) {
			snprintf(out, len, "%s", g_variant_get_string(v, NULL));
			g_variant_unref(v);
		}
		g_object_unref(c);
	}
	if (!out[0]) {
		GList *objs = g_dbus_object_manager_get_objects(om);
		for (GList *l = objs; l && !out[0]; l = l->next) {
			const char *p = g_dbus_object_get_object_path(l->data);
			GDBusInterface *i;
			if (strncmp(p, dev, n) || p[n] != '/' || !(i = g_dbus_object_get_interface(l->data, MEDIA_PLAYER_IFACE)))
				continue;
			snprintf(out, len, "%s", p);
			g_object_unref(i);
		}
		g_list_free_full(objs, g_object_unref);
	}
	g_object_unref(d);
	return out[0] != 0;
}

static void track_str(GVariant *track, const char *key, char *out, size_t len)
{
	const char *s = "";

	if (track)
		g_variant_lookup(track, key, "&s", &s);
	snprintf(out, len, "%s", s);
}

static void rx_scan(void)
{
	struct rx r = { 0 };
	char path[160];
	GDBusInterface *p;

	if (sys.fake_hw || !rx())
		return;
	if (rx_player(path, sizeof(path)) && (p = g_dbus_object_manager_get_interface(om, path, MEDIA_PLAYER_IFACE))) {
		GVariant *t = g_dbus_proxy_get_cached_property(G_DBUS_PROXY(p), "Track");
		prop_str(G_DBUS_PROXY(p), "Status", r.status, sizeof(r.status));
		track_str(t, "Title", r.title, sizeof(r.title));
		track_str(t, "Artist", r.artist, sizeof(r.artist));
		track_str(t, "Album", r.album, sizeof(r.album));
		if (t)
			g_variant_unref(t);
		g_object_unref(p);
	}
	r.rate = a2dp.path[0] ? a2dp.rate : 0;
	r.visible = rx_discoverable(r.name, sizeof(r.name));
	if (!strcmp(r.status, sys.rx.status) && !strcmp(r.title, sys.rx.title) && !strcmp(r.artist, sys.rx.artist) &&
	    !strcmp(r.album, sys.rx.album) && !strcmp(r.name, sys.rx.name) && r.rate == sys.rx.rate && r.visible == sys.rx.visible)
		return;
	sys.rx = r;
	rx_announce();
}

static void disconnect(GDBusProxy *d, const char *what, const char *addr)
{
	logmsg(LOG_INFO, "bluetooth: receiver mode, disconnecting %s %s", what, addr);
	g_dbus_proxy_call(d, "Disconnect", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, NULL, NULL);
}

static void rx_update(void)
{
	GList *objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	char cur[24] = "", cur_name[64] = "", new_mac[24] = "", new_name[64] = "", addr[24];
	bool was = sys.bt_dev[0] != 0;
	GDBusProxy *old;

	for (GList *l = objs; l; l = l->next) {
		GDBusProxy *d = iface_of(l->data, "org.bluez.Device1");
		if (!d)
			continue;
		prop_str(d, "Address", addr, sizeof(addr));
		if (prop_bool(d, "Paired") && !prop_bool(d, "Trusted") && g_get_monotonic_time() < pair_until)
			trust(d);
		if (prop_bool(d, "Connected") && has_uuid(d, A2DP_SOURCE)) {
			if (!g_ascii_strcasecmp(addr, sys.bt_dev)) {
				snprintf(cur, sizeof(cur), "%s", addr);
				prop_str(d, "Alias", cur_name, sizeof(cur_name));
			} else if (!new_mac[0]) {
				snprintf(new_mac, sizeof(new_mac), "%s", addr);
				prop_str(d, "Alias", new_name, sizeof(new_name));
			}
		} else if (prop_bool(d, "Connected") && has_uuid(d, A2DP_SINK)) {
			disconnect(d, "headset", addr);
		}
		g_object_unref(d);
	}
	g_list_free_full(objs, g_object_unref);
	if (new_mac[0] && cur[0] && (old = device(cur))) {
		disconnect(old, "the previous phone", cur);
		g_object_unref(old);
	}
	if (new_mac[0])
		headset_set(new_mac, new_name, -1);
	else
		headset_set(cur, cur_name, -1);
	if (sys.bt_dev[0] && rx_discoverable(NULL, 0))
		rx_visible(false);
	if (was != (sys.bt_dev[0] != 0))
		power_on_play_state();
	transport_scan();
	rx_scan();
}

static bool paired_phone(void)
{
	GList *objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	bool found = false;

	for (GList *l = objs; l && !found; l = l->next) {
		GDBusProxy *d = iface_of(l->data, "org.bluez.Device1");
		if (!d)
			continue;
		found = prop_bool(d, "Paired") && has_uuid(d, A2DP_SOURCE);
		g_object_unref(d);
	}
	g_list_free_full(objs, g_object_unref);
	return found;
}

static gboolean rx_boot(gpointer data)
{
	int left = GPOINTER_TO_INT(data);
	GDBusProxy *a = adapter();
	bool powered = a && prop_bool(a, "Powered");

	if (a)
		g_object_unref(a);
	if (!powered) {
		if (left > 1)
			g_timeout_add_seconds(2, rx_boot, GINT_TO_POINTER(left - 1));
		return G_SOURCE_REMOVE;
	}
	if (!paired_phone() && !sys.bt_dev[0])
		rx_visible(true);
	rx_scan();
	return G_SOURCE_REMOVE;
}

bool bt_rx_playing(void)
{
	return !strcmp(sys.rx.status, "playing");
}

void bt_rx_action(const char *a)
{
	bool next = !strcmp(a, "next"), prev = !strcmp(a, "prev");
	const char *m = next ? "Next" : prev ? "Previous" : !strcmp(a, "pause") || (!strcmp(a, "play_pause") && bt_rx_playing()) ? "Pause" : "Play";
	char path[160];
	GDBusProxy *d;

	if (sys.fake_hw) {
		if (next || prev)
			snprintf(sys.rx.title, sizeof(sys.rx.title), "Fake song %s", next ? "2" : "0");
		else
			snprintf(sys.rx.status, sizeof(sys.rx.status), "%s", m[1] == 'a' ? "paused" : "playing");
		rx_announce();
		return;
	}
	if (!bus || !sys.bt_dev[0]) {
		ev_toast("No phone connected");
		return;
	}
	if (rx_player(path, sizeof(path))) {
		g_dbus_connection_call(bus, "org.bluez", path, MEDIA_PLAYER_IFACE, m, NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
				       call_done, (gpointer)m);
	} else if ((d = device(sys.bt_dev))) {
		g_dbus_connection_call(bus, "org.bluez", g_dbus_proxy_get_object_path(d), CONTROL_IFACE, m, NULL, NULL,
				       G_DBUS_CALL_FLAGS_NONE, 5000, NULL, call_done, (gpointer)m);
		g_object_unref(d);
	}
}

static gboolean settle_due(gpointer data)
{
	(void)data;
	tr.src = 0;
	transport_scan();
	return G_SOURCE_REMOVE;
}

static void transport_scan(void)
{
	GDBusProxy *d = om && sys.bt_dev[0] ? device(sys.bt_dev) : NULL;
	char path[sizeof(tr.path)] = "";
	int level = -1, prev = tr.level;
	bool control = false, ready;
	gint64 age;

	if (d) {
		const char *dev = g_dbus_proxy_get_object_path(d);
		size_t n = strlen(dev);
		GDBusInterface *c = g_dbus_object_manager_get_interface(om, dev, CONTROL_IFACE);
		GList *objs = g_dbus_object_manager_get_objects(om);
		if (c) {
			control = prop_bool(G_DBUS_PROXY(c), "Connected");
			g_object_unref(c);
		}
		for (GList *l = objs; l && !path[0]; l = l->next) {
			const char *p = g_dbus_object_get_object_path(l->data);
			GDBusProxy *t;
			if (strncmp(p, dev, n) || p[n] != '/' || !(t = iface_of(l->data, TRANSPORT_IFACE)))
				continue;
			snprintf(path, sizeof(path), "%s", p);
			level = prop_int(t, "Volume", -1);
			g_object_unref(t);
		}
		g_list_free_full(objs, g_object_unref);
		g_object_unref(d);
	}
	if (!control)
		tr.control_since = 0;
	else if (!tr.control_since)
		tr.control_since = now_ms();
	age = control ? now_ms() - tr.control_since : -1;
	if (path[0] && level >= 0 && age >= 0 && age < ABS_SETTLE_MS && !tr.src)
		tr.src = g_timeout_add((guint)(ABS_SETTLE_MS - age), settle_due, NULL);
	ready = path[0] && level >= 0 && age >= ABS_SETTLE_MS;
	snprintf(tr.path, sizeof(tr.path), "%s", path);
	tr.level = level;
	if (ready != tr.ready) {
		tr.ready = ready;
		logmsg(LOG_INFO, "bluetooth: AVRCP volume %s, headset at %d", ready ? "ready" : "gone", level);
		volume_abs_sync();
	} else if (ready && level != prev) {
		volume_on_headset(level);
	}
}

static gboolean abs_done_later(gpointer data)
{
	volume_abs_done(GPOINTER_TO_INT(data));
	return G_SOURCE_REMOVE;
}

static void abs_set_done(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, &e);
	int err = 0;

	(void)data;
	if (v)
		g_variant_unref(v);
	if (e) {
		logmsg(LOG_WARNING, "bluetooth: headset volume: %s", e->message);
		err = strstr(e->message, "(-95)") ? -ENOTSUP : -EIO;
		g_error_free(e);
	}
	volume_abs_done(err);
}

bool bt_sink_ready(void)
{
	return !rx() && a2dp.path[0];
}

bool bt_switching(void)
{
	return a2dp.switching;
}

static void fake_link(bool up)
{
	if (up)
		snprintf(a2dp.path, sizeof(a2dp.path), "/fake");
	else
		a2dp.path[0] = 0;
	headset_set(up ? FAKE_MAC : "", up ? "Fake headset" : "", up ? 60 : -1);
	output_update();
}

static void fake_phone(bool up)
{
	snprintf(a2dp.path, sizeof(a2dp.path), "%s", up ? "/fake" : "");
	snprintf(sys.rx.status, sizeof(sys.rx.status), "%s", up ? "playing" : "");
	headset_set(up ? FAKE_MAC : "", up ? "Fake phone" : "", -1);
	if (up && sys.rx.visible)
		rx_visible(false);
	else
		rx_announce();
}

bool bt_abs_ready(void)
{
	return sys.fake_hw ? sys.bt_dev[0] != 0 : tr.ready;
}

int bt_abs_level(void)
{
	return tr.level;
}

void bt_abs_set(int level)
{
	if (sys.fake_hw) {
		tr.level = level;
		g_idle_add(abs_done_later, GINT_TO_POINTER(0));
	} else if (!bus || !tr.path[0]) {
		g_idle_add(abs_done_later, GINT_TO_POINTER(-ENODEV));
	} else {
		g_dbus_connection_call(bus, "org.bluez", tr.path, "org.freedesktop.DBus.Properties", "Set",
				       g_variant_new("(ssv)", TRANSPORT_IFACE, "Volume", g_variant_new_uint16((guint16)level)), NULL,
				       G_DBUS_CALL_FLAGS_NONE, 5000, NULL, abs_set_done, NULL);
	}
}

static void abs_fields(struct kvbuf *out, const char *arg)
{
	struct kvbuf b;

	if (sys.fake_hw && arg && arg[0]) {
		tr.level = atoi(arg);
		volume_on_headset(tr.level);
	}
	kv_init(&b);
	kv_raw(&b, "= absvol");
	kv_str(&b, "status", volume_abs_status());
	kv_int(&b, "level", tr.level);
	kv_str(&b, "transport", tr.path);
	kv_end(&b);
	kv_append(out, b.s);
	kv_free(&b);
}

static void reconnect_done(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GVariant *v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &e);

	(void)data;
	if (v)
		g_variant_unref(v);
	if (!e) {
		logmsg(LOG_INFO, "bluetooth: reconnected %s", lost_mac);
		lost_mac[0] = 0;
		return;
	}
	logmsg(LOG_WARNING, "bluetooth: reconnect %s: %s", lost_mac, e->message);
	g_error_free(e);
	if (++reconnect_tries < RECONNECT_TRIES)
		g_timeout_add(RECONNECT_MS, reconnect, NULL);
	else
		lost_mac[0] = 0;
}

static gboolean reconnect(gpointer data)
{
	GDBusProxy *d;

	(void)data;
	if (!lost_mac[0] || sys.bt_dev[0] || !set_get_bool("bt.enabled") || !set_get_bool("bt.autoreconnect")) {
		lost_mac[0] = 0;
		return G_SOURCE_REMOVE;
	}
	if (!(d = device(lost_mac))) {
		if (++reconnect_tries < RECONNECT_TRIES)
			return G_SOURCE_CONTINUE;
		lost_mac[0] = 0;
		return G_SOURCE_REMOVE;
	}
	logmsg(LOG_INFO, "bluetooth: reconnecting %s after a bluetoothd restart", lost_mac);
	g_dbus_proxy_call(d, "Connect", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, reconnect_done, NULL);
	g_object_unref(d);
	return G_SOURCE_REMOVE;
}

static bool unnamed(const char *name, const char *addr)
{
	if (!name[0])
		return true;
	for (; *name && *addr; name++, addr++)
		if (*name != *addr && !(*name == '-' && *addr == ':'))
			return false;
	return !*name && !*addr;
}

static void list(struct kvbuf *out)
{
	GList *objs = om ? g_dbus_object_manager_get_objects(om) : NULL;
	GDBusProxy *a = adapter();
	struct kvbuf b;
	char s[128];

	if (sys.fake_hw) {
		kv_init(&b);
		kv_raw(&b, "= adapter present=1 powered=1 discovering=0 address=00:00:00:00:00:00 name=Fake");
		kv_int(&b, "enabled", set_get_bool("bt.enabled"));
		kv_end(&b);
		kv_append(out, b.s);
		kv_free(&b);
		kv_init(&b);
		kv_raw(&b, "= device mac=" FAKE_MAC " icon=audio-headphones paired=1 trusted=1 audio=1 rssi=0");
		kv_int(&b, "connected", a2dp.path[0] != 0);
		kv_str(&b, "name", "Fake headset");
		kv_int(&b, "battery", sys.bt_bat);
		codec_fields(&b, FAKE_MAC);
		kv_end(&b);
		kv_append(out, b.s);
		kv_free(&b);
		return;
	}
	kv_init(&b);
	kv_raw(&b, "= adapter");
	kv_int(&b, "present", a != NULL);
	if (a) {
		kv_int(&b, "powered", prop_bool(a, "Powered"));
		kv_int(&b, "discovering", prop_bool(a, "Discovering"));
		prop_str(a, "Address", s, sizeof(s));
		kv_str(&b, "address", s);
		prop_str(a, "Alias", s, sizeof(s));
		kv_str(&b, "name", s);
		g_object_unref(a);
	}
	kv_int(&b, "enabled", set_get_bool("bt.enabled"));
	kv_end(&b);
	kv_append(out, b.s);
	kv_free(&b);
	for (GList *l = objs; l; l = l->next) {
		GDBusProxy *d = iface_of(l->data, "org.bluez.Device1");
		char addr[24], name[128], icon[48];
		bool paired, audio;
		if (!d)
			continue;
		prop_str(d, "Address", addr, sizeof(addr));
		prop_str(d, "Alias", name, sizeof(name));
		prop_str(d, "Icon", icon, sizeof(icon));
		paired = prop_bool(d, "Paired");
		audio = is_audio(d);
		if (paired || (audio && !unnamed(name, addr))) {
			kv_init(&b);
			kv_raw(&b, "= device");
			kv_str(&b, "mac", addr);
			kv_str(&b, "name", name);
			kv_str(&b, "icon", icon);
			kv_int(&b, "paired", paired);
			kv_int(&b, "connected", prop_bool(d, "Connected"));
			kv_int(&b, "trusted", prop_bool(d, "Trusted"));
			kv_int(&b, "audio", audio);
			kv_int(&b, "rssi", prop_int(d, "RSSI", 0));
			kv_int(&b, "battery", battery_of(l->data));
			codec_fields(&b, addr);
			kv_end(&b);
			kv_append(out, b.s);
			kv_free(&b);
		}
		g_object_unref(d);
	}
	g_list_free_full(objs, g_object_unref);
}

static void toast_result(GObject *src, GAsyncResult *res, gpointer data)
{
	GError *e = NULL;
	GVariant *v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &e);
	char msg[200];

	if (v)
		g_variant_unref(v);
	if (e) {
		const char *m = strrchr(e->message, ':');
		snprintf(msg, sizeof(msg), "%s failed%s%s", (const char *)data, m ? ":" : "", m ? m + 1 : "");
		logmsg(LOG_WARNING, "bluetooth %s: %s", (const char *)data, e->message);
		g_error_free(e);
	} else {
		snprintf(msg, sizeof(msg), "%s: done", (const char *)data);
	}
	ev_toast(msg);
}

static void paired(GObject *src, GAsyncResult *res, gpointer data)
{
	GDBusProxy *d = G_DBUS_PROXY(src);
	GError *e = NULL;
	GVariant *v = g_dbus_proxy_call_finish(d, res, &e);

	(void)data;
	if (v)
		g_variant_unref(v);
	if (e && !strstr(e->message, "AlreadyExists")) {
		char msg[200];
		const char *m = strrchr(e->message, ':');
		snprintf(msg, sizeof(msg), "Pairing failed%s%s", m ? ":" : "", m ? m + 1 : "");
		ev_toast(msg);
		g_error_free(e);
		g_object_unref(d);
		return;
	}
	g_clear_error(&e);
	trust(d);
	ev_toast("Paired, connecting…");
	g_dbus_proxy_call(d, "Connect", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, toast_result, "Connect");
	g_object_unref(d);
}

bool bt_busy(void)
{
	return scan_src || g_get_monotonic_time() < pair_until;
}

static gboolean scan_stop(gpointer data)
{
	GDBusProxy *a = adapter();

	(void)data;
	scan_src = 0;
	if (a) {
		g_dbus_proxy_call(a, "StopDiscovery", NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL, NULL);
		g_object_unref(a);
	}
	return G_SOURCE_REMOVE;
}

static void scan(int secs)
{
	GDBusProxy *a = adapter();
	GVariantBuilder f;

	if (!a)
		return;
	g_variant_builder_init(&f, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&f, "{sv}", "Transport", g_variant_new_string("bredr"));
	g_dbus_proxy_call(a, "SetDiscoveryFilter", g_variant_new("(a{sv})", &f), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL, NULL);
	g_dbus_proxy_call(a, "StartDiscovery", NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, NULL, NULL);
	if (scan_src)
		g_source_remove(scan_src);
	scan_src = g_timeout_add_seconds(secs > 0 ? secs : 20, scan_stop, NULL);
	g_object_unref(a);
}

int bt_command(const char *verb, const char *mac, const char *arg, struct kvbuf *out, char *err, size_t errlen)
{
	GDBusProxy *d, *a;
	char key[48];

	if (!strcmp(verb, "list")) {
		list(out);
		return 0;
	}
	if (!strcmp(verb, "codec"))
		return codec_set(mac, arg, err, errlen);
	if (!strcmp(verb, "absvol")) {
		abs_fields(out, mac);
		return 0;
	}
	if (!strcmp(verb, "visible")) {
		if (!rx()) {
			snprintf(err, errlen, "only in Bluetooth receiver mode");
			return -1;
		}
		rx_visible(!mac || strcmp(mac, "off"));
		return 0;
	}
	if (sys.fake_hw && (!strcmp(verb, "connect") || !strcmp(verb, "disconnect"))) {
		(rx() ? fake_phone : fake_link)(verb[0] == 'c');
		return 0;
	}
	if (!om || !(a = adapter())) {
		snprintf(err, errlen, "Bluetooth is off");
		return -1;
	}
	if (!strcmp(verb, "scan")) {
		g_object_unref(a);
		scan(atoi(mac ? mac : "0"));
		return 0;
	}
	if (!mac || !(d = device(mac))) {
		g_object_unref(a);
		snprintf(err, errlen, "unknown device");
		return -1;
	}
	if (!strcmp(verb, "pair")) {
		pair_until = g_get_monotonic_time() + (gint64)(CALL_MS + 5000) * 1000;
		scan_stop(NULL);
		if (prop_bool(d, "Paired"))
			g_dbus_proxy_call(d, "Connect", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, toast_result, "Connect");
		else
			g_dbus_proxy_call(d, "Pair", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, paired, g_object_ref(d));
	} else if (!strcmp(verb, "connect")) {
		g_dbus_proxy_call(d, "Connect", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, toast_result, "Connect");
	} else if (!strcmp(verb, "disconnect")) {
		g_dbus_proxy_call(d, "Disconnect", NULL, G_DBUS_CALL_FLAGS_NONE, CALL_MS, NULL, toast_result, "Disconnect");
	} else if (!strcmp(verb, "forget")) {
		codec_key(mac, key, sizeof(key));
		state_del(key);
		g_dbus_proxy_call(a, "RemoveDevice", g_variant_new("(o)", g_dbus_proxy_get_object_path(d)), G_DBUS_CALL_FLAGS_NONE,
				  5000, NULL, toast_result, "Forget");
	} else {
		snprintf(err, errlen, "usage: bt list|scan [SECS]|pair|connect|disconnect|forget MAC|codec MAC NAME|absvol [LEVEL]|visible on|off");
		g_object_unref(d);
		g_object_unref(a);
		return -1;
	}
	g_object_unref(d);
	g_object_unref(a);
	return 0;
}
