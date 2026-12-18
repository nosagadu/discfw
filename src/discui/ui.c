#include "ui.h"

#include <disc/paths.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_MODALS 6
#define TOAST_MS 2500
#define VOLUME_MS 1500
#define NUM_BTN 52
#define NUM_BTN_X 118
#define NUM_MARGIN 6
#define NUM_UNIT_GAP 6
#define YEAR_MIN 125
#define YEAR_MAX 137

struct modal {
	lv_obj_t *root;
	lv_obj_t *sheet, *list;
	const char *kind;
	char title[128];
	void (*on_close)(struct modal *m, int result);
	void *cb, *ctx;
	char **items;
	lv_color_t *swatches;
	int n_items;
	lv_obj_t *ta, *value, *slider;
	int val, min, max, step;
	char unit[16];
	struct tm tm;
	lv_obj_t *spin[5];
};

static struct modal *modals[MAX_MODALS];
static int n_modals;
static lv_obj_t *toast, *volume, *vol_arc, *vol_label, *shutdown, *lowbat;
static lv_timer_t *toast_timer, *volume_timer;
static unsigned toasts;

const char *fmt_time(char *buf, size_t len, unsigned ms)
{
	unsigned s = ms / 1000;

	if (s >= 3600)
		snprintf(buf, len, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(buf, len, "%u:%02u", s / 60, s % 60);
	return buf;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, const char *text)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_obj_set_style_text_font(l, font, 0);
	lv_label_set_text(l, text ? text : "");
	return l;
}

lv_obj_t *ui_screen(const char *title, lv_obj_t **title_label)
{
	lv_obj_t *scr = lv_obj_create(NULL), *t;

	lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
	lv_obj_set_scrollable(scr, false);
	t = ui_label(scr, app.font.title, title);
	lv_obj_set_size(t, 230, lv_font_get_line_height(app.font.title));
	lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
	lv_obj_align(t, LV_ALIGN_TOP_MID, 0, HEADER_Y);
	if (title_label)
		*title_label = t;
	return scr;
}

lv_obj_t *ui_round_button(lv_obj_t *parent, const char *sym, int size, lv_event_cb_t cb, void *ud)
{
	lv_obj_t *b = lv_button_create(parent), *l = lv_label_create(b);

	lv_obj_set_size(b, size, size);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_label_set_text(l, sym);
	lv_obj_set_style_text_font(l, size >= 70 ? app.font.icon_big : app.font.icon, 0);
	lv_obj_center(l);
	if (cb)
		lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
	return b;
}

lv_obj_t *ui_text_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *ud)
{
	lv_obj_t *b = lv_button_create(parent), *l = lv_label_create(b);

	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_obj_set_style_radius(b, 20, 0);
	lv_obj_set_style_text_font(l, app.font.m, 0);
	lv_label_set_text(l, text);
	lv_obj_center(l);
	if (cb)
		lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
	return b;
}

static void toast_hide(lv_timer_t *t)
{
	(void)t;
	toast_timer = NULL;
	if (toast)
		lv_obj_set_hidden(toast, true);
}

void ui_busy(const char *text)
{
	ui_toast(text);
	lv_refr_now(NULL);
}

