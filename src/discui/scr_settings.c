#include "mpdc.h"
#include "ui.h"

#include <disc/conn.h>
#include <disc/kv.h>
#include <disc/paths.h>
#include <disc/release.h>
#include <disc/settings.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define ZONES disc_share_path("zones.tsv")
#define MAX_ROWS 96

struct page_def {
	const char *id, *title, *icon;
};

static const struct page_def pages[] = {
	{ "playback", "Playback", LV_SYMBOL_PLAY },     { "audio", "Audio", LV_SYMBOL_VOLUME_MAX },
	{ "display", "Display", LV_SYMBOL_IMAGE },      { "lock", "Lock screen", LV_SYMBOL_EYE_CLOSE },
	{ "buttons", "Buttons", LV_SYMBOL_KEYBOARD },   { "power", "Power", LV_SYMBOL_POWER },
	{ "battery", "Battery", LV_SYMBOL_BATTERY_3 },  { "library", "Library", LV_SYMBOL_DIRECTORY },
	{ "wifi", "Wi-Fi", LV_SYMBOL_WIFI },            { "bluetooth", "Bluetooth", LV_SYMBOL_BLUETOOTH },
	{ "time", "Time", LV_SYMBOL_BELL },             { "system", "System", LV_SYMBOL_SETTINGS },
	{ "about", "About", LV_SYMBOL_FILE },
};
#define N_PAGES (int)(sizeof(pages) / sizeof(pages[0]))

enum kind { R_SET, R_ACTION, R_INFO, R_PAGE, R_KV, R_HEADER };

enum action {
	A_SCAN, A_RESCAN, A_LIB_RESET, A_CLEAR_THUMBS, A_STORAGE, A_USBDAC, A_REBOOT, A_POWEROFF, A_RESET_UI, A_RESET_SETTINGS, A_ZONE,
	A_PROFILE,
	A_SLEEP, A_WIFI, A_BT, A_EQ, A_SETTIME, A_BTRX, A_AIRPLAY, A_RTP, A_SOURCE, A_LICENSE, A_BLOBS, A_OSS, A_UPDATE, A_OTA,
	A_CHANGELOG, A_NOTES
};

struct srow {
	enum kind kind;
	int def;
	int action;
	bool accent;
	char text[160], sub[160];
	const char *arg;
};

struct spage {
	lv_obj_t *scr, *list;
	char id[32];
	struct srow rows[MAX_ROWS];
	int n;
	lv_timer_t *timer;
	char bat[512];
	char bt_addr[24];
	int packages;
	int target;
};

const char *profile_label(const char *profile)
{
	static char buf[32];
	const struct set_def *d = set_lookup("power.battery");

	if (!d || !set_choice_label(d, set_choice_index(d, profile), buf, sizeof(buf)))
		snprintf(buf, sizeof(buf), "%s", profile);
	return buf;
}

static const char *page_title(const char *id)
{
	static char buf[64];

	for (int i = 0; i < N_PAGES; i++)
		if (!strcmp(pages[i].id, id))
			return pages[i].title;
	if (!strcmp(id, "update"))
		return "Update";
	if (!strcmp(id, "crossfade"))
		return "Crossfade";
	if (!strncmp(id, "power.", 6)) {
		snprintf(buf, sizeof(buf), "Profile: %s", profile_label(id + 6));
		return buf;
	}
	return id;
}

static int root_count(void *ctx)
{
	(void)ctx;
	return N_PAGES;
}

static void root_row(void *ctx, int idx, struct vrow *r)
{
	(void)ctx;
	r->icon = pages[idx].icon;
	snprintf(r->text, sizeof(r->text), "%s", pages[idx].title);
}

static void root_click(void *ctx, int idx)
{
	(void)ctx;
	nav_push(&scr_settings_page, (void *)pages[idx].id);
}

static const struct vlist_ops root_ops = { .count = root_count, .row = root_row, .click = root_click };

static lv_obj_t *root_create(void *arg)
{
	lv_obj_t *scr = ui_screen("Settings", NULL), *list;

	(void)arg;
	list = vlist_create(scr, &root_ops, NULL);
	lv_obj_set_size(list, SCR_W, SCR_H - CONTENT_Y);
	lv_obj_set_pos(list, 0, CONTENT_Y);
	vlist_reload(list);
	return scr;
}

const struct screen_ops scr_settings = { .name = "settings", .create = root_create };

static void wlan_mac(char *out, size_t len);

static const char *receiver_name(const char *v)
{
	static char name[32];
	char mac[32];

	if (v[0])
		return v;
	wlan_mac(mac, sizeof(mac));
	if (strlen(mac) == 17)
		snprintf(name, sizeof(name), "Snowsky Disc %.2s%.2s", mac + 12, mac + 15);
	else
		snprintf(name, sizeof(name), "Snowsky Disc");
	return name;
}

