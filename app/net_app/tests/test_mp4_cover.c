#include "video_process/mp4_cover.h"
#include "libs/log/log.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void log_write(log_level_t level, const char *file, const char *func, int line,
	       const char *fmt, ...)
{
	(void)level;
	(void)file;
	(void)func;
	(void)line;
	(void)fmt;
}

static void put_be32(unsigned char *p, uint32_t value)
{
	p[0] = (unsigned char)(value >> 24);
	p[1] = (unsigned char)(value >> 16);
	p[2] = (unsigned char)(value >> 8);
	p[3] = (unsigned char)value;
}

static void write_box(FILE *fp, const char *type, const void *payload, uint32_t n)
{
	unsigned char hdr[8];

	put_be32(hdr, 8 + n);
	memcpy(hdr + 4, type, 4);
	assert(fwrite(hdr, 1, 8, fp) == 8);
	if (n)
		assert(fwrite(payload, 1, n, fp) == n);
}

static long file_len(const char *path)
{
	FILE *fp;
	long n;

	fp = fopen(path, "rb");
	assert(fp);
	assert(fseek(fp, 0, SEEK_END) == 0);
	n = ftell(fp);
	fclose(fp);
	return n;
}

static int count_tag(const char *path, const char tag[4])
{
	FILE *fp;
	long n;
	unsigned char *buf;
	int count = 0;
	long i;

	fp = fopen(path, "rb");
	assert(fp);
	assert(fseek(fp, 0, SEEK_END) == 0);
	n = ftell(fp);
	assert(n > 0);
	assert(fseek(fp, 0, SEEK_SET) == 0);
	buf = malloc((size_t)n);
	assert(buf);
	assert(fread(buf, 1, (size_t)n, fp) == (size_t)n);
	fclose(fp);
	for (i = 0; i + 4 <= n; ++i) {
		if (memcmp(buf + i, tag, 4) == 0)
			count++;
	}
	free(buf);
	return count;
}

/* ftyp + mdat("abcd") + moov/free. Returns the offset of the mdat payload. */
static long write_closed_mp4(const char *path)
{
	FILE *fp;
	unsigned char free_box[8];
	long payload;

	fp = fopen(path, "wb");
	assert(fp);
	write_box(fp, "ftyp", "isom", 4);
	payload = ftell(fp) + 8;
	write_box(fp, "mdat", "abcd", 4);
	put_be32(free_box, 8);
	memcpy(free_box + 4, "free", 4);
	write_box(fp, "moov", free_box, 8);
	fclose(fp);
	return payload;
}

static void test_attach_and_repeat(const char *dir)
{
	char mp4[128];
	char jpeg_path[128];
	unsigned char jpeg[] = { 0xff, 0xd8, 0x00, 0x11, 0xff, 0xd9 };
	unsigned char tail[sizeof(jpeg)];
	unsigned char mark[4];
	FILE *fp;
	long payload;
	long before;
	long after;

	snprintf(mp4, sizeof(mp4), "%s/record.mp4", dir);
	snprintf(jpeg_path, sizeof(jpeg_path), "%s/snapshot.jpg", dir);
	payload = write_closed_mp4(mp4);
	fp = fopen(jpeg_path, "wb");
	assert(fp);
	assert(fwrite(jpeg, 1, sizeof(jpeg), fp) == sizeof(jpeg));
	fclose(fp);

	before = file_len(mp4);
	assert(mp4_attach_jpeg_cover(mp4, jpeg_path) == 0);
	after = file_len(mp4);
	assert(after > before);
	assert(mp4_attach_jpeg_cover(mp4, jpeg_path) == 0);
	assert(file_len(mp4) == after);
	assert(count_tag(mp4, "covr") == 1);

	fp = fopen(mp4, "rb");
	assert(fp);
	assert(fseek(fp, payload, SEEK_SET) == 0);
	assert(fread(mark, 1, 4, fp) == 4);
	assert(memcmp(mark, "abcd", 4) == 0);
	assert(fseek(fp, -(long)sizeof(jpeg), SEEK_END) == 0);
	assert(fread(tail, 1, sizeof(jpeg), fp) == sizeof(jpeg));
	fclose(fp);
	assert(memcmp(tail, jpeg, sizeof(jpeg)) == 0);
}

