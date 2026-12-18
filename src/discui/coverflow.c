#include "ui.h"

#include <disc/settings.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Horizontal coverflow, the third albums view: a strip of covers where
 * the centred album shows full-size and its neighbours shrink and fade
 * with distance. A pool of seven cells is repositioned on scroll like
 * vlist rows, so thousands of albums cost the same handful of objects.
 * Tapping the centred cover opens it; tapping a side cover centres it.
 * Thumbnails come from the same thumbs pipeline as the wall. */

#define CF_IMG 176
#define CF_STEP 132
#define CF_POOL 7

struct cf;

struct cfcell {
	lv_obj_t *obj, *img;
	int idx;
	const lv_image_dsc_t *dsc;
	bool owned;
	struct cf *cf;
};

struct cf {
	lv_obj_t *root, *scroller, *spacer, *empty, *caption_t, *caption_s, *load;
	const struct vgrid_ops *ops;
	void *ctx;
	int count, last_center, last_prefetch;
	struct cfcell cells[CF_POOL];
	struct cf *next;
};

static struct cf *flows;

static struct cf *get(lv_obj_t *root)
{
	return lv_obj_get_user_data(root);
}

/* The centred caption is the "active" item, like vlist's marquee rule. */
static lv_label_long_mode_t cap_mode(void)
{
	return !strcmp(set_get("ui.marquee"), "off") ? LV_LABEL_LONG_MODE_DOTS : LV_LABEL_LONG_MODE_SCROLL_CIRCULAR;
}

static int center_idx(struct cf *cf)
{
	int i = (lv_obj_get_scroll_x(cf->scroller) + CF_STEP / 2) / CF_STEP;

	if (i < 0)
		i = 0;
	if (cf->count && i >= cf->count)
		i = cf->count - 1;
	return i;
}

static void cell_release(struct cfcell *cell)
{
	if (cell->owned && cell->dsc)
		thumb_release(cell->dsc);
	cell->dsc = NULL;
	cell->owned = false;
}

static void scroll_to_idx(struct cf *cf, int idx);

static void cell_click(lv_event_t *e)
{
	struct cfcell *cell = lv_event_get_user_data(e);

	if (cell->idx < 0 || cell->idx >= cell->cf->count || !cell->cf->ops->click)
		return;
	if (cell->idx == center_idx(cell->cf))
		cell->cf->ops->click(cell->cf->ctx, cell->idx);
	else
		scroll_to_idx(cell->cf, cell->idx);
}

static void cell_hold(lv_event_t *e)
{
	struct cfcell *cell = lv_event_get_user_data(e);

	if (cell->idx >= 0 && cell->idx < cell->cf->count && cell->cf->ops->hold)
		cell->cf->ops->hold(cell->cf->ctx, cell->idx);
}