static const char *str_value(const struct set_def *d)
{
	const char *v = set_get(d->key);

	return strcmp(d->key, "net.airplay_name") && strcmp(d->key, "net.rtp_name") ? v : receiver_name(v);
}

static void value_text(const struct set_def *d, char *out, size_t len)
{
	const char *v = d->type == SET_STR ? str_value(d) : set_get(d->key);

	switch (d->type) {
	case SET_BOOL:
		snprintf(out, len, "%s", v[0] == '1' ? "On" : "Off");
		break;
	case SET_INT:
		if (!strcmp(v, "0") && !strcmp(d->key, "play.crossfade"))
			snprintf(out, len, "Off");
		else if (!strcmp(v, "0") && (strstr(d->label, "after") || strstr(d->label, "when") || strstr(d->label, "0 = off")))
			snprintf(out, len, "Never / off");
		else
			snprintf(out, len, "%s %s", v, d->unit ? d->unit : "");
		break;
	case SET_ENUM:
		if (!set_choice_label(d, set_choice_index(d, v), out, len))
			snprintf(out, len, "%s", v);
		break;
	case SET_STR:
		snprintf(out, len, "%s", strstr(d->key, "password") && v[0] ? "••••" : v[0] ? v : "(empty)");
		break;
	}
}

static struct srow *add(struct spage *p, enum kind k)
{
	struct srow *r = &p->rows[p->n < MAX_ROWS ? p->n++ : MAX_ROWS - 1];

	memset(r, 0, sizeof(*r));
	r->kind = k;
	r->def = -1;
	return r;
}

static void add_info(struct spage *p, const char *text)
{
	snprintf(add(p, R_INFO)->text, sizeof(p->rows[0].text), "%s", text);
}

static struct srow *add_action(struct spage *p, int action, const char *text, const char *arg)
{
	struct srow *r = add(p, R_ACTION);

	r->action = action;
	r->arg = arg;
	snprintf(r->text, sizeof(r->text), "%s", text);
	return r;
}

static void add_header(struct spage *p, const char *text)
{
	snprintf(add(p, R_HEADER)->text, sizeof(p->rows[0].text), "%s", text);
}

static void add_kv(struct spage *p, const char *label, const char *value)
{
	struct srow *r = add(p, R_KV);

	snprintf(r->text, sizeof(r->text), "%s", label);
	snprintf(r->sub, sizeof(r->sub), "%s", value);
}

static void crossfade_summary(char *out, size_t len)
{
	int s = set_get_int("play.crossfade");

	if (!s)
		snprintf(out, len, "Off");
	else
		snprintf(out, len, "%d s%s", s, set_get_bool("play.mixramp") ? " · MixRamp" : "");
}

static void add_page(struct spage *p, const char *page)
{
	struct srow *r = add(p, R_PAGE);

	r->arg = page;
	snprintf(r->text, sizeof(r->text), "%s", page_title(page));
	if (!strcmp(page, "crossfade"))
		crossfade_summary(r->sub, sizeof(r->sub));
}

static void add_settings(struct spage *p, const char *page)
{
	for (int i = 0; i < set_ndefs; i++)
		if (!strcmp(set_defs[i].page, page)) {
			struct srow *r = add(p, R_SET);
			r->def = i;
			if (!strcmp(set_defs[i].key, "play.replaygain"))
				add_page(p, "crossfade");
		}
}

static const char *const states[] = { "battery", "On battery", "charging", "Charging", "full", "Charged", "held",
				      "Held at limit", "hot", "Too hot, paused", "idle", "Not charging", NULL };
static const char *const inputs[] = { "none", "No input", "sdp", "USB port", "adapter", "Charger", "otg", "USB host power",
				      NULL };
static const char *const stages[] = { "none", "not charging", "pre", "pre-charge", "fast", "fast charge", "done",
				      "terminated", NULL };

static const char *word(const char *key, const char *const *map)
{
	for (int i = 0; map[i]; i += 2)
		if (!strcmp(map[i], key))
			return map[i + 1];
	return key;
}

