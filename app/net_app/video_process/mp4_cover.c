#include "mp4_cover.h"

#include "libs/log/log.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MP4_COVER_JPEG_MAX (2U * 1024U * 1024U)
#define MP4_COVER_MOOV_MAX (8U * 1024U * 1024U)
#define MP4_BOX_MAX 16

struct mp4_box {
	uint64_t offset;
	uint64_t size;
	uint32_t header;
	char type[4];
};

static void put_be32(unsigned char *p, uint32_t value)
{
	p[0] = (unsigned char)(value >> 24);
	p[1] = (unsigned char)(value >> 16);
	p[2] = (unsigned char)(value >> 8);
	p[3] = (unsigned char)value;
}

static int read_fully(FILE *fp, void *buf, size_t len)
{
	return fread(buf, 1, len, fp) == len ? 0 : -1;
}

static uint32_t load_be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t load_be64(const unsigned char *p)
{
	return ((uint64_t)load_be32(p) << 32) | load_be32(p + 4);
}

static int file_size(FILE *fp, uint64_t *out)
{
	if (fseeko(fp, 0, SEEK_END) != 0)
		return -1;
	if (ftello(fp) < 0)
		return -1;
	*out = (uint64_t)ftello(fp);
	return 0;
}

/* 0: parsed. 1: file is still short of a complete box. -1: broken. */
static int scan_boxes(FILE *fp, uint64_t fsize, struct mp4_box *boxes, int *count)
{
	uint64_t pos = 0;
	int n = 0;

	*count = 0;
	while (pos + 8 <= fsize) {
		unsigned char hdr[16];
		struct mp4_box *box;
		uint32_t size32;
		uint64_t box_size;
		uint32_t header;

		if (n >= MP4_BOX_MAX)
			return -1;
		if (fseeko(fp, (off_t)pos, SEEK_SET) != 0)
			return -1;
		if (read_fully(fp, hdr, 8) != 0)
			return 1;
		size32 = load_be32(hdr);
		header = 8;
		if (size32 == 1) {
			if (pos + 16 > fsize)
				return 1;
			if (read_fully(fp, hdr + 8, 8) != 0)
				return 1;
			box_size = load_be64(hdr + 8);
			header = 16;
		} else if (size32 == 0) {
			box_size = fsize - pos;
		} else {
			box_size = size32;
		}
		if (box_size < header)
			return -1;
		if (pos + box_size > fsize)
			return 1;
		box = &boxes[n++];
		box->offset = pos;
		box->size = box_size;
		box->header = header;
		memcpy(box->type, hdr + 4, 4);
		pos += box_size;
		if (size32 == 0)
			break;
	}
	if (pos != fsize)
		return 1;
	*count = n;
	return 0;
}

static int box_is(const struct mp4_box *box, const char type[4])
{
	return memcmp(box->type, type, 4) == 0;
}

static int bytes_has(const unsigned char *buf, size_t len, const char tag[4])
{
	size_t i;

	if (len < 4)
		return 0;
	for (i = 0; i + 4 <= len; ++i) {
		if (memcmp(buf + i, tag, 4) == 0)
			return 1;
	}
	return 0;
}

static int payload_has(FILE *fp, const struct mp4_box *box, const char tag[4])
{
	unsigned char *buf;
	int found = 0;
	size_t len;

	if (box->size <= box->header || box->size > MP4_COVER_MOOV_MAX)
		return 0;
	len = (size_t)(box->size - box->header);
	buf = malloc(len);
	if (!buf)
		return 0;
	if (fseeko(fp, (off_t)(box->offset + box->header), SEEK_SET) == 0 &&
	    fread(buf, 1, len, fp) == len)
		found = bytes_has(buf, len, tag);
	free(buf);
	return found;
}

static size_t build_udta(unsigned char *dst, const unsigned char *jpeg, size_t n)
{
	size_t data_size = 16 + n;
	size_t covr_size = 8 + data_size;
	size_t ilst_size = 8 + covr_size;
	size_t hdlr_size = 33;
	size_t meta_size = 12 + hdlr_size + ilst_size;
	size_t udta_size = 8 + meta_size;
	unsigned char *p = dst;

	put_be32(p, (uint32_t)udta_size);
	memcpy(p + 4, "udta", 4);
	p += 8;

	put_be32(p, (uint32_t)meta_size);
	memcpy(p + 4, "meta", 4);
	memset(p + 8, 0, 4);
	p += 12;

	put_be32(p, (uint32_t)hdlr_size);
	memcpy(p + 4, "hdlr", 4);
	memset(p + 8, 0, 8);
	memcpy(p + 16, "mdirappl", 8);
	memset(p + 24, 0, 9);
	p += hdlr_size;

	put_be32(p, (uint32_t)ilst_size);
	memcpy(p + 4, "ilst", 4);
	p += 8;
	put_be32(p, (uint32_t)covr_size);
	memcpy(p + 4, "covr", 4);
	p += 8;
	put_be32(p, (uint32_t)data_size);
	memcpy(p + 4, "data", 4);
	put_be32(p + 8, 0x0d);
	put_be32(p + 12, 0);
	memcpy(p + 16, jpeg, n);
	return udta_size;
}