void ui_toast(const char *text)
{
	if (!toast) {
		toast = lv_label_create(lv_layer_top());
		lv_obj_set_style_text_font(toast, app.font.m, 0);
		lv_obj_set_style_bg_color(toast, lv_color_hex(0x303030), 0);
		lv_obj_set_style_bg_opa(toast, LV_OPA_90, 0);
		lv_obj_set_style_radius(toast, 14, 0);
		lv_obj_set_style_pad_hor(toast, 14, 0);
		lv_obj_set_style_pad_ver(toast, 8, 0);
		lv_obj_set_style_text_align(toast, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_long_mode(toast, LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_style_max_width(toast, 250, 0);
		lv_obj_set_clickable(toast, false);
	}
	lv_label_set_text(toast, text);
	toasts++;
	lv_obj_set_width(toast, LV_SIZE_CONTENT);
	lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -46);
	lv_obj_set_hidden(toast, false);
	lv_obj_move_foreground(toast);
	if (toast_timer)
		lv_timer_delete(toast_timer);
	toast_timer = lv_timer_create(toast_hide, TOAST_MS, NULL);
	lv_timer_set_repeat_count(toast_timer, 1);
}

static void volume_hide(lv_timer_t *t)
{
	(void)t;
	volume_timer = NULL;
	lv_obj_set_hidden(volume, true);
}

static void volume_changed(uint32_t evs, void *ctx)
{
	(void)evs;
	(void)ctx;
	if (lv_obj_is_hidden(volume))
		return;
	lv_arc_set_value(vol_arc, app.sys.volume);
	lv_label_set_text_fmt(vol_label, "%s %d", ui_out_symbol(), app.sys.volume);
}

const char *ui_out_symbol(void)
{
	return app.sys.out == OUT_BT ? LV_SYMBOL_BLUETOOTH : app.sys.out == OUT_USB ? LV_SYMBOL_USB : LV_SYMBOL_VOLUME_MAX;
}

void ui_volume_overlay(void)
{
	if (!volume) {
		volume = lv_obj_create(lv_layer_top());
		lv_obj_remove_style_all(volume);
		lv_obj_set_size(volume, SCR_W, SCR_H);
		lv_obj_set_clickable(volume, false);
		vol_arc = lv_arc_create(volume);
		lv_obj_set_size(vol_arc, SCR_W - 6, SCR_H - 6);
		lv_obj_center(vol_arc);
		lv_arc_set_rotation(vol_arc, 135);
		lv_arc_set_bg_angles(vol_arc, 0, 270);
		lv_arc_set_range(vol_arc, 0, 100);
		lv_obj_set_style_arc_width(vol_arc, 10, LV_PART_MAIN);
		lv_obj_set_style_arc_width(vol_arc, 10, LV_PART_INDICATOR);
		lv_obj_set_style_arc_color(vol_arc, lv_palette_main(LV_PALETTE_AMBER), LV_PART_INDICATOR);
		lv_obj_remove_style(vol_arc, NULL, LV_PART_KNOB);
		lv_obj_set_clickable(vol_arc, false);
		vol_label = ui_label(volume, &lv_font_montserrat_24, "");
		lv_obj_set_style_bg_color(vol_label, lv_color_hex(0x202020), 0);
		lv_obj_set_style_bg_opa(vol_label, LV_OPA_90, 0);
		lv_obj_set_style_radius(vol_label, 18, 0);
		lv_obj_set_style_pad_all(vol_label, 10, 0);
		lv_obj_align(vol_label, LV_ALIGN_BOTTOM_MID, 0, -20);
		app_listen(volume, EV_VOLUME, volume_changed, NULL);
	}
	lv_obj_set_hidden(volume, false);
	lv_obj_move_foreground(volume);
	volume_changed(0, NULL);
	if (volume_timer)
		lv_timer_reset(volume_timer);
	else {
		volume_timer = lv_timer_create(volume_hide, VOLUME_MS, NULL);
		lv_timer_set_repeat_count(volume_timer, 1);
	}
}

lv_obj_t *ui_fullscreen_overlay(void)
{
	lv_obj_t *o = lv_obj_create(lv_layer_top());

	lv_obj_remove_style_all(o);
	lv_obj_set_size(o, SCR_W, SCR_H);
	lv_obj_set_style_bg_color(o, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	return o;
}

void ui_shutdown_overlay(bool reboot)
{
	if (!shutdown) {
		shutdown = ui_fullscreen_overlay();
		lv_obj_t *l = ui_label(shutdown, app.font.l, reboot ? "Restarting…" : "Powering off…");
		lv_obj_center(l);
	}
	lv_obj_move_foreground(shutdown);
	lv_refr_now(NULL);
}

void lowbat_update(void)
{
	if (app.sys.lowbat <= 0) {
		if (lowbat)
			lv_obj_set_hidden(lowbat, true);
		return;
	}
	if (!lowbat) {
		lowbat = ui_fullscreen_overlay();
		lv_obj_set_style_bg_opa(lowbat, LV_OPA_80, 0);
		lv_obj_t *l = ui_label(lowbat, app.font.l, "");
		lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_center(l);
	}
	lv_label_set_text_fmt(lv_obj_get_child(lowbat, 0), LV_SYMBOL_BATTERY_EMPTY "\nBattery empty\nPowering off in %d s\n\nConnect a charger", app.sys.lowbat);
	lv_obj_set_hidden(lowbat, false);
	lv_obj_move_foreground(lowbat);
}

bool ui_modal_active(void)
{
	return n_modals > 0;
}

lv_obj_t *ui_modal_top(const char **kind, const char **title)
{
	struct modal *m = n_modals ? modals[n_modals - 1] : NULL;

	if (kind)
		*kind = m ? m->kind : "";
	if (title)
		*title = m ? m->title : "";
	return m ? m->root : NULL;
}

bool ui_is_modal_root(const lv_obj_t *obj)
{
	for (int i = 0; i < n_modals; i++)
		if (modals[i]->root == obj)
			return true;
	return false;
}

const char *ui_toast_text(void)
{
	return toast && !lv_obj_is_hidden(toast) ? lv_label_get_text(toast) : "";
}

unsigned ui_toast_count(void)
{
	return toasts;
}

static void modal_free(struct modal *m)
{
	for (int i = 0; i < m->n_items; i++)
		free(m->items[i]);
	free(m->items);
	free(m->swatches);
	free(m);
}

static void modal_finish(struct modal *m, int result)
{
	int i;

	for (i = 0; i < n_modals && modals[i] != m; i++)
		;
	if (i == n_modals)
		return;
	memmove(modals + i, modals + i + 1, (n_modals - i - 1) * sizeof(*modals));
	n_modals--;
	if (m->sheet)
		lv_anim_delete(m->sheet, NULL); /* slide-in must not outlive the modal */
	lv_obj_delete_async(m->root);
	if (m->on_close)
		m->on_close(m, result);
	modal_free(m);
}

bool ui_modal_close(void)
{
	if (!n_modals)
		return false;
	modal_finish(modals[n_modals - 1], -1);
	return true;
}

void ui_modal_close_all(void)
{
	while (ui_modal_close())
		;
}

static struct modal *modal_new(const char *kind, const char *title)
{
	struct modal *m = calloc(1, sizeof(*m));

	m->kind = kind;
	snprintf(m->title, sizeof(m->title), "%s", title ? title : "");
	m->root = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(m->root);
	lv_obj_set_size(m->root, SCR_W, SCR_H);
	lv_obj_set_style_bg_color(m->root, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(m->root, LV_OPA_COVER, 0);
	lv_obj_set_scrollable(m->root, false);
	if (title && *title) {
		lv_obj_t *t = ui_label(m->root, app.font.title, title);
		lv_obj_set_size(t, 220, lv_font_get_line_height(app.font.title));
		lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
		lv_obj_set_style_text_color(t, app.accent, 0);
		lv_obj_align(t, LV_ALIGN_TOP_MID, 0, HEADER_Y);
	}
	if (n_modals < MAX_MODALS)
		modals[n_modals++] = m;
	return m;
}

static void custom_closed(struct modal *m, int result)
{
	(void)result;
	if (m->cb)
		((void (*)(void *))m->cb)(m->ctx);
}

lv_obj_t *ui_modal(void (*closed)(void *ctx), void *ctx)
{
	struct modal *m = modal_new("custom", NULL);

	m->cb = (void *)closed;
	m->ctx = ctx;
	m->on_close = custom_closed;
	return m->root;
}

static void menu_closed(struct modal *m, int result)
{
	if (result >= 0 && m->cb)
		((ui_pick_cb)m->cb)(result, m->ctx);
}

static int menu_count(void *ctx)
{
	return ((struct modal *)ctx)->n_items;
}

static void menu_row(void *ctx, int idx, struct vrow *r)
{
	struct modal *m = ctx;

	snprintf(r->text, sizeof(r->text), "%s", m->items[idx]);
	r->active = idx == m->val;
	if (m->swatches) {
		r->swatch = true;
		r->swatch_color = m->swatches[idx];
	}
	if (m->val >= 0)
		r->icon = idx == m->val ? LV_SYMBOL_OK : " ";
}

static void menu_click(void *ctx, int idx)
{
	modal_finish(ctx, idx);
}

static const struct vlist_ops menu_ops = { .count = menu_count, .row = menu_row, .click = menu_click };

/* Menus and pickers open as a sheet over a dimmed scrim, like Disco's
   bottom sheets: the sheet slides up from the bottom edge, tapping the
   scrim above it (or Back) closes it with no result. The modal stack,
   back handling and close callbacks are unchanged, so navigation and
   screen-off behaviour stay exactly as with full-screen menus. Only
   the open animation is skipped on the host build, where the test
   harness taps rows as soon as the UI reports idle. */
#define SHEET_HEAD 48
#define SHEET_TAIL 8

static void sheet_set_y(void *obj, int32_t v)
{
	lv_obj_set_y(obj, v);
}

static void sheet_tap_outside(lv_event_t *e)
{
	struct modal *m;

	/* Ignore clicks that started on the sheet or a row: those target a
	   child, and the row handler may already have finished (and freed)
	   this modal, so check the target before touching it. */
	if (lv_event_get_target_obj(e) != lv_event_get_current_target_obj(e))
		return;
	m = lv_event_get_user_data(e);
	modal_finish(m, -1);
}

static struct modal *sheet_new(const char *kind, const char *title, int height)
{
	struct modal *m = calloc(1, sizeof(*m));
	lv_obj_t *t;

	m->kind = kind;
	snprintf(m->title, sizeof(m->title), "%s", title ? title : "");
	m->root = lv_obj_create(lv_layer_top());
	lv_obj_remove_style_all(m->root);
	lv_obj_set_size(m->root, SCR_W, SCR_H);
	lv_obj_set_style_bg_color(m->root, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(m->root, LV_OPA_60, 0);
	lv_obj_set_scrollable(m->root, false);
	lv_obj_add_event_cb(m->root, sheet_tap_outside, LV_EVENT_CLICKED, m);
	m->sheet = lv_obj_create(m->root);
	lv_obj_remove_style_all(m->sheet);
	lv_obj_set_size(m->sheet, SCR_W, height);
	lv_obj_set_style_bg_color(m->sheet, lv_color_hex(0x161616), 0);
	lv_obj_set_style_bg_opa(m->sheet, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(m->sheet, 24, 0);
	lv_obj_set_style_clip_corner(m->sheet, true, 0);
	lv_obj_set_scrollable(m->sheet, false);
	/* Start at the final position so the list inside lays out with its
	   real geometry; the slide-in moves it off-screen and back. */
	lv_obj_set_pos(m->sheet, 0, SCR_H - height);
	if (title && *title) {
		t = ui_label(m->sheet, app.font.title, title);
		lv_obj_set_size(t, 220, lv_font_get_line_height(app.font.title));
		lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
		lv_obj_set_style_text_color(t, app.accent, 0);
		lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 12);
	}
	if (n_modals < MAX_MODALS)
		modals[n_modals++] = m;
	return m;
}

static void sheet_anim_done(lv_anim_t *a)
{
	struct modal *m = lv_anim_get_user_data(a);

	if (m->list) {
		lv_obj_update_layout(m->sheet);
		vlist_refresh(m->list);
	}
}

static void sheet_slide_in(struct modal *m, int height)
{
	lv_anim_t a;
	int32_t end = SCR_H - height;

	/* The list was laid out while the sheet sat off-screen, which gives
	   it narrow centred rows; re-layout once the sheet is in place. */
	if (app.host) {
		lv_obj_set_y(m->sheet, end);
		lv_obj_update_layout(m->sheet);
		if (m->list)
			vlist_refresh(m->list);
		return;
	}
	lv_obj_set_y(m->sheet, SCR_H);
	lv_anim_init(&a);
	lv_anim_set_exec_cb(&a, sheet_set_y);
	lv_anim_set_var(&a, m->sheet);
	lv_anim_set_values(&a, SCR_H, end);
	lv_anim_set_duration(&a, 180);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
	lv_anim_set_user_data(&a, m);
	lv_anim_set_completed_cb(&a, sheet_anim_done);
	lv_anim_start(&a);
}

static void open_menu(const char *title, const char *const *items, const lv_color_t *swatches, int n, int selected, ui_pick_cb cb,
		      void *ctx)
{
	int rows = n < 6 ? n : 6, h;
	struct modal *m;
	lv_obj_t *list;

	if (rows < 1)
		rows = 1;
	h = SHEET_HEAD + rows * ROW_PITCH + SHEET_TAIL;
	if (h > SCR_H * 5 / 6)
		h = SCR_H * 5 / 6;
	m = sheet_new(selected >= 0 ? "pick" : "menu", title, h);
	m->cb = cb;
	m->ctx = ctx;
	m->val = selected;
	m->on_close = menu_closed;
	m->items = calloc(n ? n : 1, sizeof(char *));
	m->n_items = n;
	for (int i = 0; i < n; i++)
		m->items[i] = strdup(items[i]);
	if (swatches && n) {
		m->swatches = malloc(n * sizeof(*swatches));
		memcpy(m->swatches, swatches, n * sizeof(*swatches));
	}
	list = vlist_create(m->sheet, &menu_ops, m);
	m->list = list;
	lv_obj_set_size(list, SCR_W, h - SHEET_HEAD - SHEET_TAIL);
	lv_obj_set_pos(list, 0, SHEET_HEAD);
	vlist_reload(list);
	if (selected > 3)
		vlist_scroll_to(list, selected, true);
	sheet_slide_in(m, h);
}

void ui_menu(const char *title, const char *const *items, int n, ui_pick_cb cb, void *ctx)
{
	open_menu(title, items, NULL, n, -1, cb, ctx);
}

void ui_pick(const char *title, const char *const *items, int n, int selected, ui_pick_cb cb, void *ctx)
{
	ui_pick_swatches(title, items, NULL, n, selected, cb, ctx);
}

void ui_pick_swatches(const char *title, const char *const *items, const lv_color_t *swatches, int n, int selected, ui_pick_cb cb, void *ctx)
{
	open_menu(title, items, swatches, n, selected < 0 ? n + 1 : selected, cb, ctx);
}

static void confirm_closed(struct modal *m, int result)
{
	if (result == 1 && m->cb)
		((void (*)(void *))m->cb)(m->ctx);
}

static void btn_result(lv_event_t *e)
{
	struct modal *m = lv_event_get_user_data(e);
	modal_finish(m, (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e)));
}

static int text_width(const lv_font_t *f, const char *s)
{
	lv_point_t p;

	lv_text_get_size(&p, s, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
	return p.x;
}

static int button_width(const char *a, const char *b)
{
	return LV_MAX(110, LV_MAX(text_width(app.font.m, a), text_width(app.font.m, b)) + 32);
}

static void dialog_button(struct modal *m, const char *text, int result, int w, int x, int y, bool grey)
{
	lv_obj_t *b = ui_text_button(m->root, text, btn_result, m);

	lv_obj_set_user_data(b, (void *)(intptr_t)result);
	lv_obj_set_size(b, w, 48);
	lv_obj_align(b, LV_ALIGN_CENTER, x, y);
	if (grey)
		lv_obj_set_style_bg_color(b, lv_color_hex(0x404040), 0);
}

static void two_buttons(struct modal *m, const char *no, const char *yes, int y, bool grey_no)
{
	int w = button_width(no, yes);

	dialog_button(m, no, 0, w, -(w / 2 + 7), y, grey_no);
	dialog_button(m, yes, 1, w, w / 2 + 7, y, false);
}

void ui_restart(void)
{
	state_set("reopen", settings_page_id());
	state_save();
	unlink(disc_run_path("discui.starts"));
	exit(0);
}

static void wrap_at_spaces(char *s, const lv_font_t *f, int width)
{
	char *line = s, *space = NULL, c;

	for (char *p = s;; p++) {
		if (*p && *p != ' ' && *p != '\n')
			continue;
		c = *p;
		*p = 0;
		if (space && text_width(f, line) > width) {
			*space = '\n';
			line = space + 1;
		}
		*p = c;
		if (!c)
			return;
		space = c == ' ' ? p : NULL;
		if (c == '\n')
			line = p + 1;
	}
}

static struct modal *question(const char *kind, const char *text, int y, int width, void *cb, void *ctx, void (*on_close)(struct modal *m, int result))
{
	struct modal *m = modal_new(kind, NULL);
	char wrapped[512];
	lv_obj_t *l;

	snprintf(wrapped, sizeof(wrapped), "%s", text);
	wrap_at_spaces(wrapped, app.font.l, width);
	l = ui_label(m->root, app.font.l, wrapped);
	snprintf(m->title, sizeof(m->title), "%s", text);
	m->cb = cb;
	m->ctx = ctx;
	m->on_close = on_close;
	lv_obj_set_width(l, width);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
	return m;
}

void ui_confirm(const char *text, const char *yes, void (*cb)(void *ctx), void *ctx)
{
	two_buttons(question("confirm", text, -40, 260, cb, ctx, confirm_closed), "Cancel", yes, 60, true);
}

void ui_confirm_more(const char *text, const char *yes, const char *more, ui_pick_cb cb, void *ctx)
{
	int up = more ? 20 : 0;
	struct modal *m = question("confirm", text, -40 - up, 280, cb, ctx, menu_closed);

	two_buttons(m, "Cancel", yes, 60 - up, true);
	if (more)
		dialog_button(m, more, 2, button_width(more, ""), 0, 96, true);
}

void ui_choice(const char *text, const char *a, const char *b, ui_pick_cb cb, void *ctx)
{
	two_buttons(question("choice", text, -40, 260, cb, ctx, menu_closed), a, b, 60, false);
}

lv_obj_t *ui_text_box(lv_obj_t *parent)
{
	lv_obj_t *box = lv_obj_create(parent);

	lv_obj_remove_style_all(box);
	lv_obj_set_size(box, 240, 240);
	lv_obj_set_pos(box, (SCR_W - 240) / 2, CONTENT_Y);
	lv_obj_set_scroll_dir(box, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);
	return box;
}

void ui_info(const char *title, const char *text)
{
	struct modal *m = modal_new("info", title);
	lv_obj_t *l = ui_label(ui_text_box(m->root), app.font.s, text);

	lv_obj_set_width(l, 240);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
}

static void text_closed(struct modal *m, int result)
{
	if (result == 1 && m->cb)
		((void (*)(const char *, void *))m->cb)(lv_textarea_get_text(m->ta), m->ctx);
}

static void kb_keys(lv_event_t *e)
{
	lv_obj_t *kb = lv_event_get_target_obj(e);
	uint32_t id = lv_buttonmatrix_get_selected_button(kb);

	if (id != LV_BUTTONMATRIX_BUTTON_NONE && !strcmp(lv_buttonmatrix_get_button_text(kb, id), "#+="))
		lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_USER_1);
	else
		lv_keyboard_def_event_cb(e);
}

static void kb_event(lv_event_t *e)
{
	struct modal *m = lv_event_get_user_data(e);
	modal_finish(m, lv_event_get_code(e) == LV_EVENT_READY ? 1 : 0);
}

#define KEY (LV_BUTTONMATRIX_CTRL_POPOVER | LV_BUTTONMATRIX_CTRL_CLICK_TRIG | 1)
#define FN(w) (LV_KEYBOARD_CTRL_BUTTON_FLAGS | (w))
#define BKSP (LV_BUTTONMATRIX_CTRL_CHECKED | 1)
#define SPACE (LV_BUTTONMATRIX_CTRL_CLICK_TRIG | 5)
#define GAP (LV_BUTTONMATRIX_CTRL_HIDDEN | LV_BUTTONMATRIX_CTRL_DISABLED | 2)

static const char *const kb_lower[] = { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
					"a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_BACKSPACE, "\n",
					"z", "x", "c", "v", "b", "n", "m", ",", ".", "-", "\n",
					" ", "ABC", "1#", " ", LV_SYMBOL_OK, " ", "" };
static const char *const kb_upper[] = { "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
					"A", "S", "D", "F", "G", "H", "J", "K", "L", LV_SYMBOL_BACKSPACE, "\n",
					"Z", "X", "C", "V", "B", "N", "M", ",", ".", "-", "\n",
					" ", "abc", "1#", " ", LV_SYMBOL_OK, " ", "" };
static const char *const kb_special[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
					  "-", "_", "+", "=", "(", ")", "/", "'", "\"", LV_SYMBOL_BACKSPACE, "\n",
					  "*", "!", "?", "&", "@", "#", "%", ",", ":", ";", "\n",
					  " ", "abc", "#+=", " ", LV_SYMBOL_OK, " ", "" };
static const char *const kb_more[] = { "[", "]", "{", "}", "<", ">", "$", "^", "~", "|", "\n",
				       "\\", "`", "@", "#", "%", "&", "*", "+", "=", LV_SYMBOL_BACKSPACE, "\n",
				       "_", "-", "/", ":", ";", "(", ")", "!", "?", ".", "\n",
				       " ", "abc", "1#", " ", LV_SYMBOL_OK, " ", "" };
static const lv_buttonmatrix_ctrl_t kb_ctrl[] = { KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY,
						  KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY, BKSP,
						  KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY, KEY,
						  GAP, FN(3), FN(3), SPACE, FN(3), GAP };

void ui_text_input(const char *title, const char *initial, bool secret, void (*cb)(const char *text, void *ctx), void *ctx)
{
	struct modal *m = modal_new("text", title);
	lv_obj_t *kb;

	m->cb = cb;
	m->ctx = ctx;
	m->on_close = text_closed;
	m->ta = lv_textarea_create(m->root);
	lv_textarea_set_one_line(m->ta, true);
	lv_textarea_set_password_mode(m->ta, secret);
	lv_textarea_set_text(m->ta, initial ? initial : "");
	lv_obj_set_width(m->ta, 260);
	lv_obj_set_style_text_font(m->ta, app.font.m, 0);
	lv_obj_align(m->ta, LV_ALIGN_TOP_MID, 0, 58);
	kb = lv_keyboard_create(m->root);
	lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_TEXT_LOWER, kb_lower, kb_ctrl);
	lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_TEXT_UPPER, kb_upper, kb_ctrl);
	lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_SPECIAL, kb_special, kb_ctrl);
	lv_keyboard_set_map(kb, LV_KEYBOARD_MODE_USER_1, kb_more, kb_ctrl);
	lv_obj_remove_event_cb(kb, lv_keyboard_def_event_cb);
	lv_obj_add_event_cb(kb, kb_keys, LV_EVENT_VALUE_CHANGED, NULL);
	lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
	lv_keyboard_set_popovers(kb, true);
	lv_obj_set_size(kb, 340, 200);
	lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 102);
	lv_obj_set_style_bg_opa(kb, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(kb, 0, 0);
	lv_obj_set_style_text_font(kb, &lv_font_montserrat_20, 0);
	lv_obj_set_style_pad_all(kb, 0, 0);
	lv_obj_set_style_pad_gap(kb, 4, 0);
	lv_keyboard_set_textarea(kb, m->ta);
	lv_obj_add_event_cb(kb, kb_event, LV_EVENT_READY, m);
	lv_obj_add_event_cb(kb, kb_event, LV_EVENT_CANCEL, m);
}

