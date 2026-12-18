#include "app.h"
#include "ui.h"

#include <disc/conn.h>
#include <disc/kv.h>
#include <disc/lyrics.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_CLIENTS 4
#define STEP_MS 16
#define OUT_MAX (4 << 20)
#define IDLE_POLLS 3
#define IDLE_MS 5000
#define MAX_QUEUED 64
#define TEXT_MAX 512

struct client {
	struct lconn c;
	bool used;
	int64_t idle_until;
	int idle_streak;
	char *queued[MAX_QUEUED];
	int n_queued;
};

static struct client clients[MAX_CLIENTS];
static int gestures;
static lv_timer_t *idle_timer;

struct gesture {
	int x0, y0, x1, y1, steps, i;
	int cx, cy, r, a0, a1, hold;
	bool arc;
};

static void gesture_step(lv_timer_t *t)
{
	struct gesture *g = lv_timer_get_user_data(t);

	if (g->hold > 0) {
		g->hold--;
		input_inject(g->x0, g->y0, true);
		return;
	}
	if (g->i <= g->steps) {
		int x = g->x0 + (g->x1 - g->x0) * g->i / (g->steps ? g->steps : 1);
		int y = g->y0 + (g->y1 - g->y0) * g->i / (g->steps ? g->steps : 1);
		if (g->arc) {
			float a = (g->a0 + (float)(g->a1 - g->a0) * g->i / (g->steps ? g->steps : 1)) * 3.14159265f / 180;
			x = g->cx + (int)(g->r * cosf(a));
			y = g->cy + (int)(g->r * sinf(a));
			g->x1 = x;
			g->y1 = y;
		}
		input_inject(x, y, true);
		g->i++;
		return;
	}
	input_inject(g->x1, g->y1, false);
	lv_timer_delete(t);
	free(g);
	gestures--;
}

static void run_gesture(const struct gesture *src)
{
	struct gesture *g = malloc(sizeof(*g));

	*g = *src;
	lv_timer_create(gesture_step, STEP_MS, g);
	gestures++;
	sysc_send("screen activity");
}

static void start_gesture(int x0, int y0, int x1, int y1, int ms)
{
	run_gesture(&(struct gesture){ .x0 = x0, .y0 = y0, .x1 = x1, .y1 = y1, .steps = ms / STEP_MS });
}

static lv_obj_tree_walk_res_t scrolling_cb(lv_obj_t *o, void *ud)
{
	if (!lv_obj_is_scrolling(o))
		return LV_OBJ_TREE_WALK_NEXT;
	*(bool *)ud = true;
	return LV_OBJ_TREE_WALK_END;
}

static bool ui_idle(void)
{
	lv_indev_t *in = lv_indev_get_next(NULL);
	bool scrolling = false;

	if (gestures || input_busy())
		return false;
	if (in && (lv_indev_get_state(in) != LV_INDEV_STATE_RELEASED || lv_indev_get_scroll_obj(in)))
		return false;
	lv_obj_tree_walk(lv_screen_active(), scrolling_cb, &scrolling);
	if (!scrolling)
		lv_obj_tree_walk(lv_layer_top(), scrolling_cb, &scrolling);
	return !scrolling;
}

static void client_sync(struct client *cl)
{
	if (cl->used && !cl->c.dead)
		loop_events(cl->c.fd, POLLIN | (lc_pending(&cl->c) ? POLLOUT : 0));
}

static void handle(struct client *cl, char *line);

static void drain(struct client *cl)
{
	while (cl->used && cl->n_queued && !cl->idle_until) {
		char *l = cl->queued[0];
		memmove(cl->queued, cl->queued + 1, --cl->n_queued * sizeof(char *));
		handle(cl, l);
		free(l);
	}
	client_sync(cl);
}

