#include "mpdc.h"
#include "ui.h"

#include <disc/conn.h>
#include <disc/paths.h>
#include <dirent.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <jpeglib.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Album cover thumbnails for the library wall view.
 *
 * Disk hits are served synchronously from thumb_get(); one worker
 * thread resolves the rest, in this order: the on-disk JPEG cache
 * (data dir "thumbs", capped), the best folder picture, then embedded
 * art via MPD. Albums with no cover get an empty
 * cache file so scrolling past them stays free. RAM holds a small LRU
 * of decoded tiles; entries handed to a widget stay pinned (refcounted)
 * until released, so eviction can never free a displayed image.
 *
 * Battery rules, as everywhere in discui: nothing runs while the screen
 * is off (requests are dropped, the worker sleeps), the queue is bounded
 * and the disk cache never grows past DISK_MAX files. */

#define THUMB_PX 132
#define RAM_N 48
#define DISK_MAX 2000
#define DISK_MAX_BYTES (32 << 20)
#define JOBS 24
#define MAX_FILE (12 << 20)
#define CHUNK (1 << 20)

struct tentry {
	uint32_t hash;
	char *key;
	lv_image_dsc_t dsc;
	uint8_t *buf;
	unsigned age, refs;
	bool miss, stale;
};

struct job {
	uint32_t hash;
	char key[512], album[256], artist[256];
};

static struct tentry ram[RAM_N];
static unsigned rage;
static struct job jobs[JOBS];
static int jhead, jcount;
static char *done_key, *mpd_sock;
static uint8_t *done_buf;
static uint32_t done_hash;
static bool done_miss, done, busy;

static pthread_t thread;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

static uint32_t hash_str(const char *s)
{
	uint32_t h = 2166136261u;

	while (*s)
		h = (h ^ (uint8_t)*s++) * 16777619u;
	return h;
}

static void make_key(char *out, size_t len, const char *album, const char *artist)
{
	snprintf(out, len, "%s\x1f%s", artist, album);
}

static const char *thumbs_dir(void)
{
	return disc_data_path("thumbs");
}

static void disk_path(uint32_t hash, char *out, size_t len)
{
	snprintf(out, len, "%s/%08x.raw", thumbs_dir(), hash);
}

static void dsc_init(lv_image_dsc_t *d, uint8_t *buf, int w, int h)
{
	memset(d, 0, sizeof(*d));
	d->header.magic = LV_IMAGE_HEADER_MAGIC;
	d->header.cf = LV_COLOR_FORMAT_ARGB8888;
	d->header.w = w;
	d->header.h = h;
	d->header.stride = w * 4;
	d->data_size = w * h * 4;
	d->data = buf;
}

struct dent {
	char *name;
	time_t mt;
	off_t size;
};

static int cmp_dent(const void *a, const void *b)
{
	time_t x = ((const struct dent *)a)->mt, y = ((const struct dent *)b)->mt;

	return x < y ? -1 : x > y;
}

/* Keep the disk cache bounded: drop oldest tiles past DISK_MAX files
   or DISK_MAX_BYTES total. /usr/data is a small partition that also
   holds settings, so the byte cap matters more than the count. */
static void sweep(void)
{
	struct dent *v = NULL;
	int n = 0, cap = 0;
	off_t total = 0;
	DIR *d = opendir(thumbs_dir());
	struct dirent *e;
	char full[512];

	if (!d)
		return;
	while ((e = readdir(d))) {
		struct stat st;
		size_t ln = strlen(e->d_name);

		if (ln < 5 || strcmp(e->d_name + ln - 4, ".raw"))
			continue;
		snprintf(full, sizeof(full), "%s/%s", thumbs_dir(), e->d_name);
		if (stat(full, &st))
			continue;
		if (n == cap) {
			cap = cap ? cap * 2 : 256;
			v = realloc(v, cap * sizeof(*v));
			if (!v)
				break;
		}
		v[n].name = strdup(e->d_name);
		v[n].mt = st.st_mtime;
		v[n].size = st.st_size;
		total += st.st_size;
		n++;
	}
	closedir(d);
	if (v && (n > DISK_MAX || total > DISK_MAX_BYTES)) {
		qsort(v, n, sizeof(*v), cmp_dent);
		for (int i = 0; i < n && (n - i > DISK_MAX || total > DISK_MAX_BYTES); i++) {
			snprintf(full, sizeof(full), "%s/%s", thumbs_dir(), v[i].name);
			if (!unlink(full))
				total -= v[i].size;
		}
	}
	for (int i = 0; i < n; i++)
		free(v[i].name);
	free(v);
}

