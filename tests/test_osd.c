#include "greatest.h"
#include "rss_ipc.h"

#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

TEST osd_create_open(void)
{
	rss_osd_shm_t *p = rss_osd_create("t_osd_co", 320, 240);
	ASSERT(p);

	rss_osd_shm_t *c = rss_osd_open("t_osd_co");
	ASSERT(c);

	uint32_t w = 0, h = 0;
	const uint8_t *buf = rss_osd_get_active_buffer(c, &w, &h);
	ASSERT(buf);
	ASSERT_EQ(320u, w);
	ASSERT_EQ(240u, h);

	rss_osd_close(c);
	rss_osd_destroy(p);
	PASS();
}

TEST osd_publish_read(void)
{
	rss_osd_shm_t *p = rss_osd_create("t_osd_pr", 4, 2);
	ASSERT(p);
	rss_osd_shm_t *c = rss_osd_open("t_osd_pr");
	ASSERT(c);

	/* Draw a pattern into the draw buffer */
	uint8_t *draw = rss_osd_get_draw_buffer(p);
	ASSERT(draw);
	/* 4x2 BGRA = 32 bytes */
	memset(draw, 0xAA, 32);
	rss_osd_publish(p);

	/* Consumer reads active buffer */
	const uint8_t *active = rss_osd_get_active_buffer(c, NULL, NULL);
	ASSERT(active);
	/* Verify pattern */
	for (int i = 0; i < 32; i++)
		ASSERT_EQ(0xAA, active[i]);

	rss_osd_close(c);
	rss_osd_destroy(p);
	PASS();
}

TEST osd_dirty_flag(void)
{
	rss_osd_shm_t *p = rss_osd_create("t_osd_df", 4, 2);
	ASSERT(p);
	rss_osd_shm_t *c = rss_osd_open("t_osd_df");
	ASSERT(c);

	ASSERT_EQ(0, rss_osd_check_dirty(c));
	rss_osd_publish(p);
	ASSERT_EQ(1, rss_osd_check_dirty(c));
	rss_osd_clear_dirty(c);
	ASSERT_EQ(0, rss_osd_check_dirty(c));

	rss_osd_close(c);
	rss_osd_destroy(p);
	PASS();
}

TEST osd_double_buffer(void)
{
	rss_osd_shm_t *p = rss_osd_create("t_osd_db", 4, 2);
	ASSERT(p);
	rss_osd_shm_t *c = rss_osd_open("t_osd_db");
	ASSERT(c);

	/* First publish: fill with 0x11 */
	uint8_t *draw = rss_osd_get_draw_buffer(p);
	memset(draw, 0x11, 32);
	rss_osd_publish(p);

	/* Second publish: fill with 0x22 */
	draw = rss_osd_get_draw_buffer(p);
	memset(draw, 0x22, 32);
	rss_osd_publish(p);

	/* Consumer sees second publish */
	const uint8_t *active = rss_osd_get_active_buffer(c, NULL, NULL);
	ASSERT_EQ(0x22, active[0]);

	rss_osd_close(c);
	rss_osd_destroy(p);
	PASS();
}

TEST osd_heartbeat(void)
{
	rss_osd_shm_t *p = rss_osd_create("t_osd_hb", 4, 2);
	ASSERT(p);
	rss_osd_shm_t *c = rss_osd_open("t_osd_hb");
	ASSERT(c);

	ASSERT_EQ(0, rss_osd_check_dirty(c));
	rss_osd_heartbeat(p);
	ASSERT_EQ(1, rss_osd_check_dirty(c));

	/* Buffer content should still be zeros (no swap happened) */
	const uint8_t *active = rss_osd_get_active_buffer(c, NULL, NULL);
	ASSERT_EQ(0, active[0]);

	rss_osd_close(c);
	rss_osd_destroy(p);
	PASS();
}

/* the first fields of the shared header, as the producer lays them out */
typedef struct {
    uint32_t width, height, stride, buf_size;
    _Atomic int active_buf;
} osd_hdr_t;

/* active_buf, width and height live in memory the producer shares with
 * anyone who can map it: the readers must not follow them out of the
 * two-buffer mapping. */
TEST osd_header_rewrite(void)
{
    rss_osd_shm_t *p = rss_osd_create("t_osd_hw", 4, 2);
    ASSERT(p);
    rss_osd_shm_t *c = rss_osd_open("t_osd_hw");
    ASSERT(c);
    int fd = shm_open("/rss_osd_t_osd_hw", O_RDWR, 0);
    ASSERT(fd >= 0);
    osd_hdr_t *hdr = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ASSERT(hdr != MAP_FAILED);
    close(fd);
    atomic_store(&hdr->active_buf, 1);
    const uint8_t *one = rss_osd_get_active_buffer(c, NULL, NULL);
    atomic_store(&hdr->active_buf, 0);
    const uint8_t *zero = rss_osd_get_active_buffer(c, NULL, NULL);
    ASSERT(one != zero);

    atomic_store(&hdr->active_buf, 3);
    ASSERT_EQ(one, rss_osd_get_active_buffer(c, NULL, NULL));
    atomic_store(&hdr->active_buf, -2);
    ASSERT_EQ(zero, rss_osd_get_active_buffer(c, NULL, NULL));

    /* the producer maps the file separately: compare within its own mapping */
    atomic_store(&hdr->active_buf, 0);
    uint8_t *draw0 = rss_osd_get_draw_buffer(p);
    atomic_store(&hdr->active_buf, 2);
    ASSERT_EQ(draw0, rss_osd_get_draw_buffer(p));
    rss_osd_publish(p);
    ASSERT_EQ(1, atomic_load(&hdr->active_buf));

    hdr->width = 1u << 20;
    hdr->height = 1u << 20;
    uint32_t w = 0, h = 0;
    rss_osd_get_active_buffer(c, &w, &h);
    ASSERT_EQ(4u, w);
    ASSERT_EQ(2u, h);

    munmap(hdr, 4096);
    rss_osd_close(c);
    rss_osd_destroy(p);
    PASS();
}