static void idle_tick(lv_timer_t *t)
{
	bool idle = ui_idle();
	int waiting = 0;

	for (int i = 0; i < MAX_CLIENTS; i++) {
		struct client *cl = &clients[i];
		const char *reply = NULL;
		if (!cl->used || !cl->idle_until)
			continue;
		if (!disp_active())
			reply = "err screen off\n";
		else if (idle && ++cl->idle_streak >= IDLE_POLLS)
			reply = "ok\n";
		else if (!idle)
			cl->idle_streak = 0;
		if (!reply && mono_ms() > cl->idle_until)
			reply = "err timeout\n";
		if (!reply) {
			waiting++;
			continue;
		}
		cl->idle_until = 0;
		lc_puts(&cl->c, reply);
		drain(cl);
		if (cl->idle_until)
			waiting++;
	}
	if (!waiting) {
		lv_timer_delete(t);
		idle_timer = NULL;
	}
}

static void wait_idle(struct client *cl, int ms)
{
	cl->idle_until = mono_ms() + (ms > 0 ? ms : IDLE_MS);
	cl->idle_streak = 0;
	if (!idle_timer)
		idle_timer = lv_timer_create(idle_tick, STEP_MS, NULL);
}

static void reply_state(struct lconn *c)
{
	struct kvbuf b;
	char nav[256];
	const char *modalk, *modalt, *page = settings_page_id();
	lv_obj_t *vl = vlist_top();
	int level;
	const char *view = nav_view(&level);

	ui_modal_top(&modalk, &modalt);
	kv_init(&b);
	kv_raw(&b, "ok");
	kv_str(&b, "nav", nav_describe(nav, sizeof(nav)));
	kv_int(&b, "modal", ui_modal_active());
	kv_int(&b, "shade", shade_is_open());
	kv_int(&b, "locked", app.sys.locked);
	kv_int(&b, "screen", app.sys.screen_on);
	kv_int(&b, "mpd", app.mpd.connected);
	kv_int(&b, "state", app.mpd.state);
	kv_int(&b, "pos", app.mpd.song_pos);
	kv_int(&b, "qlen", app.mpd.queue_len);
	kv_str(&b, "uri", app.mpd.cur.uri);
	kv_str(&b, "title", app.mpd.cur.title);
	kv_int(&b, "elapsed", mpd_elapsed_now());
	kv_int(&b, "vol", app.sys.volume);
	kv_int(&b, "out", app.sys.out);
	kv_int(&b, "jack", app.sys.jack);
	kv_int(&b, "cover", cover_current() != NULL);
	{
		int y, s = lock_cover_px(&y);

		kv_int(&b, "lockcov", s);
		kv_int(&b, "lockcovy", y);
	}
	{
		const struct lyr_found *l = lyrics_current();
		kv_int(&b, "lyrics", l ? l->l.n : lyrics_pending() ? -2 : -1);
		kv_int(&b, "synced", l && l->l.synced);
		kv_str(&b, "lyrsrc", l ? l->src : "");
		kv_str(&b, "lyrcs", l ? l->cs : "");
		kv_int(&b, "cvpage", coverview_page());
		kv_int(&b, "lyrline", coverview_line());
		kv_int(&b, "lyrms", lyrics_lookup_ms());
	}
	kv_str(&b, "page", page ? page : "");
	kv_str(&b, "view", view);
	kv_int(&b, "depth", level);
	kv_str(&b, "modalk", modalk);
	kv_str(&b, "modalt", modalt);
	kv_str(&b, "toast", ui_toast_text());
	kv_int(&b, "toastn", ui_toast_count());
	kv_int(&b, "list", vl ? vlist_count(vl) : -1);
	kv_int(&b, "first", vl ? vlist_first(vl) : -1);
	kv_int(&b, "safe", app.safe_mode);
	kv_int(&b, "shutdown", app.sys.shutting_down);
	kv_int(&b, "busy", !ui_idle());
	kv_int(&b, "plimp", plimport_busy());
	{
		int x, y;

		kv_int(&b, "cursor", hid_cursor(&x, &y));
		kv_int(&b, "curx", x);
		kv_int(&b, "cury", y);
	}
	kv_end(&b);
	lc_puts(c, b.s);
	kv_free(&b);
}