struct jerr {
	struct jpeg_error_mgr pub;
	jmp_buf jb;
};

static void jpeg_fail(j_common_ptr c)
{
	longjmp(((struct jerr *)c->err)->jb, 1);
}

/* JPEG-encode a decoded THUMB_PX buffer (bytes B,G,R,A) for the disk
   cache: ~13 KB instead of the 69 KB raw tile, which matters on the
   67 MB /usr/data partition. Returns malloc'ed bytes or NULL. */
static uint8_t *encode_jpeg(const uint8_t *argb, size_t *len)
{
	struct jpeg_compress_struct ci;
	struct jerr je;
	unsigned char *out = NULL;
	unsigned long outlen = 0;
	uint8_t *rgb;

	rgb = malloc((size_t)THUMB_PX * THUMB_PX * 3);
	if (!rgb)
		return NULL;
	for (int i = 0; i < THUMB_PX * THUMB_PX; i++) {
		rgb[i * 3 + 0] = argb[i * 4 + 2];
		rgb[i * 3 + 1] = argb[i * 4 + 1];
		rgb[i * 3 + 2] = argb[i * 4 + 0];
	}
	ci.err = jpeg_std_error(&je.pub);
	je.pub.error_exit = jpeg_fail;
	if (setjmp(je.jb)) {
		jpeg_destroy_compress(&ci);
		free(rgb);
		free(out);
		return NULL;
	}
	jpeg_create_compress(&ci);
	jpeg_mem_dest(&ci, &out, &outlen);
	ci.image_width = THUMB_PX;
	ci.image_height = THUMB_PX;
	ci.input_components = 3;
	ci.in_color_space = JCS_RGB;
	jpeg_set_defaults(&ci);
	jpeg_set_quality(&ci, 82, TRUE);
	jpeg_start_compress(&ci, TRUE);
	while (ci.next_scanline < ci.image_height) {
		JSAMPROW row = rgb + (size_t)ci.next_scanline * THUMB_PX * 3;

		jpeg_write_scanlines(&ci, &row, 1);
	}
	jpeg_finish_compress(&ci);
	jpeg_destroy_compress(&ci);
	free(rgb);
	*len = outlen;
	return out;
}

static void write_disk(uint32_t hash, const uint8_t *buf, size_t len)
{
	static unsigned writes;
	char path[512];
	FILE *f;
	uint8_t *enc = NULL;
	size_t enc_len = 0;

	disk_path(hash, path, sizeof(path));
	if (len) {
		enc = encode_jpeg(buf, &enc_len);
		if (!enc)
			return;
	}
	f = fopen(path, "wb");
	if (!f) {
		free(enc);
		return;
	}
	if (enc_len)
		fwrite(enc, 1, enc_len, f);
	fclose(f);
	free(enc);
	/* Sweeping stats every cached file; do it occasionally, not per write. */
	if (len && ++writes % 32 == 0)
		sweep();
}

static uint8_t *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	uint8_t *buf = NULL;
	long n;

	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && n < MAX_FILE && fseek(f, 0, SEEK_SET) == 0) {
		buf = malloc(n);
		if (buf && fread(buf, 1, n, f) != (size_t)n) {
			free(buf);
			buf = NULL;
		}
		*len = n;
	}
	fclose(f);
	return buf;
}

static struct mpd_connection *conn_ensure(struct mpd_connection *c)
{
	if (c)
		return c;
	c = mpd_connection_new(mpd_sock, 0, 5000);
	if (c && (mpd_connection_get_error(c) != MPD_ERROR_SUCCESS || !mpd_run_binarylimit(c, CHUNK))) {
		mpd_connection_free(c);
		return NULL;
	}
	return c;
}

/* Songs of an album via tag constraints (raw values, no expression
   quoting to get wrong for names with quotes or apostrophes). With
   artist == NULL, matches on album alone. Collects up to max URIs. */