static void build_cell(struct cf *cf, struct cfcell *cell)
{
	cell->cf = cf;
	cell->idx = -1;
	cell->obj = lv_obj_create(cf->scroller);
	lv_obj_remove_style_all(cell->obj);
	lv_obj_set_size(cell->obj, CF_IMG, CF_IMG);
	lv_obj_set_style_radius(cell->obj, 12, 0);
	lv_obj_set_style_bg_color(cell->obj, app.accent, LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(cell->obj, LV_OPA_40, LV_STATE_PRESSED);
	lv_obj_set_scrollable(cell->obj, false);
	lv_obj_add_event_cb(cell->obj, cell_click, LV_EVENT_SHORT_CLICKED, cell);
	lv_obj_add_event_cb(cell->obj, cell_hold, LV_EVENT_LONG_PRESSED, cell);
	cell->img = lv_image_create(cell->obj);
	lv_obj_set_clickable(cell->img, false);
	lv_obj_set_style_radius(cell->img, 8, 0);
	lv_obj_set_style_clip_corner(cell->img, true, 0);
	lv_obj_align(cell->img, LV_ALIGN_CENTER, 0, 0);
	lv_obj_set_hidden(cell->obj, true);
}

static void fill(struct cf *cf, struct cfcell *cell, int idx)
{
	struct vcell d = { 0 };
	const lv_image_dsc_t *got;
	bool miss;

	cf->ops->cell(cf->ctx, idx, &d);
	got = thumb_get(d.album, d.artist, &miss);
	if (!got) {
		thumbs_request(d.album, d.artist);
		got = vinyl_disc(); /* no cover (yet): show a disc, not a grey box */
	}
	if (got != cell->dsc) {
		cell_release(cell);
		cell->dsc = got;
		cell->owned = got != vinyl_disc();
		lv_image_set_src(cell->img, got);
		lv_image_set_pivot(cell->img, got->header.w / 2, got->header.h / 2);
	} else if (cell->owned) {
		thumb_release(got); /* same cover: drop the extra pin from thumb_get() */
	}
}

static void prefetch(struct cf *cf, int center)
{
	if (cf->last_prefetch == center)
		return;
	cf->last_prefetch = center;
	for (int idx = center - 4; idx <= center + 4; idx++) {
		struct vcell d = { 0 };
		bool miss;
		const lv_image_dsc_t *t;

		if (idx < 0 || idx >= cf->count)
			continue;
		cf->ops->cell(cf->ctx, idx, &d);
		t = thumb_get(d.album, d.artist, &miss);
		if (!t)
			thumbs_request(d.album, d.artist);
		else
			thumb_release(t);
	}
}

static void layout(struct cf *cf, bool force)
{
	lv_area_t c;
	int vw, sx, center, cy;
	struct cfcell *ccell = NULL;

	lv_obj_get_coords(cf->scroller, &c);
	vw = lv_area_get_width(&c);
	sx = lv_obj_get_scroll_x(cf->scroller);
	center = center_idx(cf);
	/* Centre the selected cover on the screen itself (the strip starts
	   at CONTENT_Y, so the scroller's own centre sits too low), nudged
	   up so the caption hugs the cover instead of floating below it. */
	cy = SCR_H / 2 - CONTENT_Y - CF_IMG / 2 - 20;
	if (cy < 0)
		cy = 0;
	for (int k = 0; k < CF_POOL; k++) {
		int idx = center - 3 + k;
		struct cfcell *cell = &cf->cells[((idx % CF_POOL) + CF_POOL) % CF_POOL];
		float d, s;
		int sw, opa;

		if (idx < 0 || idx >= cf->count) {
			cell_release(cell);
			cell->idx = -1;
			lv_obj_set_hidden(cell->obj, true);
			continue;
		}
		/* Straight strip: rotating/dropping side covers made scrolling
		   jank (per-frame matrix resampling of 176 px images), so sizes
		   and positions stay axis-aligned like a plain coverflow. */
		lv_obj_set_pos(cell->obj, vw / 2 + idx * CF_STEP - CF_IMG / 2, cy);
		lv_obj_set_hidden(cell->obj, false);
		if (force || cell->idx != idx) {
			fill(cf, cell, idx);
			cell->idx = idx;
		}
		d = fabsf((float)sx / CF_STEP - (float)idx);
		s = d <= 1 ? 1.0f - 0.28f * d : d <= 2 ? 0.72f - 0.20f * (d - 1) : 0.52f - 0.12f * (d - 2);
		if (s < 0.30f)
			s = 0.30f;
		sw = cell->dsc && cell->dsc->header.w ? cell->dsc->header.w : 1;
		lv_image_set_scale(cell->img, (int)(256.0f * CF_IMG * s / sw));
		opa = 255 - (int)(d * 70.0f);
		if (opa < 70)
			opa = 70;
		lv_obj_set_style_opa(cell->obj, opa, 0);
		if (idx == center)
			ccell = cell;
	}
	if (ccell)
		lv_obj_move_foreground(ccell->obj);
	/* Caption just under the strip, where the round screen is still wide. */
	lv_obj_align(cf->caption_t, LV_ALIGN_TOP_MID, 0, cy + CF_IMG + 14);
	lv_obj_align(cf->caption_s, LV_ALIGN_TOP_MID, 0, cy + CF_IMG + 14 + lv_font_get_line_height(app.font.m) + 4);
	if (force || center != cf->last_center) {
		struct vcell d = { 0 };

		cf->last_center = center;
		if (cf->count > 0) {
			cf->ops->cell(cf->ctx, center, &d);
			lv_label_set_long_mode(cf->caption_t, cap_mode());
			lv_label_set_text(cf->caption_t, d.text);
			lv_label_set_text(cf->caption_s, d.sub);
		}
	}
	lv_obj_set_hidden(cf->caption_t, cf->count == 0);
	lv_obj_set_hidden(cf->caption_s, cf->count == 0);
	prefetch(cf, center);
	lv_obj_set_hidden(cf->load, thumbs_pending() == 0);
}

static void on_scroll(lv_event_t *e)
{
	layout(lv_event_get_user_data(e), false);
}

static void on_delete(lv_event_t *e)
{
	struct cf *cf = lv_event_get_user_data(e);

	for (int i = 0; i < CF_POOL; i++)
		cell_release(&cf->cells[i]);
	for (struct cf **p = &flows; *p; p = &(*p)->next)
		if (*p == cf) {
			*p = cf->next;
			break;
		}
	free(cf);
}

lv_obj_t *cflow_create(lv_obj_t *parent, const struct vgrid_ops *ops, void *ctx)
{
	struct cf *cf = calloc(1, sizeof(*cf));

	cf->ops = ops;
	cf->ctx = ctx;
	cf->last_center = -1;
	cf->last_prefetch = -1;
	cf->next = flows;
	flows = cf;
	cf->root = lv_obj_create(parent);
	lv_obj_remove_style_all(cf->root);
	lv_obj_set_scrollable(cf->root, false);
	lv_obj_set_user_data(cf->root, cf);
	lv_obj_add_event_cb(cf->root, on_delete, LV_EVENT_DELETE, cf);

	cf->scroller = lv_obj_create(cf->root);
	lv_obj_remove_style_all(cf->scroller);
	lv_obj_set_size(cf->scroller, LV_PCT(100), LV_PCT(100));
	lv_obj_set_scroll_dir(cf->scroller, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(cf->scroller, LV_SCROLLBAR_MODE_OFF);
	lv_obj_add_event_cb(cf->scroller, on_scroll, LV_EVENT_SCROLL, cf);
	cf->spacer = lv_obj_create(cf->scroller);
	lv_obj_remove_style_all(cf->spacer);
	lv_obj_set_height(cf->spacer, 1);
	lv_obj_set_clickable(cf->spacer, false);
	for (int i = 0; i < CF_POOL; i++)
		build_cell(cf, &cf->cells[i]);

	cf->caption_t = ui_label(cf->root, app.font.m, "");
	lv_obj_set_size(cf->caption_t, 240, lv_font_get_line_height(app.font.m));
	lv_obj_set_style_text_align(cf->caption_t, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(cf->caption_t, LV_LABEL_LONG_MODE_DOTS);
	cf->caption_s = ui_label(cf->root, app.font.s, "");
	lv_obj_set_size(cf->caption_s, 240, lv_font_get_line_height(app.font.s));
	lv_obj_set_style_text_align(cf->caption_s, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_long_mode(cf->caption_s, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_color(cf->caption_s, lv_color_hex(0x8a8a8a), 0);
	lv_obj_set_hidden(cf->caption_t, true);
	lv_obj_set_hidden(cf->caption_s, true);

	cf->empty = ui_label(cf->root, app.font.m, "");
	lv_obj_set_style_text_color(cf->empty, lv_color_hex(0x8a8a8a), 0);
	lv_obj_align(cf->empty, LV_ALIGN_TOP_MID, 0, 60);
	lv_obj_set_hidden(cf->empty, true);

	cf->load = ui_label(cf->root, app.font.s, "Loading covers…");
	lv_obj_set_width(cf->load, 150);
	lv_obj_set_style_text_align(cf->load, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(cf->load, lv_color_hex(0xb0b0b0), 0);
	lv_obj_set_style_bg_color(cf->load, lv_color_hex(0x303030), 0);
	lv_obj_set_style_bg_opa(cf->load, LV_OPA_80, 0);
	lv_obj_set_style_radius(cf->load, 12, 0);
	lv_obj_set_style_pad_ver(cf->load, 5, 0);
	lv_obj_align(cf->load, LV_ALIGN_TOP_MID, 0, 8);
	lv_obj_set_hidden(cf->load, true);
	return cf->root;
}

void cflow_set_empty(lv_obj_t *root, const char *text)
{
	lv_label_set_text(get(root)->empty, text);
}

void cflow_reload(lv_obj_t *root)
{
	struct cf *cf = get(root);
	int vw;

	lv_obj_update_layout(root);
	vw = lv_obj_get_width(cf->scroller);
	cf->count = cf->ops->count(cf->ctx);
	lv_obj_set_width(cf->spacer, cf->count > 0 ? (cf->count - 1) * CF_STEP + vw : vw);
	lv_obj_scroll_to_x(cf->scroller, 0, LV_ANIM_OFF);
	for (int i = 0; i < CF_POOL; i++) {
		cell_release(&cf->cells[i]);
		cf->cells[i].idx = -1;
		lv_obj_set_hidden(cf->cells[i].obj, true);
	}
	cf->last_center = -1;
	cf->last_prefetch = -1;
	lv_obj_set_hidden(cf->empty, cf->count > 0 || !lv_label_get_text(cf->empty)[0]);
	layout(cf, true);
}

void cflow_refresh(lv_obj_t *root)
{
	layout(get(root), true);
}

void cflow_thumbs_ready(void)
{
	for (struct cf *cf = flows; cf; cf = cf->next)
		if (lv_obj_is_visible(cf->root))
			layout(cf, true);
}

static void scroll_to_idx(struct cf *cf, int idx)
{
	if (idx < 0)
		idx = 0;
	if (cf->count && idx >= cf->count)
		idx = cf->count - 1;
	lv_obj_scroll_to_x(cf->scroller, idx * CF_STEP, app.host ? LV_ANIM_OFF : LV_ANIM_ON);
	layout(cf, false);
}

void cflow_scroll_to(lv_obj_t *root, int idx, bool center)
{
	(void)center; /* coverflow always centres the target */
	scroll_to_idx(get(root), idx);
}

int cflow_first(lv_obj_t *root)
{
	return center_idx(get(root));
}

int cflow_cell_of(const lv_obj_t *obj)
{
	for (struct cf *cf = flows; cf; cf = cf->next)
		for (int i = 0; i < CF_POOL; i++)
			if (cf->cells[i].obj == obj)
				return cf->cells[i].idx;
	return -1;
}

bool cflow_is_part(const lv_obj_t *obj)
{
	for (struct cf *cf = flows; cf; cf = cf->next)
		if (obj == cf->root || obj == cf->scroller || obj == cf->spacer)
			return true;
	return false;
}