/* ZLM closes with moov, then a free box whose payload is the library name. */
static void test_drop_trailing_free(const char *dir)
{
	char mp4[128];
	char jpeg_path[128];
	unsigned char jpeg[] = { 0xff, 0xd8, 0x22, 0x33, 0xff, 0xd9 };
	unsigned char mark[4];
	FILE *fp;
	long payload;
	const char trailer[] = "ireader/media-server";

	snprintf(mp4, sizeof(mp4), "%s/trailer.mp4", dir);
	snprintf(jpeg_path, sizeof(jpeg_path), "%s/snapshot.jpg", dir);
	fp = fopen(mp4, "wb");
	assert(fp);
	write_box(fp, "ftyp", "isom", 4);
	payload = ftell(fp) + 8;
	write_box(fp, "mdat", "abcd", 4);
	write_box(fp, "moov", "free", 4);
	write_box(fp, "free", trailer, (uint32_t)strlen(trailer));
	fclose(fp);

	fp = fopen(jpeg_path, "wb");
	assert(fp);
	assert(fwrite(jpeg, 1, sizeof(jpeg), fp) == sizeof(jpeg));
	fclose(fp);

	assert(mp4_attach_jpeg_cover(mp4, jpeg_path) == 0);
	assert(count_tag(mp4, "covr") == 1);
	assert(count_tag(mp4, "irea") == 0);
	fp = fopen(mp4, "rb");
	assert(fp);
	assert(fseek(fp, payload, SEEK_SET) == 0);
	assert(fread(mark, 1, 4, fp) == 4);
	fclose(fp);
	assert(memcmp(mark, "abcd", 4) == 0);
}

static void test_pending_and_reject(const char *dir)
{
	char mp4[128];
	char jpeg_path[128];
	unsigned char jpeg[] = { 0xff, 0xd8, 0xff, 0xd9 };
	unsigned char bad[] = { 0x00, 0x01, 0x02, 0x03 };
	FILE *fp;
	long n;

	snprintf(jpeg_path, sizeof(jpeg_path), "%s/snapshot.jpg", dir);
	fp = fopen(jpeg_path, "wb");
	assert(fp);
	assert(fwrite(jpeg, 1, sizeof(jpeg), fp) == sizeof(jpeg));
	fclose(fp);

	snprintf(mp4, sizeof(mp4), "%s/open.mp4", dir);
	fp = fopen(mp4, "wb");
	assert(fp);
	write_box(fp, "ftyp", "isom", 4);
	write_box(fp, "mdat", "abcd", 4);
	fclose(fp);
	assert(mp4_attach_jpeg_cover(mp4, jpeg_path) == MP4_COVER_PENDING);

	snprintf(mp4, sizeof(mp4), "%s/moved.mp4", dir);
	fp = fopen(mp4, "wb");
	assert(fp);
	write_box(fp, "ftyp", "isom", 4);
	write_box(fp, "moov", "abcd", 4);
	write_box(fp, "mdat", "abcd", 4);
	fclose(fp);
	n = file_len(mp4);
	assert(mp4_attach_jpeg_cover(mp4, jpeg_path) == -1);
	assert(file_len(mp4) == n);

	snprintf(mp4, sizeof(mp4), "%s/bad.mp4", dir);
	write_closed_mp4(mp4);
	fp = fopen(jpeg_path, "wb");
	assert(fp);
	assert(fwrite(bad, 1, sizeof(bad), fp) == sizeof(bad));
	fclose(fp);
	n = file_len(mp4);
	assert(mp4_attach_jpeg_cover(mp4, jpeg_path) == -1);
	assert(file_len(mp4) == n);
}

int main(void)
{
	char dir[] = "/tmp/mp4-cover-XXXXXX";

	assert(mkdtemp(dir));
	test_attach_and_repeat(dir);
	test_drop_trailing_free(dir);
	test_pending_and_reject(dir);
	return 0;
}