static const char *kind(lv_obj_t *o, bool verbose)
{
	static const struct {
		const lv_obj_class_t *c;
		const char *name;
		bool verbose;
	} kinds[] = {
		{ &lv_label_class, "label", false },	   { &lv_button_class, "button", false },
		{ &lv_image_class, "image", false },	   { &lv_arc_class, "arc", false },
		{ &lv_slider_class, "slider", false },	   { &lv_textarea_class, "textarea", true },
		{ &lv_keyboard_class, "keyboard", true }, { &lv_buttonmatrix_class, "buttonmatrix", true },
		{ &lv_tileview_class, "tileview", true },  { &lv_tileview_tile_class, "tile", true },
		{ &lv_qrcode_class, "qrcode", true },	   { &lv_chart_class, "chart", true },
	};

	for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
		if ((verbose || !kinds[i].verbose) && lv_obj_check_type(o, kinds[i].c))
			return kinds[i].name;
	return "obj";
}

static void escape(const char *in, char *out, size_t len)
{
	size_t o = 0;

	for (; *in && o + 3 < len; in++) {
		if (*in == '\n' || *in == '\t' || *in == '\\') {
			out[o++] = '\\';
			out[o++] = *in == '\n' ? 'n' : *in == '\t' ? 't' : '\\';
		} else {
			out[o++] = *in;
		}
	}
	out[o] = 0;
}

static void dump(struct lconn *c, lv_obj_t *o, int depth, bool verbose)
{
	lv_area_t a;
	char line[700], text[TEXT_MAX], extra[64] = "";
	bool is_label = lv_obj_check_type(o, &lv_label_class);
	int row;

	lv_obj_get_coords(o, &a);
	if (is_label && verbose)
		escape(lv_label_get_text(o), text, sizeof(text));
	else
		snprintf(text, sizeof(text), "%s", is_label ? lv_label_get_text(o) : "");
	if (verbose)
		snprintf(extra, sizeof(extra), "%s%s", lv_obj_is_visible(o) ? "" : " invisible",
			 lv_obj_is_clickable(o) ? " click" : "");
	if (verbose && (row = vlist_row_of(o)) >= 0)
		snprintf(extra + strlen(extra), sizeof(extra) - strlen(extra), " row=%d", row);
	snprintf(line, sizeof(line), "= %*s%s %d,%d %dx%d%s%s%s%s\n", depth * 2, "", kind(o, verbose), (int)a.x1, (int)a.y1,
		 (int)lv_area_get_width(&a), (int)lv_area_get_height(&a), lv_obj_is_hidden(o) ? " hidden" : "", extra,
		 is_label ? " text=" : "", text);
	lc_puts(c, line);
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		dump(c, lv_obj_get_child(o, i), depth + 1, verbose);
}

static void norm(const char *in, char *out, size_t len)
{
	const unsigned char *p = (const unsigned char *)in;
	size_t o = 0;
	bool space = false;

	while (*p && o + 4 < len) {
		if (p[0] == 0xEF && p[1] >= 0x80 && p[1] <= 0xA3 && p[2]) {
			p += 3;
			continue;
		}
		if (*p == ' ' || *p == '\n' || *p == '\t') {
			space = o > 0;
			p++;
			continue;
		}
		if (space)
			out[o++] = ' ';
		space = false;
		out[o++] = *p++;
	}
	out[o] = 0;
}

enum match { NO_MATCH, PREFIX, EXACT };

static enum match match(const char *text, const char *query)
{
	char t[TEXT_MAX];
	size_t n, q = strlen(query);

	norm(text, t, sizeof(t));
	if (!strcmp(t, query))
		return EXACT;
	if (q && !strncmp(t, query, q))
		return PREFIX;
	n = strlen(t);
	if (n > 3 && !strcmp(t + n - 3, "...") && !strncmp(t, query, n - 3))
		return PREFIX;
	return NO_MATCH;
}

static bool is_target(lv_obj_t *o)
{
	static const lv_obj_class_t *const widgets[] = { &lv_button_class, &lv_slider_class, &lv_arc_class, &lv_textarea_class,
							 &lv_buttonmatrix_class, &lv_keyboard_class, &lv_switch_class, &lv_checkbox_class,
							 &lv_roller_class };

	if (!lv_obj_get_parent(o) || o == lv_layer_top() || ui_is_modal_root(o) || vlist_is_part(o) || vgrid_is_part(o) ||
	    cflow_is_part(o))
		return false;
	if (vlist_row_of(o) >= 0 || vgrid_cell_of(o) >= 0 || cflow_cell_of(o) >= 0)
		return true;
	if (!lv_obj_is_clickable(o))
		return false;
	for (size_t i = 0; i < sizeof(widgets) / sizeof(widgets[0]); i++)
		if (lv_obj_check_type(o, widgets[i]))
			return true;
	return lv_obj_get_event_count(o) > 0;
}

