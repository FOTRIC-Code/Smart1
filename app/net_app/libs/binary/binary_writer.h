#ifndef NET_APP_LIBS_BINARY_BINARY_WRITER_H
#define NET_APP_LIBS_BINARY_BINARY_WRITER_H

#include <stddef.h>
#include <stdint.h>

void bin_write_le16(uint8_t *dst, uint16_t value);
void bin_write_le32(uint8_t *dst, uint32_t value);
void bin_write_le64(uint8_t *dst, uint64_t value);
void bin_write_f32_le(uint8_t *dst, float value);
void bin_write_be16(uint8_t *dst, uint16_t value);
void bin_write_be32(uint8_t *dst, uint32_t value);

/*
 * Sequential writer. base == NULL counts bytes and stores nothing, so a
 * size pass and an encode pass share one write sequence.
 */
typedef struct bin_writer {
	uint8_t *base;
	size_t capacity;
	size_t used;
} bin_writer_t;

void bin_writer_init(bin_writer_t *writer, uint8_t *base, size_t capacity);
void bin_writer_init_count(bin_writer_t *writer);

size_t bin_text_len(const char *src, size_t src_size);

int bin_writer_u8(bin_writer_t *writer, uint8_t value);
int bin_writer_skip(bin_writer_t *writer, size_t size);
int bin_writer_le16(bin_writer_t *writer, uint16_t value);
int bin_writer_le32(bin_writer_t *writer, uint32_t value);
int bin_writer_le64(bin_writer_t *writer, uint64_t value);
int bin_writer_f32(bin_writer_t *writer, float value);
int bin_writer_be16(bin_writer_t *writer, uint16_t value);
int bin_writer_be32(bin_writer_t *writer, uint32_t value);
int bin_writer_bytes(bin_writer_t *writer, const void *src, size_t size);
int bin_writer_text(bin_writer_t *writer, size_t field_size, const char *src,
		    size_t src_size);
int bin_writer_patch_le32(bin_writer_t *writer, size_t at, uint32_t value);

#endif
