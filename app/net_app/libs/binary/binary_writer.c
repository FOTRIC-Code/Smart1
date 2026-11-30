#include "binary_writer.h"

#include <string.h>

void bin_write_le16(uint8_t *dst, uint16_t value)
{
	dst[0] = (uint8_t)(value & 0xffU);
	dst[1] = (uint8_t)((value >> 8) & 0xffU);
}

void bin_write_le32(uint8_t *dst, uint32_t value)
{
	dst[0] = (uint8_t)(value & 0xffU);
	dst[1] = (uint8_t)((value >> 8) & 0xffU);
	dst[2] = (uint8_t)((value >> 16) & 0xffU);
	dst[3] = (uint8_t)((value >> 24) & 0xffU);
}

void bin_write_le64(uint8_t *dst, uint64_t value)
{
	bin_write_le32(dst, (uint32_t)(value & 0xffffffffULL));
	bin_write_le32(dst + 4, (uint32_t)(value >> 32));
}

void bin_write_f32_le(uint8_t *dst, float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	bin_write_le32(dst, bits);
}

void bin_write_be16(uint8_t *dst, uint16_t value)
{
	dst[0] = (uint8_t)((value >> 8) & 0xffU);
	dst[1] = (uint8_t)(value & 0xffU);
}

void bin_write_be32(uint8_t *dst, uint32_t value)
{
	dst[0] = (uint8_t)((value >> 24) & 0xffU);
	dst[1] = (uint8_t)((value >> 16) & 0xffU);
	dst[2] = (uint8_t)((value >> 8) & 0xffU);
	dst[3] = (uint8_t)(value & 0xffU);
}

void bin_writer_init(bin_writer_t *writer, uint8_t *base, size_t capacity)
{
	writer->base = base;
	writer->capacity = capacity;
	writer->used = 0;
}

void bin_writer_init_count(bin_writer_t *writer)
{
	bin_writer_init(writer, NULL, SIZE_MAX);
}

size_t bin_text_len(const char *src, size_t src_size)
{
	size_t n = 0;

	if (!src)
		return 0;
	while (n < src_size && src[n] != '\0')
		n++;
	return n;
}

static int bin_writer_claim(bin_writer_t *writer, size_t size, uint8_t **slot)
{
	if (!writer || !slot || size > writer->capacity ||
	    writer->used > writer->capacity - size)
		return -1;
	*slot = writer->base ? writer->base + writer->used : NULL;
	writer->used += size;
	return 0;
}

int bin_writer_u8(bin_writer_t *writer, uint8_t value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 1, &slot) != 0)
		return -1;
	if (slot)
		*slot = value;
	return 0;
}

int bin_writer_skip(bin_writer_t *writer, size_t size)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, size, &slot) != 0)
		return -1;
	if (slot)
		memset(slot, 0, size);
	return 0;
}

int bin_writer_le16(bin_writer_t *writer, uint16_t value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 2, &slot) != 0)
		return -1;
	if (slot)
		bin_write_le16(slot, value);
	return 0;
}

int bin_writer_le32(bin_writer_t *writer, uint32_t value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 4, &slot) != 0)
		return -1;
	if (slot)
		bin_write_le32(slot, value);
	return 0;
}

int bin_writer_le64(bin_writer_t *writer, uint64_t value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 8, &slot) != 0)
		return -1;
	if (slot)
		bin_write_le64(slot, value);
	return 0;
}

int bin_writer_f32(bin_writer_t *writer, float value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 4, &slot) != 0)
		return -1;
	if (slot)
		bin_write_f32_le(slot, value);
	return 0;
}

int bin_writer_be16(bin_writer_t *writer, uint16_t value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 2, &slot) != 0)
		return -1;
	if (slot)
		bin_write_be16(slot, value);
	return 0;
}

int bin_writer_be32(bin_writer_t *writer, uint32_t value)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, 4, &slot) != 0)
		return -1;
	if (slot)
		bin_write_be32(slot, value);
	return 0;
}

int bin_writer_bytes(bin_writer_t *writer, const void *src, size_t size)
{
	uint8_t *slot;

	if (bin_writer_claim(writer, size, &slot) != 0)
		return -1;
	if (slot && size)
		memcpy(slot, src, size);
	return 0;
}

int bin_writer_text(bin_writer_t *writer, size_t field_size, const char *src,
		    size_t src_size)
{
	uint8_t *slot;
	size_t n;

	if (bin_writer_claim(writer, field_size, &slot) != 0)
		return -1;
	if (!slot)
		return 0;
	memset(slot, 0, field_size);
	n = bin_text_len(src, src_size);
	if (n > field_size)
		n = field_size;
	if (n)
		memcpy(slot, src, n);
	return 0;
}

int bin_writer_patch_le32(bin_writer_t *writer, size_t at, uint32_t value)
{
	if (!writer || at > writer->used || writer->used - at < 4)
		return -1;
	if (writer->base)
		bin_write_le32(writer->base + at, value);
	return 0;
}
