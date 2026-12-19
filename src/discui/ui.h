#pragma once
#include "app.h"

#include <time.h>

#define HEADER_Y 30
#define CONTENT_Y 62
#define ROW_H 48
#define ROW_PITCH 52
#ifndef DISCFW_REPO
#define DISCFW_REPO "github.com/olegantonyan/discfw"
#endif

struct screen_ops {
	const char *name;
	lv_obj_t *(*create)(void *arg);
	bool (*back)(lv_obj_t *scr);
	void (*shown)(lv_obj_t *scr);
	const char *(*describe)(lv_obj_t *scr, int *depth);
};

void nav_start(void);
void nav_push(const struct screen_ops *ops, void *arg);
void nav_open(const struct screen_ops *ops, void *arg);
void nav_back_or_push(const struct screen_ops *ops);
bool nav_back(void);
void nav_home(void);
const struct screen_ops *nav_top(void);
const char *nav_describe(char *buf, size_t len);
const char *nav_view(int *level);
bool nav_goto_name(const char *name);
bool np_continue(bool current);

lv_obj_t *ui_screen(const char *title, lv_obj_t **title_label);
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, const char *text);
lv_obj_t *ui_round_button(lv_obj_t *parent, const char *sym, int size, lv_event_cb_t cb, void *ud);
lv_obj_t *ui_text_button(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *ud);
void ui_toast(const char *text);
void ui_busy(const char *text);
void ui_volume_overlay(void);
const char *ui_out_symbol(void);
void ui_shutdown_overlay(bool reboot);
void lowbat_update(void);
void ota_overlay_update(void);
lv_obj_t *ui_fullscreen_overlay(void);

typedef void (*ui_pick_cb)(int idx, void *ctx);
void ui_menu(const char *title, const char *const *items, int n, ui_pick_cb cb, void *ctx);
void ui_pick(const char *title, const char *const *items, int n, int selected, ui_pick_cb cb, void *ctx);
void ui_pick_swatches(const char *title, const char *const *items, const lv_color_t *swatches, int n, int selected, ui_pick_cb cb, void *ctx);
void ui_confirm(const char *text, const char *yes, void (*cb)(void *ctx), void *ctx);
void ui_choice(const char *text, const char *a, const char *b, ui_pick_cb cb, void *ctx);
void ui_confirm_more(const char *text, const char *yes, const char *more, ui_pick_cb cb, void *ctx);
void ui_text_input(const char *title, const char *initial, bool secret, void (*cb)(const char *text, void *ctx), void *ctx);
void ui_number_input(const char *title, int val, int min, int max, int step, const char *unit, void (*cb)(int v, void *ctx), void *ctx);
void ui_datetime_input(const char *title, time_t t, void (*cb)(time_t t, void *ctx), void *ctx);
void ui_info(const char *title, const char *text);
lv_obj_t *ui_text_box(lv_obj_t *parent);

typedef void (*ui_spin_cb)(lv_obj_t *spin, int steps, void *ctx);
lv_obj_t *ui_spin(lv_obj_t *parent, int width, bool tappable, ui_spin_cb cb, void *ctx);
void ui_spin_set(lv_obj_t *spin, const char *value, const char *caption);
bool ui_modal_active(void);
lv_obj_t *ui_modal_top(const char **kind, const char **title);
bool ui_is_modal_root(const lv_obj_t *obj);
bool ui_modal_type(const char *text);
bool ui_text_key(uint32_t c);
const char *ui_toast_text(void);
unsigned ui_toast_count(void);
bool ui_modal_close(void);
void ui_modal_close_all(void);

struct vrow {
	const char *icon;
	char text[256];
	char sub[160];
	char right[32];
	bool active, dim, header, swatch, disabled;
	lv_color_t swatch_color;
};

struct vlist_ops {
	int (*count)(void *ctx);
	void (*row)(void *ctx, int idx, struct vrow *r);
	void (*click)(void *ctx, int idx);
	void (*hold)(void *ctx, int idx);
	uint32_t (*letter)(void *ctx, int idx);
};

lv_obj_t *vlist_create(lv_obj_t *parent, const struct vlist_ops *ops, void *ctx);
void vlist_reload(lv_obj_t *vl);
void vlist_set_empty(lv_obj_t *vl, const char *text);
void vlist_refresh(lv_obj_t *vl);
void vlist_scroll_to(lv_obj_t *vl, int idx, bool center);
int vlist_first(lv_obj_t *vl);
int vlist_count(lv_obj_t *vl);
lv_obj_t *vlist_top(void);
void vlist_get_row(lv_obj_t *vl, int idx, struct vrow *r);
bool vlist_has_hold(lv_obj_t *vl);
lv_obj_t *vlist_row_obj(lv_obj_t *vl, int idx);
int vlist_row_of(const lv_obj_t *obj);
bool vlist_is_part(const lv_obj_t *obj);

struct vcell {
	char text[160], sub[128];
	char album[256], artist[256];
};

struct vgrid_ops {
	int (*count)(void *ctx);
	void (*cell)(void *ctx, int idx, struct vcell *c);
	void (*click)(void *ctx, int idx);
	void (*hold)(void *ctx, int idx);
};

