#ifndef NET_APP_IRTEK_UVC_DL_H
#define NET_APP_IRTEK_UVC_DL_H

#ifdef __cplusplus
extern "C" {
#endif

/* dlopen libIRtekUVCSDK.so when UVC is used. A missing file is taken from the OTA backup. */
int irtek_uvc_dl_open(void);

#ifdef __cplusplus
}
#endif

#endif