static lv_obj_t *target_of(lv_obj_t *o)
{
	for (; o; o = lv_obj_get_parent(o))
		if (is_target(o))
			return o;
	return NULL;
}

static lv_obj_t *hit(int x, int y)
{
	lv_point_t p = { x, y };
	lv_obj_t *o = lv_indev_search_obj(lv_layer_top(), &p);

	return o ? o : lv_indev_search_obj(lv_screen_active(), &p);
}

static bool contains(const lv_obj_t *outer, const lv_obj_t *o)
{
	for (; o; o = lv_obj_get_parent(o))
		if (o == outer)
			return true;
	return false;
}

static bool reachable(lv_obj_t *t, lv_area_t *a)
{
	lv_obj_get_coords(t, a);
	if (!lv_obj_is_visible(t) || !lv_obj_area_is_visible(t, a))
		return false;
	return contains(t, hit((a->x1 + a->x2) / 2, (a->y1 + a->y2) / 2));
}

static bool text_of(lv_obj_t *o, char *out, size_t len)
{
	if (lv_obj_check_type(o, &lv_label_class) && lv_obj_is_visible(o)) {
		norm(lv_label_get_text(o), out, len);
		if (out[0])
			return true;
	}
	for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
		if (text_of(lv_obj_get_child(o, i), out, len))
			return true;
	out[0] = 0;
	return false;
}

struct found {
	lv_obj_t *obj;
	lv_area_t a;
	int row;
	enum match m;
};

struct search {
	const char *query;
	enum match want;
	int nth;
	struct found f;
};

static bool take(struct search *s, enum match m)
{
	return m == s->want && s->nth-- == 0;
}

static lv_obj_tree_walk_res_t label_cb(lv_obj_t *o, void *ud)
{
	struct search *s = ud;
	lv_obj_t *t;
	lv_area_t a;

	if (lv_obj_is_hidden(o))
		return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
	if (!lv_obj_check_type(o, &lv_label_class) || !lv_obj_is_visible(o))
		return LV_OBJ_TREE_WALK_NEXT;
	if (!(t = target_of(o)) || vlist_row_of(t) >= 0 || !reachable(t, &a))
		return LV_OBJ_TREE_WALK_NEXT;
	if (!take(s, match(lv_label_get_text(o), s->query)))
		return LV_OBJ_TREE_WALK_NEXT;
	s->f = (struct found){ t, a, -1, s->want };
	return LV_OBJ_TREE_WALK_END;
}

static bool search_rows(struct search *s)
{
	lv_obj_t *vl = vlist_top(), *o;
	struct vrow r;

	if (!vl)
		return false;
	for (int i = 0; i < vlist_count(vl); i++) {
		vlist_get_row(vl, i, &r);
		if (!take(s, match(r.text, s->query)))
			continue;
		vlist_scroll_to(vl, i, true);
		if (!(o = vlist_row_obj(vl, i)) || !reachable(o, &s->f.a))
			return false;
		s->f.obj = o;
		s->f.row = i;
		s->f.m = s->want;
		return true;
	}
	return false;
}

static bool search(const char *query, int nth, struct found *f)
{
	char q[TEXT_MAX];
	struct search s = { q, EXACT, nth, { 0 } };

	norm(query, q, sizeof(q));
	for (; s.want >= PREFIX && !s.f.obj; s.want--, s.nth = nth) {
		if (search_rows(&s))
			break;
		lv_obj_tree_walk(lv_layer_top(), label_cb, &s);
		if (!s.f.obj && !ui_modal_active())
			lv_obj_tree_walk(lv_screen_active(), label_cb, &s);
	}
	*f = s.f;
	return f->obj != NULL;
}

