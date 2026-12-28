/* The fast half of d2scam.py: takes the sensors' raw frames from V4L2 without
 * a copy, and makes 8-bit BGR pictures of them on a few cores.
 *
 *   gcc -O3 -mcpu=cortex-a75 -fopenmp -shared -fPIC d2scam.c -o libd2scam.so
 *
 * The buffers are asked for as "non coherent": the kernel then maps them cached
 * and cleans the cache itself. Uncached, only reading a frame takes 40 ms.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/videodev2.h>

#ifndef V4L2_MEMORY_FLAG_NON_COHERENT
#define V4L2_MEMORY_FLAG_NON_COHERENT (1 << 0)
#endif
#define MAXBUF 8

struct cam {
	int fd, n, held, cached;
	size_t len;
	void *map[MAXBUF];
	uint32_t seq;
	double when;
};

static int xioctl(int fd, unsigned long rq, void *p)
{
	int r;

	do r = ioctl(fd, rq, p); while (r < 0 && errno == EINTR);
	return r;
}

static int queue(struct cam *c, int i)
{
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i };

	return xioctl(c->fd, VIDIOC_QBUF, &b);
}

void d2_close(struct cam *c)
{
	int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

	if (!c) return;
	xioctl(c->fd, VIDIOC_STREAMOFF, &type);
	for (int i = 0; i < c->n; i++)
		if (c->map[i] && c->map[i] != MAP_FAILED) munmap(c->map[i], c->len);
	close(c->fd);
	free(c);
}

/* NULL on failure, with errno */
struct cam *d2_open(const char *dev, int w, int h)
{
	struct cam *c = calloc(1, sizeof(*c));
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
	struct v4l2_requestbuffers rq = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };
	int type = V4L2_BUF_TYPE_VIDEO_CAPTURE, e;
	long want;

	if (!c) return NULL;
	c->held = -1;
	c->fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (c->fd < 0) { free(c); return NULL; }
	f.fmt.pix.width = w;
	f.fmt.pix.height = h;
	f.fmt.pix.pixelformat = V4L2_PIX_FMT_SGRBG10;
	if (xioctl(c->fd, VIDIOC_S_FMT, &f)) goto bad;
	if ((int)f.fmt.pix.width != w || (int)f.fmt.pix.height != h || (int)f.fmt.pix.bytesperline != w * 2) {
		errno = EINVAL;
		goto bad;
	}
	/* the kernel sets 192 MB apart for all of these */
	want = 120000000L / f.fmt.pix.sizeimage;
	rq.count = want < 3 ? 3 : want > MAXBUF ? MAXBUF : want;
	rq.flags = V4L2_MEMORY_FLAG_NON_COHERENT;
	if (xioctl(c->fd, VIDIOC_REQBUFS, &rq)) goto bad;
	c->cached = rq.flags & V4L2_MEMORY_FLAG_NON_COHERENT;
	c->n = rq.count > MAXBUF ? MAXBUF : rq.count;
	for (int i = 0; i < c->n; i++) {
		struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i };

		if (xioctl(c->fd, VIDIOC_QUERYBUF, &b)) goto bad;
		c->len = b.length;
		c->map[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd, b.m.offset);
		if (c->map[i] == MAP_FAILED || queue(c, i)) goto bad;
	}
	if (xioctl(c->fd, VIDIOC_STREAMON, &type)) goto bad;
	return c;
bad:
	e = errno;
	d2_close(c);
	errno = e;
	return NULL;
}

int d2_cached(struct cam *c) { return !!c->cached; }
uint32_t d2_seq(struct cam *c) { return c->seq; }
double d2_when(struct cam *c) { return c->when; }

/* one frame: its number, -1 none waiting, -2 an error */
static int take(struct cam *c)
{
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP };

	if (xioctl(c->fd, VIDIOC_DQBUF, &b)) return errno == EAGAIN ? -1 : -2;
	if (b.flags & V4L2_BUF_FLAG_ERROR) return queue(c, b.index) ? -2 : -1;
	c->seq = b.sequence;
	c->when = b.timestamp.tv_sec + b.timestamp.tv_usec * 1e-6;
	return b.index;
}

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* a good one: damaged frames do not count, and do not make it wait longer */
static int wait_one(struct cam *c, int ms)
{
	long end = now_ms() + ms;

	for (;;) {
		struct pollfd p = { .fd = c->fd, .events = POLLIN };
		long left = end - now_ms();
		int r = left > 0 ? poll(&p, 1, left) : 0;

		if (r < 0 && errno == EINTR) continue;
		if (r <= 0 || (p.revents & (POLLERR | POLLHUP))) return -2;
		if ((r = take(c)) != -1) return r;
	}
}

void d2_done(struct cam *c)
{
	if (c->held >= 0) queue(c, c->held);
	c->held = -1;
}