bool ui_modal_type(const char *text)
{
	struct modal *m = n_modals ? modals[n_modals - 1] : NULL;

	if (!m || !m->ta)
		return false;
	lv_textarea_set_text(m->ta, text);
	modal_finish(m, 1);
	return true;
}

bool ui_text_key(uint32_t c)
{
	struct modal *m = n_modals ? modals[n_modals - 1] : NULL;

	if (!m || !m->ta)
		return false;
	switch (c) {
	case LV_KEY_ENTER:
		modal_finish(m, 1);
		break;
	case LV_KEY_BACKSPACE:
		lv_textarea_delete_char(m->ta);
		break;
	case LV_KEY_DEL:
		lv_textarea_delete_char_forward(m->ta);
		break;
	case LV_KEY_LEFT:
		lv_textarea_cursor_left(m->ta);
		break;
	case LV_KEY_RIGHT:
		lv_textarea_cursor_right(m->ta);
		break;
	case LV_KEY_HOME:
		lv_textarea_set_cursor_pos(m->ta, 0);
		break;
	case LV_KEY_END:
		lv_textarea_set_cursor_pos(m->ta, LV_TEXTAREA_CURSOR_LAST);
		break;
	default:
		if (c < ' ' || c > '~')
			return false;
		lv_textarea_add_char(m->ta, c);
	}
	return true;
}