static void battery_rows(struct spage *p)
{
	char line[96], st[32], vbus[16], stage[16], health[32], typec[48];
	const char *b = p->bat;
	int cap = kv_get_int(b, "cap", -1), ma = kv_get_int(b, "ma", 0);


	if (cap < 0) {
		add_info(p, "Battery status unavailable");
		return;
	}
	kv_get(b, "state", st, sizeof(st));
	kv_get(b, "vbus", vbus, sizeof(vbus));
	kv_get(b, "stage", stage, sizeof(stage));
	kv_get(b, "health", health, sizeof(health));
	kv_get(b, "typec", typec, sizeof(typec));
	snprintf(line, sizeof(line), "%d%%   %.2f V   %.1f °C", cap, kv_get_int(b, "mv", 0) / 1000.0, kv_get_int(b, "temp", 0) / 10.0);
	add_info(p, line);
	snprintf(line, sizeof(line), "%s   %+d mA", word(st, states), ma);
	add_info(p, line);
	snprintf(line, sizeof(line), "%s · %s · %ld mA max", word(vbus, inputs), word(stage, stages), kv_get_int(b, "ichg", 0));
	add_info(p, line);
	snprintf(line, sizeof(line), "Cycles %ld · health %s", kv_get_int(b, "cycles", -1), health[0] ? health : "?");
	add_info(p, line);
	if (typec[0]) {
		snprintf(line, sizeof(line), "Type-C: %s", typec);
		add_info(p, line);
	}
}

static void system_rows(struct spage *p)
{
	add_action(p, A_STORAGE, "USB storage…", NULL);
	add_action(p, A_USBDAC, "USB DAC…", NULL);
	add_action(p, A_BTRX, "Bluetooth receiver…", NULL);
	add_action(p, A_AIRPLAY, "AirPlay receiver…", NULL);
	add_action(p, A_RTP, "RTP receiver…", NULL);
	add_action(p, A_REBOOT, "Reboot", NULL);
	add_action(p, A_POWEROFF, "Power off", NULL);
	add_action(p, A_RESET_UI, "Forget folder positions…", NULL);
	add_action(p, A_RESET_SETTINGS, "Reset all settings…", NULL);
}

static void version_text(char *out, size_t len)
{
	char line[128] = "";
	const char *path = getenv("DISC_RELEASE") ? getenv("DISC_RELEASE") : "/etc/discfw-release";
	struct disc_build b;
	FILE *f;

	if (release_read(path, &b)) {
		release_label(&b, out, len);
		return;
	}
	if ((f = fopen(path, "r"))) {
		if (fgets(line, sizeof(line), f))
			line[strcspn(line, "\n")] = 0;
		fclose(f);
	}
	snprintf(out, len, "%s", line[0] ? line : "unknown");
}

static bool ota_on(void)
{
	return app.sys.ota.state[0] && strcmp(app.sys.ota.state, "off");
}

static bool battery_allows_install(void)
{
	return app.sys.powered || (app.bat.valid && app.bat.cap > 40);
}

static const char *ota_status(void)
{
	static char text[96];
	const char *st = app.sys.ota.state, *e = app.sys.ota.err;

	if (!strcmp(st, "current"))
		return "Up to date";
	if (!strcmp(st, "available"))
		return battery_allows_install() ? "" : "Charge above 40 % or connect USB";
	if (strcmp(st, "error"))
		return "";
	if (!strcmp(e, "nolink"))
		return "No Wi-Fi connection";
	if (!strcmp(e, "clock"))
		return "The clock isn't set yet; try again in a minute";
	if (!strcmp(e, "notyet"))
		return "Not available yet; try again later";
	if (!strcmp(e, "space")) {
		snprintf(text, sizeof(text), "Not enough free space: needs %d MB", app.sys.ota.need);
		return text;
	}
	if (!strcmp(e, "sha"))
		return "Download damaged; try again";
	if (!strcmp(e, "changed"))
		return "The release changed; check again";
	if (!strcmp(e, "image"))
		return "The download isn't a firmware image";
	if (!strcmp(e, "old"))
		return "Install this version with the flasher app";
	if (!strcmp(e, "trial"))
		return "Restart the player first";
	if (!strcmp(e, "busy"))
		return "Another update is running";
	if (!strcmp(e, "write"))
		return "Update failed: couldn't write it; use the flasher app";
	return "Can't reach GitHub";
}

static void size_text(char *out, size_t len, unsigned long long b)
{
	if (b < 1000ULL << 20)
		snprintf(out, len, "%llu MB", b >> 20);
	else if (b < 10ULL << 30)
		snprintf(out, len, "%.1f GB", b / 1073741824.0);
	else
		snprintf(out, len, "%llu GB", b >> 30);
}

static bool space_text(const char *path, char *out, size_t len)
{
	struct statvfs vs;
	char avail[24], total[24];

	if (statvfs(path, &vs) || !vs.f_blocks)
		return false;
	size_text(avail, sizeof(avail), (unsigned long long)vs.f_bavail * vs.f_frsize);
	size_text(total, sizeof(total), (unsigned long long)vs.f_blocks * vs.f_frsize);
	snprintf(out, len, "%s free of %s", avail, total);
	return true;
}

static unsigned long long mem_available(const struct sysinfo *si)
{
	FILE *f = fopen("/proc/meminfo", "r");
	char line[96];
	unsigned long long kb;

	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
			fclose(f);
			return kb << 10;
		}
	if (f)
		fclose(f);
	return (unsigned long long)(si->freeram + si->bufferram) * si->mem_unit;
}

