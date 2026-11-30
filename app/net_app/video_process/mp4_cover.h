#ifndef NET_APP_MP4_COVER_H
#define NET_APP_MP4_COVER_H

/* 0: cover is in the file. 1: moov is not written yet. -1: refused. */
#define MP4_COVER_PENDING 1

/*
 * Store jpeg_path as the MP4 cover (moov/udta/meta/ilst/covr).
 * This helper is for the still-photo MP4 writer: moov must sit after mdat.
 * EMK recordings use emk_record_set_mp4_cover() instead.
 */
int mp4_attach_jpeg_cover(const char *mp4_path, const char *jpeg_path);

#endif