static ino_t fd_inode(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 ? st.st_ino : 0;
}

/* A process of its own that reads an overlay until it is killed, as rvd does,
 * or until the tests end, if one fails before it stops the reader. SIGBUS has
 * to end it, not reach the sanitizer's handler. */
static pid_t spawn_reader(const char *name)
{
    int ready[2];
    if (pipe(ready) < 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        signal(SIGBUS, SIG_DFL);
        rss_osd_shm_t *c = rss_osd_open(name);
        uint32_t w = 0, h = 0;
        if (!c || !rss_osd_get_active_buffer(c, &w, &h) || write(ready[1], "r", 1) != 1)
            _exit(1);
        volatile uint8_t sink = 0;
        for (;;) {
            sink = (uint8_t)rss_osd_check_dirty(c);
            const volatile uint8_t *buf = rss_osd_get_active_buffer(c, NULL, NULL);
            for (size_t i = 0; i < (size_t)w * h * 4; i += 4096)
                sink = buf[i];
        }
        (void)sink;
    }
    char r;
    close(ready[1]);
    if (pid > 0 && read(ready[0], &r, 1) != 1) {
        waitpid(pid, NULL, 0);
        pid = -1;
    }
    close(ready[0]);
    return pid;
}

/* The signal that ended the reader: SIGKILL, ours, unless it died before */
static int stop_reader(pid_t pid)
{
    int status = 0;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

/* A producer that was killed leaves its file, here by rss_osd_close(), which
 * does not unlink. The next one takes the same file, so that a consumer goes
 * on with it, and the file is at no moment too short for that consumer. */
TEST osd_recreate_same_size(void)
{
    rss_osd_shm_t *p = rss_osd_create("t_osd_rs", 64, 64);
    ASSERT(p);
    for (int i = 0; i < 2; i++) { /* a picture in both buffers */
        memset(rss_osd_get_draw_buffer(p), 0x11, 64 * 64 * 4);
        rss_osd_publish(p);
    }
    rss_osd_shm_t *c = rss_osd_open("t_osd_rs");
    ASSERT(c);
    pid_t reader = spawn_reader("t_osd_rs");
    ASSERT(reader > 0);

    for (int i = 0; i < 5000; i++) {
        rss_osd_close(p);
        p = rss_osd_create("t_osd_rs", 64, 64);
        ASSERT(p);
    }
    ASSERT_EQ_FMT(SIGKILL, stop_reader(reader), "%d");
    ASSERT_EQ(fd_inode(rss_osd_get_fd(c)), fd_inode(rss_osd_get_fd(p)));

    /* nothing of the old picture is left, and the new one arrives */
    ASSERT_EQ(0, rss_osd_check_dirty(c));
    ASSERT_EQ(0, rss_osd_get_active_buffer(c, NULL, NULL)[0]);
    ASSERT_EQ(0, rss_osd_get_draw_buffer(p)[0]);
    memset(rss_osd_get_draw_buffer(p), 0x22, 64 * 64 * 4);
    rss_osd_publish(p);
    ASSERT_EQ(1, rss_osd_check_dirty(c));
    ASSERT_EQ(0x22, rss_osd_get_active_buffer(c, NULL, NULL)[64 * 64 * 4 - 1]);

    rss_osd_close(c);
    rss_osd_destroy(p);
    PASS();
}

/* With another size the consumer keeps the old file, whole, and finds the new
 * one by its inode */
static enum greatest_test_res recreate_resized(uint32_t from, uint32_t to)
{
    rss_osd_shm_t *p = rss_osd_create("t_osd_rz", from, from);
    ASSERT(p);
    rss_osd_shm_t *c = rss_osd_open("t_osd_rz");
    ASSERT(c);
    pid_t reader = spawn_reader("t_osd_rz");
    ASSERT(reader > 0);
    rss_osd_close(p);
    p = rss_osd_create("t_osd_rz", to, to);
    ASSERT(p);
    usleep(20000); /* the reader goes over its whole buffer again */
    ASSERT_EQ_FMT(SIGKILL, stop_reader(reader), "%d");
    ASSERT(fd_inode(rss_osd_get_fd(c)) != fd_inode(rss_osd_get_fd(p)));
    rss_osd_close(c);

    uint32_t w = 0, h = 0;
    c = rss_osd_open("t_osd_rz");
    ASSERT(c);
    ASSERT(rss_osd_get_active_buffer(c, &w, &h));
    ASSERT_EQ(to, w);
    ASSERT_EQ(to, h);
    ASSERT_EQ(fd_inode(rss_osd_get_fd(c)), fd_inode(rss_osd_get_fd(p)));
    rss_osd_close(c);
    rss_osd_destroy(p);
    PASS();
}

TEST osd_recreate_smaller(void)
{
    return recreate_resized(128, 32);
}

TEST osd_recreate_larger(void)
{
    return recreate_resized(32, 128);
}

SUITE(osd_suite)
{
	RUN_TEST(osd_create_open);
	RUN_TEST(osd_publish_read);
	RUN_TEST(osd_dirty_flag);
	RUN_TEST(osd_double_buffer);
	RUN_TEST(osd_heartbeat);
    RUN_TEST(osd_header_rewrite);
    RUN_TEST(osd_recreate_same_size);
    RUN_TEST(osd_recreate_smaller);
    RUN_TEST(osd_recreate_larger);
}