static bool is_mount(const char *path)
{
	char parent[512];
	struct stat a, b;

	snprintf(parent, sizeof(parent), "%s/..", path);
	return !stat(path, &a) && !stat(parent, &b) && a.st_dev != b.st_dev;
}

static void wlan_ip(char *out, size_t len)
{
	struct ifaddrs *ifs, *i;

	snprintf(out, len, "Not connected");
	if (getifaddrs(&ifs))
		return;
	for (i = ifs; i; i = i->ifa_next)
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, "wlan0")) {
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, len);
			break;
		}
	freeifaddrs(ifs);
}

static void wlan_mac(char *out, size_t len)
{
	FILE *f = fopen("/sys/class/net/wlan0/address", "r");

	out[0] = 0;
	if (f) {
		if (fgets(out, len, f))
			out[strcspn(out, "\n")] = 0;
		fclose(f);
	}
	for (char *c = out; *c; c++)
		*c = toupper((unsigned char)*c);
	if (!out[0])
		snprintf(out, len, "—");
}

static void fetch_bt_addr(struct spage *p)
{
	char reply[4096], *nl;

	p->bt_addr[0] = 0;
	if (disc_request(DISCSYS_SOCK, "bt list\n", reply, sizeof(reply), 1000) < 0)
		return;
	if ((nl = strchr(reply, '\n')))
		*nl = 0;
	if (!strncmp(reply, "= adapter", 9) && kv_get_int(reply, "present", 0))
		kv_get(reply, "address", p->bt_addr, sizeof(p->bt_addr));
}

static void about_rows(struct spage *p)
{
	char line[160];
	struct sysinfo si = { 0 };
	struct utsname u;
	struct srow *r;
	unsigned long long unit;
	long d, h, m;

	sysinfo(&si);
	unit = si.mem_unit;
	d = si.uptime / 86400;
	h = si.uptime / 3600 % 24;
	m = si.uptime / 60 % 60;

	add_header(p, "discfw");
	version_text(line, sizeof(line));
	r = add_action(p, ota_on() ? A_UPDATE : A_CHANGELOG, "Version", NULL);
	if (ota_on() && !strcmp(app.sys.ota.state, "available")) {
		snprintf(r->sub, sizeof(r->sub), "Update available: %s", app.sys.ota.label);
		r->accent = true;
	} else {
		snprintf(r->sub, sizeof(r->sub), "%s", line);
	}
	r = add_action(p, A_SOURCE, "Source code", NULL);
	snprintf(r->sub, sizeof(r->sub), "%s", DISCFW_REPO);
	r = add_action(p, A_LICENSE, "License", NULL);
	snprintf(r->sub, sizeof(r->sub), "GNU GPL v3 or later");

	add_header(p, "Device");
	add_kv(p, "Model", "FiiO Snowsky Disc");
	snprintf(line, sizeof(line), "Ingenic X2000 · %llu MB RAM", si.totalram * unit >> 20);
	add_kv(p, "Processor", line);
	if (uname(&u) == 0) {
		snprintf(line, sizeof(line), "Linux %s %s", u.release, u.version);
		add_kv(p, "Kernel", line);
	}

	add_header(p, "Network");
	if (gethostname(line, sizeof(line)))
		snprintf(line, sizeof(line), "—");
	add_kv(p, "Hostname", line);
	wlan_ip(line, sizeof(line));
	add_kv(p, "IP address", line);
	wlan_mac(line, sizeof(line));
	add_kv(p, "Wi-Fi MAC", line);
	add_kv(p, "Bluetooth address", p->bt_addr[0] ? p->bt_addr : "Bluetooth off");

	add_header(p, "Status");
	if (d)
		snprintf(line, sizeof(line), "%ld d %ld h %02ld min", d, h, m);
	else if (h)
		snprintf(line, sizeof(line), "%ld h %02ld min", h, m);
	else
		snprintf(line, sizeof(line), "%ld min", m);
	add_kv(p, "Uptime", line);
	snprintf(line, sizeof(line), "%llu MB available of %llu MB", mem_available(&si) >> 20, si.totalram * unit >> 20);
	add_kv(p, "Memory", line);
	if (space_text(disc_data_path("."), line, sizeof(line)))
		add_kv(p, "Internal storage", line);
	if (!is_mount(disc_music_root()) || !space_text(disc_music_root(), line, sizeof(line)))
		snprintf(line, sizeof(line), "No card");
	add_kv(p, "SD card", line);

	add_header(p, "Legal");
	r = add_action(p, A_BLOBS, "Stock firmware parts", NULL);
	snprintf(r->sub, sizeof(r->sub), "FiiO · Ingenic · Broadcom");
	r = add_action(p, A_OSS, "Open-source software", NULL);
	if (p->packages > 0)
		snprintf(r->sub, sizeof(r->sub), "%d packages", p->packages);
	add_info(p, "Not affiliated with FiiO");
}

