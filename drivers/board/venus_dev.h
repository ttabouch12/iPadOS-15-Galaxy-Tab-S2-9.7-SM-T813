/* /dev/hakios-video (venus_boot.c) as programs see it */
#ifndef HAKIOS_VENUS_DEV_H
#define HAKIOS_VENUS_DEV_H
#include <stdint.h>
#include <sys/ioccom.h>

struct hakios_video_start {
	uint32_t codec;                 /* 2: H.264 */
	uint32_t width, height;
};

struct hakios_video_decode {
	uint64_t data;                  /* one picture, with start codes (Annex B) */
	uint64_t y, uv;                 /* where its picture goes (NV12) */
	uint32_t size, y_stride, uv_stride;
	uint32_t got;                   /* out: a picture came */
	uint32_t flags;                 /* out: the video core's error, 0 for none */
	uint32_t pad;
};

#define HAKIOS_VIDEO_START      _IOW('v', 1, struct hakios_video_start)
#define HAKIOS_VIDEO_DECODE     _IOWR('v', 2, struct hakios_video_decode)
#endif