static void number_show(struct modal *m)
{
	lv_label_set_text_fmt(m->value, "%d", m->val);
	lv_slider_set_value(m->slider, m->val, LV_ANIM_OFF);
}

static const lv_font_t *number_font(const struct modal *m, int room)
{
	char lo[16], hi[16];
	int unit = m->unit[0] ? text_width(app.font.title, m->unit) + NUM_UNIT_GAP : 0;

	snprintf(lo, sizeof(lo), "%d", m->min);
	snprintf(hi, sizeof(hi), "%d", m->max);
	return LV_MAX(text_width(app.font.clock, lo), text_width(app.font.clock, hi)) + unit <= room ? app.font.clock : app.font.big;
}

static void number_step(lv_event_t *e)
{
	struct modal *m = lv_event_get_user_data(e);
	int dir = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));

	m->val += dir * m->step;
	if (m->val < m->min)
		m->val = m->min;
	if (m->val > m->max)
		m->val = m->max;
	number_show(m);
}

static void number_slide(lv_event_t *e)
{
	struct modal *m = lv_event_get_user_data(e);
	int v = lv_slider_get_value(m->slider);

	m->val = m->min + (v - m->min) / m->step * m->step;
	lv_label_set_text_fmt(m->value, "%d", m->val);
}

static void number_closed(struct modal *m, int result)
{
	if (result == 1 && m->cb)
		((void (*)(int, void *))m->cb)(m->val, m->ctx);
}