static void update_rows(struct spage *p)
{
	const char *st = app.sys.ota.state, *status = ota_status();
	char line[160];
	struct srow *r;

	version_text(line, sizeof(line));
	add_kv(p, "Installed", line);
	add_action(p, A_CHANGELOG, "Changelog", NULL);
	add_settings(p, "update");
	if (!strcmp(st, "checking")) {
		add_info(p, "Checking…");
	} else if (!strcmp(st, "available")) {
		snprintf(line, sizeof(line), "Install %s", app.sys.ota.label);
		r = add_action(p, A_OTA, line, NULL);
		size_text(r->sub, sizeof(r->sub), (unsigned long long)app.sys.ota.size);
	} else if (!strcmp(st, "downloading")) {
		snprintf(line, sizeof(line), "Downloading… %d %%", app.sys.ota.pct);
		add_action(p, A_OTA, line, NULL);
	} else if (!strcmp(st, "verifying")) {
		add_info(p, "Checking the download…");
	} else if (!strcmp(st, "ready") || !strcmp(st, "installing")) {
		add_info(p, "Restarting to install…");
	} else {
		add_action(p, A_OTA, "Check for updates", NULL);
	}
	if (app.sys.ota.notes && strcmp(st, "ready"))
		add_action(p, A_NOTES, "What's new", NULL);
	if (status[0])
		add_info(p, status);
}

static void library_rows(struct spage *p)
{
	unsigned songs, albums, artists;
	unsigned long upd, play;
	char line[128];

	if (mpdc_stats(&songs, &albums, &artists, &upd, &play)) {
		snprintf(line, sizeof(line), "%u songs · %u albums · %u artists", songs, albums, artists);
		add_info(p, line);
		if (app.mpd.updating)
			scan_status(line, sizeof(line));
		else
			snprintf(line, sizeof(line), "%s", upd ? "Library up to date" : "Never scanned");
		add_info(p, line);
	} else {
		add_info(p, "Music service not running");
	}
	add_action(p, A_SCAN, "Scan for changes", NULL);
	add_action(p, A_RESCAN, "Rescan all files", NULL);
	add_action(p, A_LIB_RESET, "Reset library database…", NULL);
	{
		struct srow *r = add_action(p, A_CLEAR_THUMBS, "Clear cover cache", NULL);

		thumbs_cache_info(r->sub, sizeof(r->sub));
	}
}

static void build(struct spage *p)
{
	static const char *const profiles[] = { "saver", "balanced", "performance", "custom" };
	static const char *const profile_titles[] = { "Edit profile: Saver", "Edit profile: Balanced", "Edit profile: Performance",
						      "Edit profile: Custom" };

	p->n = 0;
	if (!strcmp(p->id, "update")) {
		update_rows(p);
		return;
	}
	if (!strcmp(p->id, "battery"))
		battery_rows(p);
	else if (!strcmp(p->id, "system"))
		system_rows(p);
	else if (!strcmp(p->id, "about"))
		about_rows(p);
	else if (!strcmp(p->id, "library"))
		library_rows(p);
	if (!strcmp(p->id, "wifi"))
		add_action(p, A_WIFI, "Networks", NULL);
	if (!strcmp(p->id, "bluetooth"))
		add_action(p, A_BT, "Devices", NULL);
	if (!strcmp(p->id, "time"))
		add_action(p, A_SETTIME, "Set date and time…", NULL);
	if (!strcmp(p->id, "playback"))
		add_action(p, A_SLEEP, app.sys.sleep_left ? "Sleep timer (running)" : "Sleep timer", NULL);
	if (!strcmp(p->id, "audio")) {
		add_action(p, A_EQ, "Equalizer", NULL);
		eq_active_summary(p->rows[p->n - 1].sub, sizeof(p->rows[0].sub));
	}
	add_settings(p, p->id);
	if (!strcmp(p->id, "power")) {
		char line[64];
		snprintf(line, sizeof(line), "Active now: %s (%s)", app.sys.profile[0] ? profile_label(app.sys.profile) : "?",
			 app.sys.powered ? "charger" : "battery");
		add_info(p, line);
		for (int i = 0; i < 4; i++)
			add_action(p, A_PROFILE, profile_titles[i], profiles[i]);
	}
}

static int count(void *ctx)
{
	return ((struct spage *)ctx)->n;
}