static int search_collect(struct mpd_connection **cp, const char *album, const char *artist, char **uris, int max)
{
	struct mpd_connection *c;
	struct mpd_song *s;
	int n = 0;

	*cp = conn_ensure(*cp);
	c = *cp;
	if (!c)
		return 0;
	if (!mpd_search_db_songs(c, true) || !mpd_search_add_tag_constraint(c, MPD_OPERATOR_DEFAULT, MPD_TAG_ALBUM, album) ||
	    (artist && artist[0] &&
	     !mpd_search_add_tag_constraint(c, MPD_OPERATOR_DEFAULT, MPD_TAG_ALBUM_ARTIST, artist)) ||
	    !mpd_search_add_window(c, 0, max) || !mpd_search_commit(c)) {
		mpd_connection_free(c);
		*cp = NULL;
		return 0;
	}
	while ((s = mpd_recv_song(c))) {
		const char *u = mpd_song_get_uri(s);

		if (u && n < max)
			uris[n++] = strdup(u);
		mpd_song_free(s);
	}
	mpd_response_finish(c);
	if (mpd_connection_get_error(c) != MPD_ERROR_SUCCESS && !mpd_connection_clear_error(c)) {
		mpd_connection_free(c);
		*cp = NULL;
	}
	return n;
}

/* Candidate songs whose cover art to try, first with the exact
   album+artist, then (no artist tag, or mismatch on compilations)
   with the album alone. */
static int find_uris(struct mpd_connection **cp, const char *album, const char *artist, char **uris, int max)
{
	int n = 0;

	if (artist[0])
		n = search_collect(cp, album, artist, uris, max);
	if (!n)
		n = search_collect(cp, album, NULL, uris, max);
	return n;
}

static uint8_t *embedded(struct mpd_connection **cp, const char *uri, size_t *len)
{
	uint8_t *buf = NULL;
	size_t n = 0;
	int r;
	struct mpd_connection *c;

	*cp = conn_ensure(*cp);
	c = *cp;
	if (!c)
		return NULL;
	for (;;) {
		uint8_t *nb = realloc(buf, n + CHUNK);

		if (!nb)
			break;
		buf = nb;
		r = mpd_run_readpicture(c, uri, n, buf + n, CHUNK);
		if (r <= 0)
			break;
		n += r;
		if (n >= MAX_FILE)
			break;
	}
	if (mpd_connection_get_error(c) != MPD_ERROR_SUCCESS && !mpd_connection_clear_error(c)) {
		mpd_connection_free(c);
		*cp = NULL;
	}
	if (!n) {
		free(buf);
		return NULL;
	}
	*len = n;
	return buf;
}

static void process(struct mpd_connection **cp, const struct job *j)
{
	uint8_t *buf = NULL;
	bool miss = false;
	char path[512];

	disk_path(j->hash, path, sizeof(path));
	{
		struct stat st;

		if (!stat(path, &st)) {
			if (st.st_size > 0) {
				size_t len = 0;
				uint8_t *data = read_file(path, &len);

				if (data) {
					buf = cover_decode_px(data, len, THUMB_PX); /* NULL: stale raw file, re-resolve below */
					free(data);
				}
			} else
				miss = true;
		}
	}
	if (!buf && !miss) {
		char *uris[8];
		int nuri = find_uris(cp, j->album, j->artist, uris, 8);

		if (nuri) {
			/* Folder art of any candidate first (multi-disc sets keep
			   it in one disc's folder), then embedded art. */
			for (int i = 0; i < nuri && !buf; i++) {
				char *dir = mpdc_path_for_uri(uris[i]);
				char *slash = dir ? strrchr(dir, '/') : NULL;
				char *img = NULL;
				uint8_t *data = NULL;
				size_t len = 0;

				if (slash)
					*slash = 0;
				if (dir)
					img = cover_folder_picture(dir);
				if (img && (data = read_file(img, &len))) {
					buf = cover_decode_px(data, len, THUMB_PX);
					free(data);
				}
				free(img);
				free(dir);
			}
			for (int i = 0; i < nuri && i < 3 && !buf; i++) {
				uint8_t *data = NULL;
				size_t len = 0;

				if ((data = embedded(cp, uris[i], &len))) {
					buf = cover_decode_px(data, len, THUMB_PX);
					free(data);
				}
			}
			for (int i = 0; i < nuri; i++)
				free(uris[i]);
			if (buf)
				write_disk(j->hash, buf, (size_t)THUMB_PX * THUMB_PX * 4);
			else {
				miss = true;
				write_disk(j->hash, NULL, 0);
			}
		} else {
			/* No URI resolved (MPD busy, tag mismatch...). Keep this miss
			   in RAM only: an empty marker file would hide the cover
			   forever after one transient failure. It retries once the
			   RAM entry is evicted. */
			miss = true;
		}
	}
	pthread_mutex_lock(&mu);
	free(done_key);
	free(done_buf);
	done_key = strdup(j->key);
	done_hash = j->hash;
	done_buf = buf;
	done_miss = miss;
	done = true;
	busy = false;
	pthread_mutex_unlock(&mu);
}