lv_obj_t *vgrid_create(lv_obj_t *parent, const struct vgrid_ops *ops, void *ctx);
void vgrid_reload(lv_obj_t *root);
void vgrid_refresh(lv_obj_t *root);
void vgrid_scroll_to(lv_obj_t *root, int idx, bool center);
int vgrid_first(lv_obj_t *root);
void vgrid_set_empty(lv_obj_t *root, const char *text);
int vgrid_cell_of(const lv_obj_t *obj);
bool vgrid_is_part(const lv_obj_t *obj);
/* Called by thumbs_poll() after a thumbnail lands in the cache. */
void vgrid_thumbs_ready(void);
/* Re-render visible grids after the effective accent changed. */
void vgrid_accent_ready(void);

lv_obj_t *cflow_create(lv_obj_t *parent, const struct vgrid_ops *ops, void *ctx);
void cflow_reload(lv_obj_t *root);
void cflow_refresh(lv_obj_t *root);
void cflow_scroll_to(lv_obj_t *root, int idx, bool center);
int cflow_first(lv_obj_t *root);
void cflow_set_empty(lv_obj_t *root, const char *text);
int cflow_cell_of(const lv_obj_t *obj);
bool cflow_is_part(const lv_obj_t *obj);
/* Called by thumbs_poll() after a thumbnail lands in the cache. */
void cflow_thumbs_ready(void);

void thumbs_init(void);
void thumbs_poll(void);
/* Cached album thumbnail. Returns NULL while loading (miss=false) or when
   the album has no cover (miss=true). A returned descriptor is pinned
   until thumb_release(). */
const lv_image_dsc_t *thumb_get(const char *album, const char *artist, bool *miss);
void thumb_release(const lv_image_dsc_t *dsc);
/* Queue a thumbnail fetch (disk cache, then folder/embedded art) if needed. */
void thumbs_request(const char *album, const char *artist);
/* Queued + in-flight resolves (for loading indicators). */
int thumbs_pending(void);
/* Drop all cached tiles (RAM + disk); safe while cells display them. */
void thumbs_clear(void);
void thumbs_cache_info(char *buf, size_t len);

void shade_drag(int dy, bool released);
void shade_lift(int dy, bool released);
bool shade_is_open(void);
void shade_close(void);
void lock_update(void);
int lock_cover_px(int *y);
void lock_init(void);
void shade_init(void);
void status_set_visible(bool on);
void status_refresh(void);

void state_load(void);
void state_save(void);
void state_reset(void);
const char *state_get(const char *k);
int state_get_int(const char *k, int def);
void state_set(const char *k, const char *v);
void state_set_int(const char *k, int v);

void cover_init(void);
void through_init(void);
void plimport_init(void);
void plimport_poll(void);
void plimport_ask(const char *path);
void plimport_file(const char *path, bool open);
int plimport_busy(void);
void cover_poll(void);
void cover_request(const char *uri);
const lv_image_dsc_t *cover_current(void);
/* Dominant colour of the current cover (for the "Auto (cover)" accent); false if none. */
bool cover_dominant(lv_color_t *out);
/* Decode a cover image to a square ARGB8888 buffer of px pixels (worker threads; NULL on failure). */
uint8_t *cover_decode_px(const uint8_t *data, size_t len, int px);
/* Best cover image file in a directory (front/folder/cover...), malloc'ed path or NULL. */
char *cover_folder_picture(const char *dir);
const lv_image_dsc_t *cover_placeholder(void);
const lv_image_dsc_t *vinyl_disc(void);
const lv_image_dsc_t *vinyl_label(void);

struct lyr_found;
void lyrics_init(void);
void lyrics_poll(void);
void lyrics_request(const struct song *s);
void lyrics_invalidate(void);
const struct lyr_found *lyrics_current(void);
bool lyrics_pending(void);
int lyrics_lookup_ms(void);
void coverview_open(int page);
int coverview_page(void);
int coverview_line(void);
lv_obj_t *ui_modal(void (*closed)(void *ctx), void *ctx);

extern const struct screen_ops scr_home, scr_folders, scr_np, scr_queue, scr_playlists, scr_playlist, scr_library,
	scr_settings, scr_settings_page, scr_wifi, scr_bt, scr_mode, scr_eq, scr_eq_presets, scr_eq_edit, scr_eq_param,
	scr_eq_filter, scr_credits, scr_changelog;

struct eq_preset;
void eq_open_editor(const char *id);
void eq_open_view(const char *id);
void eq_open_new(const char *id, const struct eq_preset *p);
void eq_unique_name(const char *base, char *out, size_t len);
const char *eq_active_summary(char *buf, size_t len);

void folders_open_at(const char *path, const char *select_name);
void folders_open_uri(const char *uri);
void playlist_add_uris(char *const *uris, int n, const char *suggest);
void settings_open_page(const char *page);
const char *settings_page_id(void);
const char *profile_label(const char *profile);
int about_entries(const char *which);
void about_qr(void);
_Noreturn void ui_restart(void);
const char *fmt_time(char *buf, size_t len, unsigned ms);
