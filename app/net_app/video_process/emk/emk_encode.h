#ifndef NET_APP_EMK_ENCODE_H
#define NET_APP_EMK_ENCODE_H

int emk_encode_start(void);
void emk_encode_stop(void);
void emk_encode_publish_i420(const unsigned char *i420, int width, int height,
			     unsigned int frame_no);

#endif