static void *worker(void *arg)
{
	struct mpd_connection *c = NULL;

	(void)arg;
	for (;;) {
		struct job j;

		pthread_mutex_lock(&mu);
		while (!jcount)
			pthread_cond_wait(&cv, &mu);
		j = jobs[jhead];
		jhead = (jhead + 1) % JOBS;
		jcount--;
		busy = true;
		pthread_mutex_unlock(&mu);
		while (!app.sys.screen_on)
			usleep(100000);
		process(&c, &j);
		loop_wake();
	}
	return NULL;
}

static struct tentry *find_ram(uint32_t hash, const char *key)
{
	for (int i = 0; i < RAM_N; i++)
		if (ram[i].key && ram[i].hash == hash && !strcmp(ram[i].key, key))
			return &ram[i];
	return NULL;
}

static void insert_done(char *key, uint8_t *buf, uint32_t hash, bool miss);

const lv_image_dsc_t *thumb_get(const char *album, const char *artist, bool *miss)
{
	char key[512];
	uint32_t hash;
	struct tentry *e;

	make_key(key, sizeof(key), album, artist);
	hash = hash_str(key);
	e = find_ram(hash, key);
	if (e && e->stale)
		e = NULL; /* cleared while pinned by a visible cell: re-resolve */
	if (!e) {
		/* Synchronous disk hit: queueing behind the resolve worker made
		   cached covers reload on every visit. A ~13 KB JPEG decode is
		   milliseconds; only true misses pay the worker latency. */
		char path[512];
		struct stat st;

		disk_path(hash, path, sizeof(path));
		if (!stat(path, &st)) {
			if (st.st_size > 0) {
				size_t len = 0;
				uint8_t *data = read_file(path, &len);

				if (data) {
					uint8_t *img = cover_decode_px(data, len, THUMB_PX);

					free(data);
					if (img)
						insert_done(strdup(key), img, hash, false);
				}
			} else {
				insert_done(strdup(key), NULL, hash, true);
			}
			e = find_ram(hash, key);
		}
		if (!e) {
			*miss = false;
			return NULL;
		}
	}
	e->age = ++rage;
	if (e->miss) {
		*miss = true;
		return NULL;
	}
	*miss = false;
	e->refs++;
	return &e->dsc;
}

void thumb_release(const lv_image_dsc_t *dsc)
{
	for (int i = 0; i < RAM_N; i++)
		if (&ram[i].dsc == dsc && ram[i].refs && --ram[i].refs == 0 && ram[i].stale) {
			free(ram[i].key);
			free(ram[i].buf);
			memset(&ram[i], 0, sizeof(ram[i]));
		}
}

void thumbs_request(const char *album, const char *artist)
{
	char key[512];
	uint32_t hash;
	int tail;

	if (!app.sys.screen_on)
		return;
	make_key(key, sizeof(key), album, artist);
	hash = hash_str(key);
	if (find_ram(hash, key))
		return;
	pthread_mutex_lock(&mu);
	for (int i = 0; i < jcount; i++) {
		struct job *j = &jobs[(jhead + i) % JOBS];

		if (j->hash == hash && !strcmp(j->key, key)) {
			pthread_mutex_unlock(&mu);
			return;
		}
	}
	if (jcount == JOBS)
		jcount--; /* full: drop the newest queued job, the grid re-requests */
	tail = (jhead + jcount) % JOBS;
	jobs[tail].hash = hash;
	snprintf(jobs[tail].key, sizeof(jobs[tail].key), "%s", key);
	snprintf(jobs[tail].album, sizeof(jobs[tail].album), "%s", album);
	snprintf(jobs[tail].artist, sizeof(jobs[tail].artist), "%s", artist);
	jcount++;
	pthread_cond_signal(&cv);
	pthread_mutex_unlock(&mu);
}