static void reply_found(struct lconn *c, const struct found *f)
{
	lc_printf(c, "ok x=%d y=%d w=%d h=%d row=%d exact=%d\n", (int)(f->a.x1 + f->a.x2) / 2, (int)(f->a.y1 + f->a.y2) / 2,
		  (int)lv_area_get_width(&f->a), (int)lv_area_get_height(&f->a), f->row, f->m == EXACT);
}

static lv_obj_tree_walk_res_t targets_cb(lv_obj_t *o, void *ud)
{
	struct lconn *c = ud;
	lv_area_t a;
	char text[TEXT_MAX];

	if (lv_obj_is_hidden(o))
		return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
	if (vlist_row_of(o) >= 0 || vgrid_cell_of(o) >= 0 || cflow_cell_of(o) >= 0)
		return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
	if (!is_target(o) || !reachable(o, &a))
		return LV_OBJ_TREE_WALK_NEXT;
	char raw[TEXT_MAX];

	text_of(o, raw, sizeof(raw));
	escape(raw, text, sizeof(text));
	lc_printf(c, "= %d %d %d %d %s\t%s\n", (int)(a.x1 + a.x2) / 2, (int)(a.y1 + a.y2) / 2, (int)lv_area_get_width(&a),
		  (int)lv_area_get_height(&a), kind(o, true), text);
	return LV_OBJ_TREE_WALK_NEXT;
}

static void reply_rows(struct lconn *c, int from, int n)
{
	lv_obj_t *vl = vlist_top();
	struct vrow r;
	char text[TEXT_MAX], sub[TEXT_MAX], right[64];

	if (!vl) {
		lc_puts(c, "err no list\n");
		return;
	}
	int count = vlist_count(vl);
	for (int i = from < 0 ? 0 : from; i < count && (n <= 0 || i < from + n); i++) {
		vlist_get_row(vl, i, &r);
		escape(r.text, text, sizeof(text));
		escape(r.sub, sub, sizeof(sub));
		escape(r.right, right, sizeof(right));
		lc_printf(c, "= %d\t%s\t%s\t%s\t%s%s%s%s%s\n", i, text, sub, right, r.active ? "active," : "", r.dim ? "dim," : "",
			  r.header ? "header," : "", r.swatch ? "swatch," : "", r.disabled ? "disabled," : "");
	}
	lc_printf(c, "ok count=%d first=%d hold=%d\n", count, vlist_first(vl), vlist_has_hold(vl));
}

static void gesture_at(const struct found *f, const char *how, int ms)
{
	int x = (f->a.x1 + f->a.x2) / 2, y = (f->a.y1 + f->a.y2) / 2;

	if (!strcmp(how, "hold"))
		start_gesture(x, y, x, y, ms > 0 ? ms : 800);
	else if (!strcmp(how, "tap"))
		start_gesture(x, y, x, y, 48);
}

static void cmd_row(struct lconn *c, int n, const char *how, int ms)
{
	lv_obj_t *vl = vlist_top(), *o;
	lv_indev_t *in = lv_indev_get_next(NULL);
	struct found f = { .row = n, .m = EXACT };

	if (!vl) {
		lc_puts(c, "err no list\n");
		return;
	}
	if (n < 0 || n >= vlist_count(vl)) {
		lc_puts(c, "err no row\n");
		return;
	}
	if (gestures || input_busy() || (in && lv_indev_get_scroll_obj(in))) {
		lc_puts(c, "err busy\n");
		return;
	}
	vlist_scroll_to(vl, n, true);
	if (!(o = vlist_row_obj(vl, n)) || !reachable(o, &f.a)) {
		lc_puts(c, "err not reachable\n");
		return;
	}
	f.obj = o;
	gesture_at(&f, how, ms);
	reply_found(c, &f);
}