static int write_moov_size(FILE *fp, const struct mp4_box *moov, uint64_t new_size)
{
	unsigned char buf[8];

	if (fseeko(fp, (off_t)moov->offset, SEEK_SET) != 0)
		return -1;
	if (moov->header == 16) {
		put_be32(buf, 1);
		memcpy(buf + 4, "moov", 4);
		if (fwrite(buf, 1, 8, fp) != 8)
			return -1;
		buf[0] = (unsigned char)(new_size >> 56);
		buf[1] = (unsigned char)(new_size >> 48);
		buf[2] = (unsigned char)(new_size >> 40);
		buf[3] = (unsigned char)(new_size >> 32);
		put_be32(buf + 4, (uint32_t)new_size);
		if (fwrite(buf, 1, 8, fp) != 8)
			return -1;
		return 0;
	}
	if (new_size > 0xffffffffULL)
		return -1;
	put_be32(buf, (uint32_t)new_size);
	return fwrite(buf, 1, 4, fp) == 4 ? 0 : -1;
}

static int load_jpeg(const char *path, unsigned char **out, size_t *out_len)
{
	FILE *fp;
	long sz;
	unsigned char *buf;

	*out = NULL;
	*out_len = 0;
	fp = fopen(path, "rb");
	if (!fp)
		return -1;
	if (fseek(fp, 0, SEEK_END) != 0 || (sz = ftell(fp)) < 4 ||
	    (unsigned long)sz > MP4_COVER_JPEG_MAX) {
		fclose(fp);
		return -1;
	}
	if (fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return -1;
	}
	buf = malloc((size_t)sz);
	if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
		free(buf);
		fclose(fp);
		return -1;
	}
	fclose(fp);
	if (buf[0] != 0xff || buf[1] != 0xd8) {
		free(buf);
		return -1;
	}
	*out = buf;
	*out_len = (size_t)sz;
	return 0;
}

int mp4_attach_jpeg_cover(const char *mp4_path, const char *jpeg_path)
{
	FILE *fp;
	struct mp4_box boxes[MP4_BOX_MAX];
	struct mp4_box *moov = NULL;
	unsigned char *jpeg = NULL;
	unsigned char *udta = NULL;
	uint64_t fsize = 0;
	uint64_t new_size;
	size_t jpeg_len = 0;
	size_t udta_len;
	int count = 0;
	int scan;
	int i;
	int rc = -1;

	if (!mp4_path || !mp4_path[0] || !jpeg_path || !jpeg_path[0])
		return -1;
	fp = fopen(mp4_path, "r+b");
	if (!fp)
		return errno == ENOENT ? MP4_COVER_PENDING : -1;
	if (file_size(fp, &fsize) != 0) {
		fclose(fp);
		return -1;
	}
	scan = scan_boxes(fp, fsize, boxes, &count);
	if (scan != 0) {
		fclose(fp);
		return scan < 0 ? -1 : MP4_COVER_PENDING;
	}
	for (i = 0; i < count; ++i) {
		if (box_is(&boxes[i], "moov"))
			moov = &boxes[i];
	}
	if (!moov) {
		fclose(fp);
		return MP4_COVER_PENDING;
	}
	if (moov->size > MP4_COVER_MOOV_MAX) {
		fclose(fp);
		return -1;
	}
	if (payload_has(fp, moov, "covr")) {
		fclose(fp);
		return 0;
	}
	/* Append landed, but the moov size was not updated yet. */
	if (count > 1 && moov != &boxes[count - 1] &&
	    box_is(&boxes[count - 1], "udta") &&
	    boxes[count - 1].offset == moov->offset + moov->size &&
	    payload_has(fp, &boxes[count - 1], "covr")) {
		rc = write_moov_size(fp, moov, fsize - moov->offset);
		if (rc == 0 && fflush(fp) == 0)
			(void)fsync(fileno(fp));
		fclose(fp);
		return rc == 0 ? 0 : -1;
	}
	/* The still-photo writer leaves moov after mdat and may append free.
	 * Drop only that trailer; a sample-holding box must not move. */
	if (moov != &boxes[count - 1]) {
		for (i = 0; i < count; ++i) {
			if (&boxes[i] == moov)
				continue;
			if (boxes[i].offset > moov->offset &&
			    !box_is(&boxes[i], "free")) {
				fclose(fp);
				LOGW("[VIDEO] mp4 cover skipped, moov is not last: %s",
				     mp4_path);
				return -1;
			}
		}
	}
	if (load_jpeg(jpeg_path, &jpeg, &jpeg_len) != 0) {
		fclose(fp);
		LOGW("[VIDEO] mp4 cover jpeg unreadable: %s", jpeg_path);
		return -1;
	}
	udta = malloc(jpeg_len + 128);
	if (!udta) {
		free(jpeg);
		fclose(fp);
		return -1;
	}
	udta_len = build_udta(udta, jpeg, jpeg_len);
	free(jpeg);
	new_size = moov->size + udta_len;
	if (moov->header == 8 && new_size > 0xffffffffULL) {
		free(udta);
		fclose(fp);
		return -1;
	}
	if (moov->offset + moov->size < fsize &&
	    ftruncate(fileno(fp), (off_t)(moov->offset + moov->size)) != 0) {
		free(udta);
		fclose(fp);
		return -1;
	}
	if (fseeko(fp, (off_t)(moov->offset + moov->size), SEEK_SET) != 0 ||
	    fwrite(udta, 1, udta_len, fp) != udta_len || fflush(fp) != 0) {
		int fd = fileno(fp);

		free(udta);
		if (fd >= 0)
			(void)ftruncate(fd, (off_t)(moov->offset + moov->size));
		fclose(fp);
		return -1;
	}
	free(udta);
	if (write_moov_size(fp, moov, new_size) != 0 || fflush(fp) != 0) {
		fclose(fp);
		return -1;
	}
	(void)fsync(fileno(fp));
	fclose(fp);
	LOGI("[VIDEO] mp4 cover attached: %s", mp4_path);
	return 0;
}