static void insert_done(char *key, uint8_t *buf, uint32_t hash, bool miss)
{
	struct tentry *v = NULL, *old = find_ram(hash, key);

	if (old && old->stale && !old->refs) {
		free(old->key);
		free(old->buf);
		memset(old, 0, sizeof(*old));
		old = NULL;
	}
	if (old) { /* queued twice while the first fetch was running */
		old->age = ++rage;
		free(key);
		free(buf);
		return;
	}

	for (int i = 0; i < RAM_N; i++)
		if (!ram[i].key) {
			v = &ram[i];
			break;
		}
	if (!v)
		for (int i = 0; i < RAM_N; i++)
			if (ram[i].key && !ram[i].refs && (!v || ram[i].age < v->age))
				v = &ram[i]; /* true LRU: oldest unpinned entry */
	if (!v) { /* everything pinned: drop it, the disk cache keeps it cheap */
		free(key);
		free(buf);
		return;
	}
	free(v->key);
	free(v->buf);
	v->key = key;
	v->hash = hash;
	v->buf = buf;
	v->miss = miss;
	v->refs = 0;
	v->age = ++rage;
	if (v->buf)
		dsc_init(&v->dsc, v->buf, THUMB_PX, THUMB_PX);
	else
		memset(&v->dsc, 0, sizeof(v->dsc));
}

void thumbs_poll(void)
{
	char *key;
	uint8_t *buf;
	uint32_t hash;
	bool miss;

	pthread_mutex_lock(&mu);
	if (!done) {
		pthread_mutex_unlock(&mu);
		return;
	}
	key = done_key;
	buf = done_buf;
	hash = done_hash;
	miss = done_miss;
	done_key = NULL;
	done_buf = NULL;
	done = false;
	pthread_mutex_unlock(&mu);
	insert_done(key, buf, hash, miss);
	vgrid_thumbs_ready();
	cflow_thumbs_ready();
}

int thumbs_pending(void)
{
	int n;

	pthread_mutex_lock(&mu);
	n = jcount + (busy ? 1 : 0) + (done ? 1 : 0);
	pthread_mutex_unlock(&mu);
	return n;
}

/* Drop every cached tile. Unpinned RAM entries are freed now; pinned
   ones (held by a visible cell) turn stale and are freed on release,
   so clearing can never dangle a displayed image. */
void thumbs_clear(void)
{
	DIR *d;
	struct dirent *e;
	char full[512];

	pthread_mutex_lock(&mu);
	jcount = 0;
	pthread_mutex_unlock(&mu);
	for (int i = 0; i < RAM_N; i++) {
		if (!ram[i].key)
			continue;
		if (ram[i].refs) {
			ram[i].stale = true;
		} else {
			free(ram[i].key);
			free(ram[i].buf);
			memset(&ram[i], 0, sizeof(ram[i]));
		}
	}
	d = opendir(thumbs_dir());
	if (!d)
		return;
	while ((e = readdir(d))) {
		size_t ln = strlen(e->d_name);

		if (ln < 5 || strcmp(e->d_name + ln - 4, ".raw"))
			continue;
		snprintf(full, sizeof(full), "%s/%s", thumbs_dir(), e->d_name);
		unlink(full);
	}
	closedir(d);
}

void thumbs_cache_info(char *buf, size_t len)
{
	DIR *d;
	struct dirent *e;
	char full[512];
	unsigned long long bytes = 0;
	int n = 0;

	d = opendir(thumbs_dir());
	if (d) {
		while ((e = readdir(d))) {
			struct stat st;
			size_t ln = strlen(e->d_name);

			if (ln < 5 || strcmp(e->d_name + ln - 4, ".raw"))
				continue;
			snprintf(full, sizeof(full), "%s/%s", thumbs_dir(), e->d_name);
			if (!stat(full, &st)) {
				bytes += (unsigned long long)st.st_size;
				n++;
			}
		}
		closedir(d);
	}
	if (!n)
		snprintf(buf, len, "No cached covers");
	else if (bytes < (1024ULL << 10))
		snprintf(buf, len, "%d covers · %llu KB", n, bytes >> 10);
	else
		snprintf(buf, len, "%d covers · %llu.%llu MB", n, bytes >> 20, (bytes >> 10 & 1023) * 10 / 1024);
}

void thumbs_init(void)
{
	mpd_sock = strdup(MPD_SOCK);
	mkdir(thumbs_dir(), 0755);
	pthread_create(&thread, NULL, worker, NULL);
}