void ui_number_input(const char *title, int val, int min, int max, int step, const char *unit, void (*cb)(int v, void *ctx), void *ctx)
{
	struct modal *m = modal_new("number", title);
	lv_obj_t *b, *row, *u;
	const lv_font_t *f;

	m->cb = cb;
	m->ctx = ctx;
	m->on_close = number_closed;
	m->val = val;
	m->min = min;
	m->max = max;
	m->step = step > 0 ? step : 1;
	snprintf(m->unit, sizeof(m->unit), "%s", unit ? unit : "");
	f = number_font(m, 2 * (NUM_BTN_X - NUM_BTN / 2 - NUM_MARGIN));
	row = lv_obj_create(m->root);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_clickable(row, false);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
	lv_obj_set_style_pad_column(row, NUM_UNIT_GAP, 0);
	lv_obj_align(row, LV_ALIGN_CENTER, 0, -50);
	m->value = ui_label(row, f, "");
	if (m->unit[0]) {
		u = ui_label(row, app.font.title, m->unit);
		lv_obj_set_style_pad_bottom(u, LV_MAX(0, f->base_line - app.font.title->base_line), 0);
	}
	b = ui_round_button(m->root, LV_SYMBOL_MINUS, NUM_BTN, number_step, m);
	lv_obj_set_user_data(b, (void *)(intptr_t)-1);
	lv_obj_align(b, LV_ALIGN_CENTER, -NUM_BTN_X, -50);
	b = ui_round_button(m->root, LV_SYMBOL_PLUS, NUM_BTN, number_step, m);
	lv_obj_set_user_data(b, (void *)(intptr_t)1);
	lv_obj_align(b, LV_ALIGN_CENTER, NUM_BTN_X, -50);
	m->slider = lv_slider_create(m->root);
	lv_obj_set_width(m->slider, 240);
	lv_slider_set_range(m->slider, min, max);
	lv_obj_align(m->slider, LV_ALIGN_CENTER, 0, 20);
	lv_obj_add_event_cb(m->slider, number_slide, LV_EVENT_VALUE_CHANGED, m);
	number_show(m);
	two_buttons(m, "Cancel", "OK", 90, true);
}