static void cmd_at(struct lconn *c, int x, int y)
{
	lv_obj_t *o = hit(x, y), *t = o ? target_of(o) : NULL;
	int row = t ? vlist_row_of(t) : -1;
	char text[TEXT_MAX];
	struct vrow r;

	if (row >= 0 && vlist_top()) {
		vlist_get_row(vlist_top(), row, &r);
		escape(r.text, text, sizeof(text));
	} else if (t) {
		text_of(t, text, sizeof(text));
	} else {
		text[0] = 0;
	}
	struct kvbuf b;

	kv_init(&b);
	kv_raw(&b, "ok");
	kv_str(&b, "hit", o ? kind(o, true) : "none");
	kv_str(&b, "target", t ? kind(t, true) : "none");
	kv_int(&b, "row", row);
	kv_str(&b, "text", text);
	kv_end(&b);
	lc_puts(c, b.s);
	kv_free(&b);
}

static void handle(struct client *cl, char *line)
{
	struct lconn *c = &cl->c;
	char cmd[16], a[5][256];
	int v[5];

	kv_word(line, 0, cmd, sizeof(cmd));
	for (int i = 0; i < 5; i++) {
		kv_word(line, i + 1, a[i], sizeof(a[i]));
		v[i] = atoi(a[i]);
	}
	lv_obj_update_layout(lv_screen_active());
	lv_obj_update_layout(lv_layer_top());
	if (!strcmp(cmd, "state")) {
		reply_state(c);
		return;
	}
	if (!strcmp(cmd, "idle")) {
		wait_idle(cl, v[0]);
		return;
	}
	if (!strcmp(cmd, "lyrics")) {
		const struct lyr_found *l = lyrics_current();
		char out[600];
		if (l) {
			snprintf(out, sizeof(out), "= %s\t%s\t%s\t%d\t%s\n", l->src, l->cs, l->l.synced ? "synced" : "plain",
				 l->l.n, l->file);
			lc_puts(c, out);
			for (int i = 0; i < l->l.n && i < 400; i++) {
				snprintf(out, sizeof(out), "= %u\t%.200s\n", l->l.v[i].ms, l->l.v[i].text);
				for (char *p = out + 2; *p && p[1]; p++)
					if (*p == '\n')
						*p = '|';
				lc_puts(c, out);
			}
		}
		lc_puts(c, l ? "ok\n" : lyrics_pending() ? "ok pending\n" : "ok none\n");
		return;
	}
	if (!strcmp(cmd, "dump")) {
		bool verbose = !strcmp(a[0], "-v") || !strcmp(a[1], "-v");
		const char *which = strcmp(a[0], "-v") ? a[0] : a[1];
		if (strcmp(which, "top"))
			dump(c, lv_screen_active(), 0, verbose);
		if (!strcmp(which, "top") || !strcmp(which, "all"))
			dump(c, lv_layer_top(), 0, verbose);
		lc_puts(c, "ok\n");
		return;
	}
	if (!strcmp(cmd, "rows")) {
		reply_rows(c, a[0][0] ? v[0] : 0, a[1][0] ? v[1] : 0);
		return;
	}
	if (!strcmp(cmd, "row")) {
		cmd_row(c, v[0], a[1][0] ? a[1] : "", v[2]);
		return;
	}
	if (!strcmp(cmd, "find") || !strcmp(cmd, "tapt") || !strcmp(cmd, "holdt")) {
		struct found f;
		if (!search(a[0], v[1], &f)) {
			lc_puts(c, "err not found\n");
			return;
		}
		gesture_at(&f, !strcmp(cmd, "tapt") ? "tap" : !strcmp(cmd, "holdt") ? "hold" : "", v[2]);
		reply_found(c, &f);
		return;
	}
	if (!strcmp(cmd, "targets")) {
		lv_obj_tree_walk(lv_layer_top(), targets_cb, c);
		if (!ui_modal_active() && !shade_is_open())
			lv_obj_tree_walk(lv_screen_active(), targets_cb, c);
		lc_puts(c, "ok\n");
		return;
	}
	if (!strcmp(cmd, "at")) {
		cmd_at(c, v[0], v[1]);
		return;
	}
	if (!strcmp(cmd, "hid")) {
		lc_puts(c, hid_dbg(a[0], a[1], v[2], v[3], v[4]) ? "err usage: hid add|del|ev mouse|kbd [TYPE CODE VALUE]\n" : "ok\n");
		return;
	}
	if (!strcmp(cmd, "type")) {
		lc_puts(c, ui_modal_type(a[0]) ? "ok\n" : "err no text input\n");
		return;
	}
	if (!strcmp(cmd, "tap"))
		start_gesture(v[0], v[1], v[0], v[1], 48);
	else if (!strcmp(cmd, "hold"))
		start_gesture(v[0], v[1], v[0], v[1], a[2][0] ? v[2] : 800);
	else if (!strcmp(cmd, "swipe"))
		start_gesture(v[0], v[1], v[2], v[3], a[4][0] ? v[4] : 250);
	else if (!strcmp(cmd, "holddrag"))
		run_gesture(&(struct gesture){ .x0 = v[0], .y0 = v[1], .x1 = v[2], .y1 = v[3], .hold = v[4] / STEP_MS, .steps = 30 });
	else if (!strcmp(cmd, "rotate")) {
		float an = v[3] * 3.14159265f / 180;
		struct gesture g = { .cx = v[0], .cy = v[1], .r = v[2], .a0 = v[3], .a1 = v[4], .steps = 40, .hold = 40, .arc = true };
		g.x0 = g.x1 = v[0] + (int)(v[2] * cosf(an));
		g.y0 = g.y1 = v[1] + (int)(v[2] * sinf(an));
		run_gesture(&g);
	} else if (!strcmp(cmd, "wake"))
		sysc_send("screen on");
	else if (!strcmp(cmd, "back"))
		nav_back();
	else if (!strcmp(cmd, "home"))
		nav_home();
	else if (!strcmp(cmd, "goto")) {
		if (!nav_goto_name(a[0])) {
			lc_puts(c, "err unknown screen\n");
			return;
		}
	} else if (!strcmp(cmd, "folder"))
		folders_open_at(a[0], a[1][0] ? a[1] : NULL);
	else if (!strcmp(cmd, "page"))
		settings_open_page(a[0]);
	else if (!strcmp(cmd, "shot")) {
		lv_refr_now(NULL);
		if (disp_shot(a[0][0] ? a[0] : "/tmp/discui.png")) {
			lc_puts(c, "err shot failed\n");
			return;
		}
	} else if (!strcmp(cmd, "toast"))
		ui_toast(line + 6);
	else {
		lc_puts(c, "err unknown command\n");
		return;
	}
	lc_puts(c, "ok\n");
}