/* The next frame (newest = 0) or the newest one. It stays valid until d2_done. */
const uint16_t *d2_next(struct cam *c, int newest, int ms)
{
	int i, j, had = 1;

	d2_done(c);
	i = wait_one(c, ms);
	while (newest && i >= 0 && (j = take(c)) != -1) {
		queue(c, i);
		i = j;
		/* all full: the sensor has had nowhere to write, so these are old */
		if (++had >= c->n - 1) {
			if (i >= 0) queue(c, i);
			while ((j = take(c)) >= 0) queue(c, j);
			i = wait_one(c, ms);
			break;
		}
	}
	if (i < 0) return NULL;
	c->held = i;
	return c->map[i];
}

/* n frames in a row, as they are: for slow motion. The number got, and how many
 * the sensor made meanwhile in *made: the same when none was lost. */
int d2_burst(struct cam *c, uint16_t *out, int n, size_t bytes, int *made)
{
	uint32_t first = 0;
	int k;

	for (k = 0; k < n; k++) {
		/* the first is a new one, so that all the buffers are free */
		const uint16_t *p = d2_next(c, k == 0, 2000);

		if (!p) break;
		if (!k) first = c->seq;
		memcpy((char *)out + k * bytes, p, bytes);
	}
	*made = k ? c->seq - first + 1 : 0;
	d2_done(c);
	return k;
}

int d2_set(int fd, uint32_t id, int32_t value)
{
	struct v4l2_control c = { .id = id, .value = value };

	return xioctl(fd, VIDIOC_S_CTRL, &c);
}

/* means above black of G, R, B; the last three without the overexposed parts */
void d2_stats(const uint16_t *raw, int w, int h, int black, float *out)
{
	uint64_t s[3] = { 0 }, t[3] = { 0 }, n = 0, m = 0;

	for (int y = 0; y + 1 < h; y += 16) {
		const uint16_t *a = raw + (size_t)y * w, *b = a + w;

		for (int x = 0; x + 1 < w; x += 16, n++) {
			unsigned g = a[x] > black ? a[x] - black : 0, r = a[x + 1] > black ? a[x + 1] - black : 0,
				 l = b[x] > black ? b[x] - black : 0;

			s[0] += g; s[1] += r; s[2] += l;
			if (g < 860 && r < 860 && l < 860) { t[0] += g; t[1] += r; t[2] += l; m++; }
		}
	}
	for (int i = 0; i < 3; i++) {
		out[i] = n ? (float)s[i] / n : 0;
		out[3 + i] = m > n / 50 ? (float)t[i] / m : 0;
	}
}

/* Half size: each 2x2 of GRBG is one BGR pixel, through lut (B, G, R; 1024 each),
 * the colours pushed from grey by sat/128, turned a quarter (cw or not). */
void d2_picture(const uint16_t *raw, int w, int h, const uint8_t *lut, int sat, int cw, uint8_t *out, int threads)
{
	int W = w / 2, H = h / 2, bands = (H + 15) / 16;

#pragma omp parallel for num_threads(threads) schedule(static)
	for (int k = 0; k < bands; k++) {
		int y0 = k * 16, rows = H - y0 < 16 ? H - y0 : 16;
		uint8_t px[16][3 * 2304];
		uint8_t B[2304], G[2304], R[2304];

		if (W > 2304) continue;
		for (int j = 0; j < rows; j++) {
			const uint16_t *a = raw + (size_t)(y0 + j) * 2 * w, *b = a + w;
			uint8_t *o = px[j];

			for (int x = 0; x < W; x++) {
				B[x] = lut[b[2 * x] & 1023];
				G[x] = lut[1024 + (((a[2 * x] & 1023) + (b[2 * x + 1] & 1023)) >> 1)];
				R[x] = lut[2048 + (a[2 * x + 1] & 1023)];
			}
			for (int x = 0; x < W; x++) {
				int16_t l = (uint16_t)(28 * B[x] + 151 * G[x] + 77 * R[x]) >> 8;
				int16_t p = B[x] + (int16_t)((int16_t)((B[x] - l) * sat) >> 7);
				int16_t q = G[x] + (int16_t)((int16_t)((G[x] - l) * sat) >> 7);
				int16_t r = R[x] + (int16_t)((int16_t)((R[x] - l) * sat) >> 7);

				o[3 * x] = p < 0 ? 0 : p > 255 ? 255 : p;
				o[3 * x + 1] = q < 0 ? 0 : q > 255 ? 255 : q;
				o[3 * x + 2] = r < 0 ? 0 : r > 255 ? 255 : r;
			}
		}
		for (int x = 0; x < W; x++) {
			uint8_t *line = out + (size_t)(cw ? x : W - 1 - x) * H * 3;

			for (int j = 0; j < rows; j++)
				memcpy(line + 3 * (cw ? H - 1 - y0 - j : y0 + j), px[j] + 3 * x, 3);
		}
	}
}