struct spin {
	ui_spin_cb cb;
	void *ctx;
	lv_obj_t *value, *caption;
	int repeats;
};

static void spin_button(lv_event_t *e)
{
	lv_obj_t *b = lv_event_get_target_obj(e);
	struct spin *s = lv_event_get_user_data(e);
	int dir = (int)(intptr_t)lv_obj_get_user_data(b);

	switch (lv_event_get_code(e)) {
	case LV_EVENT_PRESSED:
		s->repeats = 0;
		break;
	case LV_EVENT_LONG_PRESSED_REPEAT:
		s->repeats++;
		s->cb(lv_obj_get_parent(b), dir * (s->repeats > 30 ? 10 : s->repeats > 10 ? 5 : 1), s->ctx);
		break;
	case LV_EVENT_SHORT_CLICKED:
		s->cb(lv_obj_get_parent(b), dir, s->ctx);
		break;
	default:
		break;
	}
}

static void spin_value(lv_event_t *e)
{
	struct spin *s = lv_event_get_user_data(e);

	s->cb(lv_obj_get_parent(lv_event_get_target_obj(e)), 0, s->ctx);
}

static void spin_free(lv_event_t *e)
{
	free(lv_event_get_user_data(e));
}

static lv_obj_t *spin_arrow(lv_obj_t *col, struct spin *s, const char *sym, int dir, int width)
{
	lv_obj_t *b = lv_button_create(col), *l = lv_label_create(b);

	lv_obj_set_size(b, width - 10, 40);
	lv_obj_set_style_radius(b, 12, 0);
	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_obj_set_style_bg_color(b, lv_color_hex(0x303030), 0);
	lv_obj_set_style_bg_color(b, app.accent, LV_STATE_PRESSED);
	lv_obj_set_user_data(b, (void *)(intptr_t)dir);
	lv_label_set_text(l, sym);
	lv_obj_set_style_text_font(l, app.font.icon, 0);
	lv_obj_center(l);
	lv_obj_add_event_cb(b, spin_button, LV_EVENT_PRESSED, s);
	lv_obj_add_event_cb(b, spin_button, LV_EVENT_SHORT_CLICKED, s);
	lv_obj_add_event_cb(b, spin_button, LV_EVENT_LONG_PRESSED_REPEAT, s);
	return b;
}

