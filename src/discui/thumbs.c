#include "mpdc.h"
#include "ui.h"

#include <disc/conn.h>
#include <disc/paths.h>
#include <disc/text.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Album cover thumbnails for the library wall view.
 *
 * One worker thread resolves covers off the UI thread, in this order:
 * the on-disk raw cache (data dir "thumbs", capped), the best folder
 * picture, then embedded art via MPD. Albums with no cover get an empty
 * cache file so scrolling past them stays free. RAM holds a small LRU
 * of decoded tiles; entries handed to a widget stay pinned (refcounted)
 * until released, so eviction can never free a displayed image.
 *
 * Battery rules, as everywhere in discui: nothing runs while the screen
 * is off (requests are dropped, the worker sleeps), the queue is bounded
 * and the disk cache never grows past DISK_MAX files. */

#define THUMB_PX 132
#define RAM_N 48
#define DISK_MAX 1500
#define JOBS 24
#define MAX_FILE (12 << 20)
#define CHUNK (1 << 20)

struct tentry {
	uint32_t hash;
	char *key;
	lv_image_dsc_t dsc;
	uint8_t *buf;
	unsigned age, refs;
	bool miss;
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
static bool done_miss, done;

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
};

static int cmp_dent(const void *a, const void *b)
{
	time_t x = ((const struct dent *)a)->mt, y = ((const struct dent *)b)->mt;

	return x < y ? -1 : x > y;
}

/* Keep the disk cache bounded: drop the oldest tiles past DISK_MAX. */
static void sweep(void)
{
	struct dent *v = NULL;
	int n = 0, cap = 0;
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
		n++;
	}
	closedir(d);
	if (v && n > DISK_MAX) {
		qsort(v, n, sizeof(*v), cmp_dent);
		for (int i = 0; i < n - DISK_MAX; i++) {
			snprintf(full, sizeof(full), "%s/%s", thumbs_dir(), v[i].name);
			unlink(full);
		}
	}
	for (int i = 0; i < n; i++)
		free(v[i].name);
	free(v);
}

static void write_disk(uint32_t hash, const uint8_t *buf, size_t len)
{
	char path[512];
	FILE *f;

	disk_path(hash, path, sizeof(path));
	f = fopen(path, "wb");
	if (!f)
		return;
	if (len)
		fwrite(buf, 1, len, f);
	fclose(f);
	if (len)
		sweep();
}

static uint8_t *read_raw(const char *path)
{
	FILE *f = fopen(path, "rb");
	uint8_t *buf = NULL;
	size_t want = (size_t)THUMB_PX * THUMB_PX * 4;

	if (f) {
		buf = malloc(want);
		if (buf && fread(buf, 1, want, f) != want) {
			free(buf);
			buf = NULL;
		}
		fclose(f);
	}
	return buf;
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

/* First song (hence cover) of an album, by MPD expression search. */
static char *find_uri(struct mpd_connection **cp, const char *album, const char *artist)
{
	char a[600], b[600], expr[1250], *uri = NULL;
	struct mpd_song *s;
	struct mpd_connection *c;

	if (!filter_quote(a, sizeof(a), album))
		return NULL;
	if (artist[0]) {
		if (!filter_quote(b, sizeof(b), artist))
			return NULL;
		snprintf(expr, sizeof(expr), "((Album == %s) AND (AlbumArtist == %s))", a, b);
	} else {
		/* No artist tag: an AlbumArtist == "" constraint matches nothing. */
		snprintf(expr, sizeof(expr), "(Album == %s)", a);
	}
	*cp = conn_ensure(*cp);
	c = *cp;
	if (!c)
		return NULL;
	if (!mpd_search_db_songs(c, false) || !mpd_search_add_expression(c, expr) || !mpd_search_add_window(c, 0, 1) ||
	    !mpd_search_commit(c)) {
		mpd_connection_clear_error(c);
		return NULL;
	}
	s = mpd_recv_song(c);
	if (s) {
		const char *u = mpd_song_get_uri(s);

		if (u)
			uri = strdup(u);
		mpd_song_free(s);
	}
	while ((s = mpd_recv_song(c)))
		mpd_song_free(s);
	mpd_response_finish(c);
	if (mpd_connection_get_error(c) != MPD_ERROR_SUCCESS && !mpd_connection_clear_error(c)) {
		mpd_connection_free(c);
		*cp = NULL;
	}
	return uri;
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
			if (st.st_size == (off_t)(THUMB_PX * THUMB_PX * 4))
				buf = read_raw(path);
			else if (st.st_size == 0)
				miss = true;
		}
	}
	if (!buf && !miss) {
		char *uri = find_uri(cp, j->album, j->artist);

		if (uri) {
			char *dir = mpdc_path_for_uri(uri);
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
			if (!buf && (data = embedded(cp, uri, &len))) {
				buf = cover_decode_px(data, len, THUMB_PX);
				free(data);
			}
			free(img);
			free(dir);
			free(uri);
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

const lv_image_dsc_t *thumb_get(const char *album, const char *artist, bool *miss)
{
	char key[512];
	uint32_t hash;
	struct tentry *e;

	make_key(key, sizeof(key), album, artist);
	hash = hash_str(key);
	e = find_ram(hash, key);
	if (!e) {
		*miss = false;
		return NULL;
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
		if (&ram[i].dsc == dsc && ram[i].refs)
			ram[i].refs--;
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

	if (old) { /* queued twice while the first fetch was running */
		old->age = ++rage;
		free(key);
		free(buf);
		return;
	}

	for (int i = 0; i < RAM_N && !v; i++)
		if (!ram[i].key)
			v = &ram[i];
	for (int i = 0; i < RAM_N && !v; i++)
		if (ram[i].key && !ram[i].refs && (!v || ram[i].age < v->age))
			v = &ram[i];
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
}

void thumbs_init(void)
{
	mpd_sock = strdup(MPD_SOCK);
	mkdir(thumbs_dir(), 0755);
	pthread_create(&thread, NULL, worker, NULL);
}
