#include "ui.h"

#include <disc/settings.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Virtualised 3-column cover grid, the sibling of vlist: a scroller
 * with a spacer sized to the full grid and a small pool of cells that
 * are repositioned and refilled on scroll, so a library with thousands
 * of albums costs the same handful of objects as one with ten.
 *
 * Each row is narrowed to the round screen's chord at its centre, like
 * vlist rows: near the top and bottom edges the cells shrink towards
 * the middle instead of running off the glass. Cells whose thumbnail
 * has not landed yet show the cover placeholder and (re)request it;
 * thumbs_request() dedups against the cache and the fetch queue. */

#define COLS 3
#define CELL_W 116
#define IMG_PX 100
#define POOL_ROWS 4
#define TAIL_PAD 96

struct vg;

struct cell {
	lv_obj_t *obj, *img, *text, *sub;
	int idx, cw;
	uint32_t text_hash;
	const lv_image_dsc_t *dsc;
	bool owned;
	struct vg *vg;
};

struct vg {
	lv_obj_t *root, *scroller, *spacer, *empty;
	const struct vgrid_ops *ops;
	void *ctx;
	int count, pitch, last_prefetch;
	struct cell cells[POOL_ROWS * COLS];
	struct vg *next;
};

static struct vg *grids;

static struct vg *get(lv_obj_t *root)
{
	return lv_obj_get_user_data(root);
}

static int half_width_at(int screen_y)
{
	int dy = screen_y - SCR_R;

	if (dy <= -SCR_R || dy >= SCR_R)
		return 0;
	return (int)sqrtf((float)(SCR_R * SCR_R - dy * dy));
}