static void row(void *ctx, int idx, struct vrow *r)
{
	struct spage *p = ctx;
	struct srow *s = &p->rows[idx];

	switch (s->kind) {
	case R_SET:
		snprintf(r->text, sizeof(r->text), "%s", set_defs[s->def].label);
		if (!strcmp(set_defs[s->def].key, "time.zone"))
			snprintf(r->sub, sizeof(r->sub), "%s", set_get("time.zone"));
		else
			value_text(&set_defs[s->def], r->sub, sizeof(r->sub));
		if (!strcmp(set_defs[s->def].key, "ui.accent")) {
			r->swatch = true;
			r->swatch_color = app.accent;
		}
		r->disabled = !set_needs_met(&set_defs[s->def]);
		break;
	case R_INFO:
		snprintf(r->text, sizeof(r->text), "%s", s->text);
		r->dim = true;
		break;
	case R_KV:
		snprintf(r->text, sizeof(r->text), "%s", s->text);
		snprintf(r->sub, sizeof(r->sub), "%s", s->sub);
		break;
	case R_HEADER:
		snprintf(r->text, sizeof(r->text), "%s", s->text);
		r->header = true;
		break;
	case R_ACTION:
	case R_PAGE:
		snprintf(r->text, sizeof(r->text), "%s", s->text);
		snprintf(r->sub, sizeof(r->sub), "%s", s->sub);
		r->icon = LV_SYMBOL_RIGHT;
		r->active = s->accent;
		break;
	}
}

static void enum_picked(int idx, void *ctx)
{
	const struct set_def *d = ctx;
	char v[64];

	if (set_choice(d, idx, v, sizeof(v)))
		sysc_set(d->key, v);
}

static void int_set(int v, void *ctx)
{
	sysc_set_int(((const struct set_def *)ctx)->key, v);
}

static void str_set(const char *text, void *ctx)
{
	sysc_set(((const struct set_def *)ctx)->key, text);
}

static char **zones;
static int n_zones;

static void load_zones(void)
{
	char line[256];
	FILE *f;

	if (zones)
		return;
	f = fopen(ZONES, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *tab = strchr(line, '\t');
		if (!tab)
			continue;
		*tab = 0;
		zones = realloc(zones, (n_zones + 1) * sizeof(char *));
		zones[n_zones++] = strdup(line);
	}
	if (f)
		fclose(f);
	if (!zones) {
		zones = malloc(sizeof(char *));
		zones[n_zones++] = strdup("UTC");
	}
}

static void zone_picked(int idx, void *ctx)
{
	(void)ctx;
	sysc_set("time.zone", zones[idx]);
}

static void edit_setting(const struct set_def *d)
{
	char **labels;
	lv_color_t *swatches = NULL;
	int n, cur;

	if (!strcmp(d->key, "time.zone")) {
		load_zones();
		cur = 0;
		for (int i = 0; i < n_zones; i++)
			if (!strcmp(zones[i], set_get("time.zone")))
				cur = i;
		ui_pick("Timezone", (const char *const *)zones, n_zones, cur, zone_picked, NULL);
		return;
	}
	switch (d->type) {
	case SET_BOOL:
		sysc_set(d->key, set_get_bool(d->key) ? "0" : "1");
		break;
	case SET_INT:
		ui_number_input(d->label, set_get_int(d->key), d->min, d->max, d->step, d->unit, int_set, (void *)d);
		break;
	case SET_ENUM:
		n = set_choice_count(d);
		labels = calloc(n, sizeof(char *));
		for (int i = 0; i < n; i++) {
			labels[i] = malloc(96);
			set_choice_label(d, i, labels[i], 96);
		}
		if (!strcmp(d->key, "ui.accent")) {
			swatches = calloc(n, sizeof(*swatches));
			for (int i = 0; i < n; i++)
				swatches[i] = accent_color(i);
		}
		ui_pick_swatches(d->label, (const char *const *)labels, swatches, n, set_get_enum(d->key), enum_picked, (void *)d);
		for (int i = 0; i < n; i++)
			free(labels[i]);
		free(labels);
		free(swatches);
		break;
	case SET_STR:
		ui_text_input(d->label, str_value(d), strstr(d->key, "password"), str_set, (void *)d);
		break;
	}
}

static void lib_reset(void *ctx)
{
	(void)ctx;
	sysc_send("library reset");
}

static void thumbs_cleared(void *ctx)
{
	(void)ctx;
	thumbs_clear();
	ui_toast("Cover cache cleared");
}

static void reset_ui(void *ctx)
{
	(void)ctx;
	state_reset();
	ui_toast("Folder positions forgotten");
}

static void reset_settings(void *ctx)
{
	(void)ctx;
	for (int i = 0; i < set_ndefs; i++)
		if (!set_is_default(set_defs[i].key))
			sysc_set(set_defs[i].key, set_defs[i].def);
}

static void do_power(void *ctx)
{
	sysc_send("%s", (const char *)ctx);
}