static void on_line(struct lconn *c, char *line, void *arg)
{
	struct client *cl = arg;

	(void)c;
	if (!line[0])
		return;
	if (!cl->idle_until) {
		handle(cl, line);
		return;
	}
	if (cl->n_queued == MAX_QUEUED) {
		cl->c.dead = true;
		return;
	}
	cl->queued[cl->n_queued++] = strdup(line);
}

static void client_close(struct client *cl)
{
	loop_unwatch(cl->c.fd);
	lc_close(&cl->c);
	for (int i = 0; i < cl->n_queued; i++)
		free(cl->queued[i]);
	cl->n_queued = 0;
	cl->idle_until = 0;
	cl->used = false;
}

static void on_client(int fd, short revents, void *ctx)
{
	struct client *cl = ctx;

	(void)fd;
	if (revents & (POLLIN | POLLHUP | POLLERR))
		lc_read(&cl->c, on_line, cl);
	if (revents & POLLOUT)
		lc_flush(&cl->c);
	if (cl->c.dead || (cl->c.eof && !lc_pending(&cl->c) && !cl->idle_until)) {
		client_close(cl);
		return;
	}
	client_sync(cl);
}

static void on_accept(int lfd, short revents, void *ctx)
{
	int fd;

	(void)revents;
	(void)ctx;
	while ((fd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
		int i;
		for (i = 0; i < MAX_CLIENTS && clients[i].used; i++)
			;
		if (i == MAX_CLIENTS) {
			close(fd);
			continue;
		}
		clients[i].used = true;
		lc_init(&clients[i].c, fd, OUT_MAX);
		loop_watch(fd, POLLIN, on_client, &clients[i]);
	}
}

void dbg_init(void)
{
	int fd = unix_listen(DISCUI_SOCK, 0600);

	if (fd >= 0)
		loop_watch(fd, POLLIN, on_accept, NULL);
	else
		perror("discui debug socket");
}