static uint32_t hash2(const char *a, const char *b)
{
	uint32_t h = 2166136261u;
	const char *s;

	for (s = a; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	h ^= 0x9e3779b9u;
	for (s = b; *s; s++)
		h = (h ^ (uint8_t)*s) * 16777619u;
	return h;
}

static void cell_release(struct cell *cell)
{
	if (cell->owned && cell->dsc)
		thumb_release(cell->dsc);
	cell->dsc = NULL;
	cell->owned = false;
}

static void cell_click(lv_event_t *e)
{
	struct cell *cell = lv_event_get_user_data(e);

	if (cell->idx >= 0 && cell->idx < cell->vg->count && cell->vg->ops->click)
		cell->vg->ops->click(cell->vg->ctx, cell->idx);
}

static void cell_hold(lv_event_t *e)
{
	struct cell *cell = lv_event_get_user_data(e);

	if (cell->idx >= 0 && cell->idx < cell->vg->count && cell->vg->ops->hold)
		cell->vg->ops->hold(cell->vg->ctx, cell->idx);
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *f)
{
	lv_obj_t *l = lv_label_create(parent);

	lv_obj_set_style_text_font(l, f, 0);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_label_set_text(l, "");
	lv_obj_set_width(l, LV_PCT(96));
	lv_obj_set_clickable(l, false);
	return l;
}

static void build_cell(struct vg *vg, struct cell *cell)
{
	int lh = lv_font_get_line_height(app.font.s);

	cell->vg = vg;
	cell->idx = -1;
	cell->obj = lv_obj_create(vg->scroller);
	lv_obj_remove_style_all(cell->obj);
	lv_obj_set_height(cell->obj, vg->pitch - 8);
	lv_obj_set_style_radius(cell->obj, 12, 0);
	lv_obj_set_style_bg_color(cell->obj, app.accent, LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(cell->obj, LV_OPA_40, LV_STATE_PRESSED);
	lv_obj_set_scrollable(cell->obj, false);
	lv_obj_add_event_cb(cell->obj, cell_click, LV_EVENT_SHORT_CLICKED, cell);
	lv_obj_add_event_cb(cell->obj, cell_hold, LV_EVENT_LONG_PRESSED, cell);
	cell->img = lv_image_create(cell->obj);
	lv_obj_set_clickable(cell->img, false);
	lv_obj_align(cell->img, LV_ALIGN_TOP_MID, 0, 4);
	cell->text = mk_label(cell->obj, app.font.s);
	lv_obj_set_height(cell->text, lh);
	lv_obj_align(cell->text, LV_ALIGN_BOTTOM_MID, 0, -(lh + 4));
	cell->sub = mk_label(cell->obj, app.font.s);
	lv_obj_set_height(cell->sub, lh);
	lv_obj_set_style_text_color(cell->sub, lv_color_hex(0x8a8a8a), 0);
	lv_obj_align(cell->sub, LV_ALIGN_BOTTOM_MID, 0, -4);
	lv_obj_set_hidden(cell->obj, true);
}

static void fill(struct vg *vg, struct cell *cell, int idx, int cw)
{
	struct vcell d = { 0 };
	const lv_image_dsc_t *got;
	bool miss;
	uint32_t h;
	int tw, sw;

	vg->ops->cell(vg->ctx, idx, &d);
	lv_obj_set_style_bg_color(cell->obj, app.accent, LV_STATE_PRESSED);
	h = hash2(d.text, d.sub);
	if (h != cell->text_hash) {
		cell->text_hash = h;
		lv_label_set_text(cell->text, d.text);
		lv_label_set_text(cell->sub, d.sub);
	}
	got = thumb_get(d.album, d.artist, &miss);
	if (!got) {
		thumbs_request(d.album, d.artist);
		got = cover_placeholder();
	}
	if (got != cell->dsc) {
		cell_release(cell);
		cell->dsc = got;
		cell->owned = got != cover_placeholder();
		lv_image_set_src(cell->img, got);
	} else if (cell->owned) {
		thumb_release(got); /* same cover: drop the extra pin from thumb_get() */
	}
	tw = cw - 16;
	if (tw > IMG_PX)
		tw = IMG_PX;
	if (tw < 48)
		tw = 48;
	sw = cell->dsc->header.w ? cell->dsc->header.w : 1;
	lv_image_set_scale(cell->img, 256 * tw / sw);
}

static void prefetch(struct vg *vg, int first_row)
{
	if (vg->last_prefetch == first_row)
		return;
	vg->last_prefetch = first_row;
	for (int row = first_row - 1; row < first_row + POOL_ROWS + 1; row++) {
		if (row < 0)
			continue;
		for (int col = 0; col < COLS; col++) {
			struct vcell d = { 0 };
			bool miss;
			int idx = row * COLS + col;

			if (idx < 0 || idx >= vg->count)
				continue;
			vg->ops->cell(vg->ctx, idx, &d);
			{
				const lv_image_dsc_t *t = thumb_get(d.album, d.artist, &miss);

				if (!t)
					thumbs_request(d.album, d.artist);
				else
					thumb_release(t);
			}
		}
	}
}

static void layout(struct vg *vg, bool force)
{
	lv_area_t c;
	int sy = lv_obj_get_scroll_y(vg->scroller), h, first_row;

	lv_obj_get_coords(vg->scroller, &c);
	h = lv_area_get_height(&c);
	first_row = sy / vg->pitch;
	if (first_row < 0)
		first_row = 0;
	for (int k = 0; k < POOL_ROWS; k++) {
		int row = first_row + k;
		int cy = c.y1 + row * vg->pitch - sy + vg->pitch / 2;
		int hw = half_width_at(cy) - 6;
		int cw = hw * 2 / COLS, x0;

		if (cw > CELL_W)
			cw = CELL_W;
		if (cw < 76)
			cw = 76;
		x0 = SCR_R - cw * COLS / 2 - c.x1;
		for (int col = 0; col < COLS; col++) {
			struct cell *cell = &vg->cells[k * COLS + col];
			int idx = row * COLS + col;

			if (idx >= vg->count || row * vg->pitch - sy > h) {
				cell_release(cell);
				cell->idx = -1;
				lv_obj_set_hidden(cell->obj, true);
				continue;
			}
			lv_obj_set_pos(cell->obj, x0 + col * cw, row * vg->pitch + 4);
			lv_obj_set_width(cell->obj, cw);
			lv_obj_set_hidden(cell->obj, false);
			if (force || cell->idx != idx || cell->cw != cw) {
				fill(vg, cell, idx, cw);
				cell->idx = idx;
				cell->cw = cw;
			}
		}
	}
	prefetch(vg, first_row);
}

static void on_scroll(lv_event_t *e)
{
	layout(lv_event_get_user_data(e), false);
}

static void on_delete(lv_event_t *e)
{
	struct vg *vg = lv_event_get_user_data(e);

	for (int i = 0; i < POOL_ROWS * COLS; i++)
		cell_release(&vg->cells[i]);
	for (struct vg **p = &grids; *p; p = &(*p)->next)
		if (*p == vg) {
			*p = vg->next;
			break;
		}
	free(vg);
}

lv_obj_t *vgrid_create(lv_obj_t *parent, const struct vgrid_ops *ops, void *ctx)
{
	struct vg *vg = calloc(1, sizeof(*vg));
	int lh = lv_font_get_line_height(app.font.s);

	vg->ops = ops;
	vg->ctx = ctx;
	vg->pitch = IMG_PX + 4 + lh + 2 + lh + 12;
	vg->last_prefetch = -1;
	vg->next = grids;
	grids = vg;
	vg->root = lv_obj_create(parent);
	lv_obj_remove_style_all(vg->root);
	lv_obj_set_scrollable(vg->root, false);
	lv_obj_set_user_data(vg->root, vg);
	lv_obj_add_event_cb(vg->root, on_delete, LV_EVENT_DELETE, vg);

	vg->scroller = lv_obj_create(vg->root);
	lv_obj_remove_style_all(vg->scroller);
	lv_obj_set_size(vg->scroller, LV_PCT(100), LV_PCT(100));
	lv_obj_set_scroll_dir(vg->scroller, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(vg->scroller, LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_event_cb(vg->scroller, on_scroll, LV_EVENT_SCROLL, vg);
	vg->spacer = lv_obj_create(vg->scroller);
	lv_obj_remove_style_all(vg->spacer);
	lv_obj_set_width(vg->spacer, 1);
	lv_obj_set_clickable(vg->spacer, false);
	for (int i = 0; i < POOL_ROWS * COLS; i++)
		build_cell(vg, &vg->cells[i]);

	vg->empty = ui_label(vg->root, app.font.m, "");
	lv_obj_set_style_text_color(vg->empty, lv_color_hex(0x8a8a8a), 0);
	lv_obj_align(vg->empty, LV_ALIGN_TOP_MID, 0, 60);
	lv_obj_set_hidden(vg->empty, true);
	return vg->root;
}

void vgrid_set_empty(lv_obj_t *root, const char *text)
{
	lv_label_set_text(get(root)->empty, text);
}

void vgrid_reload(lv_obj_t *root)
{
	struct vg *vg = get(root);
	int rows;

	vg->count = vg->ops->count(vg->ctx);
	rows = (vg->count + COLS - 1) / COLS;
	lv_obj_set_height(vg->spacer, rows * vg->pitch + TAIL_PAD);
	lv_obj_scroll_to_y(vg->scroller, 0, LV_ANIM_OFF);
	for (int i = 0; i < POOL_ROWS * COLS; i++) {
		cell_release(&vg->cells[i]);
		vg->cells[i].idx = -1;
		lv_obj_set_hidden(vg->cells[i].obj, true);
	}
	vg->last_prefetch = -1;
	lv_obj_set_hidden(vg->empty, vg->count > 0 || !lv_label_get_text(vg->empty)[0]);
	lv_obj_update_layout(root);
	layout(vg, true);
}

void vgrid_refresh(lv_obj_t *root)
{
	layout(get(root), true);
}

void vgrid_scroll_to(lv_obj_t *root, int idx, bool center)
{
	struct vg *vg = get(root);
	int h = lv_obj_get_height(vg->scroller), y = (idx / COLS) * vg->pitch;

	if (center)
		y -= h / 2 - vg->pitch / 2;
	if (y < 0)
		y = 0;
	lv_obj_update_layout(root);
	lv_obj_scroll_to_y(vg->scroller, y, LV_ANIM_OFF);
	layout(vg, false);
}

int vgrid_first(lv_obj_t *root)
{
	struct vg *vg = get(root);
	int f = (lv_obj_get_scroll_y(vg->scroller) / vg->pitch) * COLS;

	return f < 0 ? 0 : f;
}

int vgrid_cell_of(const lv_obj_t *obj)
{
	for (struct vg *vg = grids; vg; vg = vg->next)
		for (int i = 0; i < POOL_ROWS * COLS; i++)
			if (vg->cells[i].obj == obj)
				return vg->cells[i].idx;
	return -1;
}

bool vgrid_is_part(const lv_obj_t *obj)
{
	for (struct vg *vg = grids; vg; vg = vg->next)
		if (obj == vg->root || obj == vg->scroller || obj == vg->spacer)
			return true;
	return false;
}

void vgrid_accent_ready(void)
{
	for (struct vg *vg = grids; vg; vg = vg->next)
		if (lv_obj_is_visible(vg->root))
			layout(vg, true);
}

void vgrid_thumbs_ready(void)
{
	vgrid_accent_ready();
}