static void mode_picked(int idx, void *ctx)
{
	sysc_send("mode %s %s", (const char *)ctx, idx ? "always" : "once");
}

static void time_picked(time_t t, void *ctx)
{
	(void)ctx;
	sysc_send("time set %ld", (long)t);
}

static void set_time(void)
{
	time_t t = time(NULL);
	long build;
	struct tm tm;
	FILE *f;

	localtime_r(&t, &tm);
	if (tm.tm_year < 125 && (f = fopen("/etc/discfw-build", "r"))) {
		if (fscanf(f, "%ld", &build) == 1)
			t = build;
		fclose(f);
	}
	ui_datetime_input("Date and time", t, time_picked, NULL);
}

static bool ota_asked;

static void ota_install(void *ctx)
{
	(void)ctx;
	sysc_send("ota install");
}

static void ota_cancel(void *ctx)
{
	(void)ctx;
	sysc_send("ota cancel");
}

static void ota_picked(int idx, void *ctx)
{
	if (idx == 1)
		ota_install(ctx);
	else if (idx == 2)
		nav_push(&scr_changelog, "update");
}

static void ota_confirm(void)
{
	char text[160];

	if (!battery_allows_install()) {
		ui_toast("Charge above 40 % or connect USB");
		return;
	}
	snprintf(text, sizeof(text), "Install %s? The player restarts.", app.sys.ota.label);
	ui_confirm_more(text, "Install", app.sys.ota.notes ? "What's new" : NULL, ota_picked, NULL);
}

static void ota_tap(void)
{
	const char *st = app.sys.ota.state;

	if (!strcmp(st, "available")) {
		ota_confirm();
	} else if (!strcmp(st, "downloading")) {
		ui_confirm("Stop the download?", "Stop", ota_cancel, NULL);
	} else {
		ota_asked = true;
		sysc_send("ota check");
	}
}

static void ota_follow(struct spage *p)
{
	const char *st = app.sys.ota.state;

	if (!ota_asked || strcmp(p->id, "update") || !strcmp(st, "checking") || !strcmp(st, "idle"))
		return;
	ota_asked = false;
	if (!strcmp(st, "available") && lv_screen_active() == p->scr && !ui_modal_active())
		ota_confirm();
}

static const int sleep_mins[] = { 0, 15, 30, 45, 60, 90, 120 };

static const char gpl_notice[] =
	"discfw is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as "
	"published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.\n\n"
	"It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of "
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.\n\n"
	"Full text: gnu.org/licenses/gpl-3.0\nSource: " DISCFW_REPO "\n\n"
	"Stock parts and bundled open-source software keep their own licenses (About → Legal).";

static void sleep_picked(int idx, void *ctx)
{
	(void)ctx;
	sysc_send("sleep %d", sleep_mins[idx]);
}

static void click(void *ctx, int idx)
{
	static const char *const sleep_labels[] = { "Off", "15 min", "30 min", "45 min", "1 hour", "1.5 hours", "2 hours" };
	struct spage *p = ctx;
	struct srow *s = &p->rows[idx];
	char page[48];

	if (s->kind == R_SET) {
		if (set_needs_met(&set_defs[s->def]))
			edit_setting(&set_defs[s->def]);
		return;
	}
	if (s->kind == R_PAGE) {
		nav_push(&scr_settings_page, (void *)s->arg);
		return;
	}
	if (s->kind != R_ACTION)
		return;
	switch (s->action) {
	case A_SCAN:
		sysc_send("library scan");
		ui_toast("Scanning in background");
		break;
	case A_RESCAN:
		sysc_send("library rescan");
		ui_toast("Rescanning all files in background");
		break;
	case A_LIB_RESET:
		ui_confirm("Delete the library database and scan again?", "Reset", lib_reset, NULL);
		break;
	case A_CLEAR_THUMBS:
		ui_confirm("Delete all cached album covers? They rebuild as you browse.", "Delete", thumbs_cleared, NULL);
		break;
	case A_STORAGE:
		ui_choice("Restart as USB storage? The player can't play until you leave.", "Once", "Always", mode_picked, "storage");
		break;
	case A_USBDAC:
		ui_choice("Restart as USB DAC? The USB shell is off in this mode.", "Once", "Always", mode_picked, "usbdac");
		break;
	case A_BTRX:
		ui_choice("Restart as a Bluetooth receiver? A phone plays through this player.", "Once", "Always", mode_picked, "btrx");
		break;
	case A_AIRPLAY:
		ui_choice("Restart as an AirPlay receiver? A Mac or iPhone on this Wi-Fi plays through this player.", "Once", "Always", mode_picked,
			  "airplay");
		break;
	case A_RTP:
		ui_choice("Restart as an RTP receiver? A Linux PC with PipeWire on this Wi-Fi plays through this player.", "Once", "Always",
			  mode_picked, "rtp");
		break;
	case A_REBOOT:
		ui_confirm("Reboot now?", "Reboot", do_power, "reboot");
		break;
	case A_POWEROFF:
		ui_confirm("Power off now?", "Power off", do_power, "poweroff");
		break;
	case A_RESET_UI:
		ui_confirm("Forget remembered folder positions and playlist order?", "Forget", reset_ui, NULL);
		break;
	case A_RESET_SETTINGS:
		ui_confirm("Reset every setting to its default?", "Reset", reset_settings, NULL);
		break;
	case A_PROFILE:
		snprintf(page, sizeof(page), "power.%s", s->arg);
		nav_push(&scr_settings_page, page);
		break;
	case A_SLEEP:
		ui_pick("Sleep timer", sleep_labels, 7, -1, sleep_picked, NULL);
		break;
	case A_WIFI:
		nav_push(&scr_wifi, NULL);
		break;
	case A_BT:
		nav_push(&scr_bt, NULL);
		break;
	case A_EQ:
		nav_push(&scr_eq, NULL);
		break;
	case A_SETTIME:
		set_time();
		break;
	case A_SOURCE:
		about_qr();
		break;
	case A_LICENSE:
		ui_info("License", gpl_notice);
		break;
	case A_BLOBS:
		nav_push(&scr_credits, "blobs");
		break;
	case A_OSS:
		nav_push(&scr_credits, "packages");
		break;
	case A_UPDATE:
		nav_push(&scr_settings_page, "update");
		break;
	case A_OTA:
		ota_tap();
		break;
	case A_CHANGELOG:
		nav_push(&scr_changelog, NULL);
		break;
	case A_NOTES:
		nav_push(&scr_changelog, "update");
		break;
	}
}