lv_obj_t *ui_spin(lv_obj_t *parent, int width, bool tappable, ui_spin_cb cb, void *ctx)
{
	struct spin *s = calloc(1, sizeof(*s));
	lv_obj_t *col = lv_obj_create(parent);

	s->cb = cb;
	s->ctx = ctx;
	lv_obj_remove_style_all(col);
	lv_obj_set_size(col, width, LV_SIZE_CONTENT);
	lv_obj_set_scrollable(col, false);
	lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(col, 6, 0);
	lv_obj_set_user_data(col, s);
	spin_arrow(col, s, LV_SYMBOL_PLUS, 1, width);
	s->value = ui_label(col, app.font.m, "");
	lv_obj_set_width(s->value, width);
	lv_obj_set_style_text_align(s->value, LV_TEXT_ALIGN_CENTER, 0);
	if (tappable) {
		lv_obj_set_clickable(s->value, true);
		lv_obj_set_style_text_color(s->value, app.accent, LV_STATE_PRESSED);
		lv_obj_add_event_cb(s->value, spin_value, LV_EVENT_SHORT_CLICKED, s);
	}
	spin_arrow(col, s, LV_SYMBOL_MINUS, -1, width);
	s->caption = ui_label(col, app.font.s, "");
	lv_obj_set_width(s->caption, width);
	lv_obj_set_style_text_align(s->caption, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(s->caption, lv_color_hex(0x9a9a9a), 0);
	lv_obj_add_event_cb(col, spin_free, LV_EVENT_DELETE, s);
	return col;
}

void ui_spin_set(lv_obj_t *spin, const char *value, const char *caption)
{
	struct spin *s = lv_obj_get_user_data(spin);

	lv_label_set_text(s->value, value);
	if (caption)
		lv_label_set_text(s->caption, caption);
}

static int days_in(int year, int mon)
{
	static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	int y = year + 1900;

	return d[mon] + (mon == 1 && ((y % 4 == 0 && y % 100) || y % 400 == 0));
}

static int wrap(int v, int lo, int hi)
{
	int n = hi - lo + 1;

	return lo + ((v - lo) % n + n) % n;
}

static void dt_show(struct modal *m)
{
	static const char *const caption[] = { "Year", "Month", "Day", "Hour", "Min" };
	struct tm *t = &m->tm;
	int v[] = { t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min };
	char buf[8];

	t->tm_mday = LV_MIN(t->tm_mday, days_in(t->tm_year, t->tm_mon));
	v[2] = t->tm_mday;
	for (int i = 0; i < 5; i++) {
		snprintf(buf, sizeof(buf), i ? "%02d" : "%d", v[i]);
		ui_spin_set(m->spin[i], buf, caption[i]);
	}
}

static void dt_spin(lv_obj_t *spin, int steps, void *ctx)
{
	struct modal *m = ctx;
	struct tm *t = &m->tm;

	if (spin == m->spin[0])
		t->tm_year = LV_CLAMP(YEAR_MIN, t->tm_year + steps, YEAR_MAX);
	else if (spin == m->spin[1])
		t->tm_mon = wrap(t->tm_mon + steps, 0, 11);
	else if (spin == m->spin[2])
		t->tm_mday = wrap(t->tm_mday + steps, 1, days_in(t->tm_year, t->tm_mon));
	else if (spin == m->spin[3])
		t->tm_hour = wrap(t->tm_hour + steps, 0, 23);
	else if (spin == m->spin[4])
		t->tm_min = wrap(t->tm_min + steps, 0, 59);
	dt_show(m);
}

static void dt_closed(struct modal *m, int result)
{
	m->tm.tm_sec = 0;
	m->tm.tm_isdst = -1;
	if (result == 1 && m->cb)
		((void (*)(time_t, void *))m->cb)(mktime(&m->tm), m->ctx);
}

void ui_datetime_input(const char *title, time_t t, void (*cb)(time_t t, void *ctx), void *ctx)
{
	struct modal *m = modal_new("datetime", title);
	lv_obj_t *row = lv_obj_create(m->root);

	m->cb = cb;
	m->ctx = ctx;
	m->on_close = dt_closed;
	localtime_r(&t, &m->tm);
	m->tm.tm_year = LV_CLAMP(YEAR_MIN, m->tm.tm_year, YEAR_MAX);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_scrollable(row, false);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, 4, 0);
	lv_obj_align(row, LV_ALIGN_CENTER, 0, -20);
	for (int i = 0; i < 5; i++)
		m->spin[i] = ui_spin(row, i ? 54 : 74, false, dt_spin, m);
	dt_show(m);
	two_buttons(m, "Cancel", "Set", 105, true);
}