static const struct vlist_ops page_ops = { .count = count, .row = row, .click = click };

static void fetch_battery(struct spage *p)
{
	if (discd_request("battery\n", p->bat, sizeof(p->bat), 1000) < 0)
		p->bat[0] = 0;
}

static void refresh(struct spage *p)
{
	if (!strcmp(p->id, "battery"))
		fetch_battery(p);
	build(p);
	vlist_reload(p->list);
}

static void timer_cb(lv_timer_t *t)
{
	struct spage *p = lv_timer_get_user_data(t);

	if (app.sys.screen_on && lv_screen_active() == p->scr && (strcmp(p->id, "library") || app.mpd.updating))
		refresh(p);
}

static void on_event(uint32_t evs, void *ctx)
{
	(void)evs;
	refresh(ctx);
	ota_follow(ctx);
}

static void on_delete(lv_event_t *e)
{
	struct spage *p = lv_event_get_user_data(e);

	if (p->timer)
		lv_timer_delete(p->timer);
	free(p);
}

static lv_obj_t *page_create(void *arg)
{
	struct spage *p = calloc(1, sizeof(*p));

	snprintf(p->id, sizeof(p->id), "%s", (const char *)arg);
	p->scr = ui_screen(page_title(p->id), NULL);
	lv_obj_set_user_data(p->scr, p);
	p->list = vlist_create(p->scr, &page_ops, p);
	lv_obj_set_size(p->list, SCR_W, SCR_H - CONTENT_Y);
	lv_obj_set_pos(p->list, 0, CONTENT_Y);
	if (!strcmp(p->id, "about")) {
		fetch_bt_addr(p);
		p->packages = about_entries("packages");
	}
	if (!strcmp(p->id, "battery") || !strcmp(p->id, "about"))
		p->timer = lv_timer_create(timer_cb, 3000, p);
	else if (!strcmp(p->id, "library"))
		p->timer = lv_timer_create(timer_cb, 2000, p);
	refresh(p);
	app_listen(p->scr,
		   EV_SETTINGS | EV_SYS | (!strcmp(p->id, "library") ? EV_UPDATE | EV_DB : 0) | (!strcmp(p->id, "audio") ? EV_EQ : 0) |
			   (!strcmp(p->id, "update") ? EV_BAT : 0),
		   on_event, p);
	lv_obj_add_event_cb(p->scr, on_delete, LV_EVENT_DELETE, p);
	return p->scr;
}

void settings_open_page(const char *page)
{
	nav_push(&scr_settings_page, (void *)page);
}

const char *settings_page_id(void)
{
	struct spage *p;

	if (nav_top() != &scr_settings_page || !(p = lv_obj_get_user_data(lv_screen_active())))
		return NULL;
	return p->id;
}

static const char *page_describe(lv_obj_t *scr, int *level)
{
	(void)level;
	return ((struct spage *)lv_obj_get_user_data(scr))->id;
}

const struct screen_ops scr_settings_page = { .name = "settings_page", .create = page_create, .describe = page_describe };
