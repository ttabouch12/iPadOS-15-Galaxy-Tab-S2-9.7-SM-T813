/*
 * libhakios-video15.dylib, inside mediaserverd (iPadOS 15), where VideoToolbox decodes for every program: an H.264 decoder
 * that is the tablet's video core (/dev/hakios-video, drivers/board/venus_boot.c), registered with VideoToolbox as Apple's
 * software one is (H264SW.videocodec: VTRegisterVideoDecoderWithInfo, a CMBaseObject with a VTVideoDecoder's class). When
 * the video core is taken, or does not take a film, the decoder is not made and VideoToolbox goes on to Apple's own.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "../../drivers/board/venus_dev.h"

static void __attribute__((format(printf, 1, 2)))
say(const char *format, ...)
{
	char line[300];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	write(2, line, (size_t)(n >= (int)sizeof(line) ? (int)sizeof(line) - 1 : n));
}

/* what a CMBaseObject's class is, as H264SW's lies in the shared cache (19H422, 0x1f02418d8) */
typedef struct {
	unsigned long version, size;
	void *equal, *invalidate, *finalize, *copy_description, *copy_property, *set_property, *barrier;
} __attribute__((packed, aligned(8))) base_class;
typedef struct {
	unsigned long version;
	void *start, *decode, *copy_supported, *set_properties, *copy_serializable, *can_accept, *finish_delayed, *more[4];
} __attribute__((packed, aligned(8))) decoder_class;
struct vtable {
	unsigned long version;
	const base_class *base;
	const decoder_class *decoder;
	unsigned long one;
};

static struct {
	void *(*base_object)(void *);           /* VTVideoDecoderGetCMBaseObject */
	void *(*storage)(void *);               /* CMBaseObjectGetDerivedStorage */
	size_t (*class_id)(void);               /* VTVideoDecoderGetClassID */
	int (*create)(CFAllocatorRef, const void *, size_t, void **);           /* CMDerivedObjectCreate */
	int (*emit)(void *, void *, int, uint32_t, CVImageBufferRef);           /* VTDecoderSessionEmitDecodedFrame */
	CVPixelBufferPoolRef (*pool)(void *);
	int (*set_attributes)(void *, CFDictionaryRef);
	int (*enregister)(uint32_t, CFDictionaryRef, void *);     /* VTRegisterVideoDecoderWithInfo */
} vt;

struct decoder {
	void *session;
	int device;
	CMFormatDescriptionRef format;
	int prefix;                     /* bytes of a unit's length */
	bool headed;                    /* the parameter sets of this format have gone in */
	uint8_t *data;
	size_t room;
	unsigned said;
};

static struct decoder *
of(void *decoder)
{
	return vt.storage(vt.base_object(decoder));
}

static void
finalize(void *object)
{
	struct decoder *d = vt.storage(object);

	if (d->device >= 0) {
		close(d->device);
	}
	if (d->format != NULL) {
		CFRelease(d->format);
	}
	free(d->data);
}

static CFStringRef
copy_description(__unused void *object)
{
	return CFStringCreateCopy(NULL, CFSTR("H.264 in the tablet's video core"));
}

static int
copy_property(__unused void *object, CFStringRef key, CFAllocatorRef allocator, void *out)
{
	(void)allocator;
	if (key != NULL && out != NULL && CFEqual(key, CFSTR("UsingHardwareAcceleratedVideoDecoder"))) {
		*(CFTypeRef *)out = CFRetain(kCFBooleanTrue);
		return 0;
	}
	return kVTPropertyNotSupportedErr;
}

static int
set_property(__unused void *object, __unused CFStringRef key, __unused CFTypeRef value)
{
	return kVTPropertyNotSupportedErr;
}

static int
copy_supported(__unused void *decoder, CFDictionaryRef *out)
{
	*out = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	return 0;
}

static int
session_start(void *decoder, void *session, CMFormatDescriptionRef format)
{
	struct decoder *d = of(decoder);
	const CMVideoDimensions size = CMVideoFormatDescriptionGetDimensions(format);
	const struct hakios_video_start start = { 2, (uint32_t)size.width, (uint32_t)size.height };
	CFTypeRef full = CMFormatDescriptionGetExtension(format, kCMFormatDescriptionExtension_FullRangeVideo);
	int32_t kind = full != NULL && CFEqual(full, kCFBooleanTrue) ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange :
	    kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, width = size.width, height = size.height, align = 128;
	size_t sets = 0;

	d->session = session;
	if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 0, NULL, NULL, &sets, &d->prefix) != 0 || d->prefix < 1 || d->prefix > 4) {
		return kVTVideoDecoderUnsupportedDataFormatErr;
	}
	if (ioctl(d->device, HAKIOS_VIDEO_START, &start) != 0) {
		say("hakios: video: %d x %d not taken by the video core: %s\n", width, height, strerror(errno));
		return kVTVideoDecoderNotAvailableNowErr;
	}
	d->format = (CMFormatDescriptionRef)CFRetain(format);
	d->headed = false;

	CFNumberRef numbers[4] = { CFNumberCreate(NULL, kCFNumberSInt32Type, &kind), CFNumberCreate(NULL, kCFNumberSInt32Type, &width),
		CFNumberCreate(NULL, kCFNumberSInt32Type, &height), CFNumberCreate(NULL, kCFNumberSInt32Type, &align) };
	CFDictionaryRef none = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	const void *keys[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey,
		kCVPixelBufferBytesPerRowAlignmentKey, kCVPixelBufferIOSurfacePropertiesKey };
	const void *values[] = { numbers[0], numbers[1], numbers[2], numbers[3], none };
	CFDictionaryRef attributes = CFDictionaryCreate(NULL, keys, values, 5, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	int error = vt.set_attributes(session, attributes);

	CFRelease(attributes);
	CFRelease(none);
	for (int i = 0; i < 4; i++) {
		CFRelease(numbers[i]);
	}
	say("hakios: video: %d x %d IN THE VIDEO CORE (%d)\n", width, height, error);
	return error;
}

static bool
add(struct decoder *d, size_t *used, const void *bytes, size_t size)
{
	if (*used + size + 4 > d->room) {
		size_t room = (*used + size + 4) * 2;
		uint8_t *more = realloc(d->data, room);

		if (more == NULL) {
			return false;
		}
		d->data = more;
		d->room = room;
	}
	memcpy(d->data + *used, "\0\0\0\1", 4);
	memcpy(d->data + *used + 4, bytes, size);
	*used += size + 4;
	return true;
}

static int
decode_frame(void *decoder, void *frame, CMSampleBufferRef sample, uint32_t flags, uint32_t *info)
{
	struct decoder *d = of(decoder);
	CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample), whole = NULL;
	CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
	CVPixelBufferRef picture = NULL;
	char *bytes = NULL;
	size_t length = 0, used = 0;
	int error = 0;

	(void)flags;
	if (format != NULL && format != d->format && !CFEqual(format, d->format)) {
		CFRetain(format);
		CFRelease(d->format);
		d->format = format;
		d->headed = false;
	}
	if (block == NULL || CMBlockBufferCreateContiguous(NULL, block, NULL, NULL, 0, 0, 0, &whole) != 0 ||
	    CMBlockBufferGetDataPointer(whole, 0, NULL, &length, &bytes) != 0) {
		error = kVTVideoDecoderBadDataErr;
	}
	for (size_t at = 0; error == 0 && at + (size_t)d->prefix < length; ) {
		size_t unit = 0;

		for (int i = 0; i < d->prefix; i++) {
			unit = unit << 8 | (uint8_t)bytes[at + (size_t)i];
		}
		at += (size_t)d->prefix;
		if (unit == 0 || unit > length - at) {
			error = unit == 0 ? 0 : kVTVideoDecoderBadDataErr;
			break;
		}
		/* the parameter sets ahead of the first unit of a new format, and of every IDR */
		if (!d->headed || (bytes[at] & 31) == 5) {
			const uint8_t *set;
			size_t size, count = 1;

			for (size_t i = 0; i < count && (used == 0 || !d->headed); i++) {
				if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(d->format, i, &set, &size, &count, NULL) != 0 ||
				    !add(d, &used, set, size)) {
					error = kVTVideoDecoderBadDataErr;
					break;
				}
			}
			d->headed = true;
		}
		if (error == 0 && !add(d, &used, bytes + at, unit)) {
			error = kVTAllocationFailedErr;
		}
		at += unit;
	}
	if (whole != NULL) {
		CFRelease(whole);
	}
	if (error == 0) {
		error = CVPixelBufferPoolCreatePixelBuffer(NULL, vt.pool(d->session), &picture);
	}
	if (error == 0 && (error = CVPixelBufferLockBaseAddress(picture, 0)) == 0) {
		struct hakios_video_decode call = {
			.data = (uintptr_t)d->data, .size = (uint32_t)used,
			.y = (uintptr_t)CVPixelBufferGetBaseAddressOfPlane(picture, 0),
			.uv = (uintptr_t)CVPixelBufferGetBaseAddressOfPlane(picture, 1),
			.y_stride = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(picture, 0),
			.uv_stride = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(picture, 1),
		};

		if (ioctl(d->device, HAKIOS_VIDEO_DECODE, &call) != 0) {
			error = kVTVideoDecoderMalfunctionErr;
			if (d->said++ < 10) {
				say("hakios: video: a picture not decoded: %s\n", strerror(errno));
			}
		} else if (!call.got) {
			error = kVTVideoDecoderBadDataErr;
			if (d->said++ < 10) {
				say("hakios: video: no picture out of %zu bytes (flags %#x)\n", used, call.flags);
			}
		}
		CVPixelBufferUnlockBaseAddress(picture, 0);
	}
	if (error == 0) {
		const CFStringRef keys[] = { kCVImageBufferColorPrimariesKey, kCVImageBufferTransferFunctionKey, kCVImageBufferYCbCrMatrixKey,
			kCVImageBufferCleanApertureKey, kCVImageBufferPixelAspectRatioKey };

		for (int i = 0; i < 5; i++) {
			CFTypeRef value = CMFormatDescriptionGetExtension(d->format, keys[i]);

			if (value != NULL) {
				CVBufferSetAttachment(picture, keys[i], value, kCVAttachmentMode_ShouldPropagate);
			}
		}
	}
	vt.emit(d->session, frame, error, error ? kVTDecodeInfo_FrameDropped : 0, error ? NULL : picture);
	if (picture != NULL) {
		CVPixelBufferRelease(picture);
	}
	if (info != NULL) {
		*info = 0;
	}
	return 0;
}

static Boolean
can_accept(void *decoder, CMFormatDescriptionRef format)
{
	struct decoder *d = of(decoder);
	CMVideoDimensions was, is;
	int prefix = 0;

	if (d->format == NULL || CMFormatDescriptionGetMediaSubType(format) != kCMVideoCodecType_H264) {
		return false;
	}
	was = CMVideoFormatDescriptionGetDimensions(d->format);
	is = CMVideoFormatDescriptionGetDimensions(format);
	return was.width == is.width && was.height == is.height &&
	       CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 0, NULL, NULL, NULL, &prefix) == 0 && prefix == d->prefix;
}

static const base_class base = {
	.version = 1, .size = sizeof(struct decoder), .finalize = finalize, .copy_description = copy_description,
	.copy_property = copy_property, .set_property = set_property,
};
static const decoder_class ours = {
	.version = 1, .start = session_start, .decode = decode_frame, .copy_supported = copy_supported, .can_accept = can_accept,
};
static const struct vtable table = { 0, &base, &ours, 1 };

/* CreateInstance(codec, allocator, out): the device is the reservation, one at a time */
static int
create_instance(__unused uint32_t codec, CFAllocatorRef allocator, void **out)
{
	int device = open("/dev/hakios-video", O_RDWR | O_CLOEXEC), error;
	struct decoder *d;

	*out = NULL;
	if (device < 0) {
		say("hakios: video: the video core: %s; Apple's decoder it is\n", strerror(errno));
		return kVTVideoDecoderNotAvailableNowErr;
	}
	if ((error = vt.create(allocator, &table, vt.class_id(), out)) != 0) {
		close(device);
		return error;
	}
	d = vt.storage(*out);                   /* (a VTVideoDecoder is its base object) */
	memset(d, 0, sizeof(*d));
	d->device = device;
	return 0;
}

/* ---- boot-arg vt_test=1: the kernel's test film through VideoToolbox, as a player would --------------------------------- */

static unsigned test_got, test_wrong, test_same, test_frames;
static const uint32_t *test_want;                /* the reference decoder's hashes, in the order shown; NULL: only the time is measured */
static uint8_t test_used[600];

static void
test_picture(__unused void *a, void *source, OSStatus status, __unused VTDecodeInfoFlags flags, CVImageBufferRef image,
    __unused CMTime at, __unused CMTime for_)
{
	if (status != 0 || image == NULL) {
		if (test_wrong++ < 5) {
			say("hakios: vt_test: picture %ld: %d\n", (long)source, (int)status);
		}
		return;
	}
	test_got++;
	if (test_want != NULL && CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) == 0) {
		uint32_t h = 2166136261u;

		for (size_t plane = 0; plane < 2; plane++) {
			const uint8_t *row = CVPixelBufferGetBaseAddressOfPlane(image, plane);
			const size_t rows = CVPixelBufferGetHeight(image) / (plane + 1), words = CVPixelBufferGetWidth(image) / 4;

			for (size_t y = 0; y < rows; y++, row += CVPixelBufferGetBytesPerRowOfPlane(image, plane)) {
				for (size_t x = 0; x < words; x++) {
					h = (h ^ ((const uint32_t *)(const void *)row)[x]) * 16777619u;
				}
			}
		}
		CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
		for (unsigned i = 0; i < test_frames && i < sizeof(test_used); i++) {
			if (!test_used[i] && test_want[i] == h) {
				test_used[i] = 1;
				test_same++;
				break;
			}
		}
	}
}

static void *
test_film(const char *path, bool compare)
{
	int fd;
	struct stat st;
	uint32_t *head;
	const uint32_t *lengths;
	const uint8_t *unit, *sets[8];
	size_t sizes[8], count = 0;
	CMVideoFormatDescriptionRef format = NULL;
	VTDecompressionSessionRef session = NULL;
	mach_timebase_info_data_t base_;
	uint64_t began;
	int error;

	test_got = test_wrong = test_same = 0;
	memset(test_used, 0, sizeof(test_used));
	fd = open(path, O_RDONLY);
	if (fd < 0 || fstat(fd, &st) != 0 || (head = malloc((size_t)st.st_size)) == NULL ||
	    read(fd, head, (size_t)st.st_size) != st.st_size) {
		say("hakios: vt_test: no film (%s)\n", strerror(errno));
		return NULL;
	}
	const uint32_t frames = head[3];

	test_frames = frames;
	test_want = compare ? head + 4 : NULL;
	lengths = head + 4 + frames;
	unit = (const uint8_t *)(lengths + frames);
	mach_timebase_info(&base_);
	began = mach_absolute_time();
	for (uint32_t f = 0; f < frames; unit += lengths[f], f++) {
		/* start codes out, lengths in */
		uint8_t *sample = malloc(lengths[f] + 64);
		size_t used = 0, at = 0, n = lengths[f];
		CMBlockBufferRef block = NULL;
		CMSampleBufferRef buffer = NULL;

		while (at + 3 < n) {
			size_t start, end;

			while (at + 3 <= n && !(unit[at] == 0 && unit[at + 1] == 0 && unit[at + 2] == 1)) {
				at++;
			}
			start = at + 3;
			for (end = start; end + 3 <= n && !(unit[end] == 0 && unit[end + 1] == 0 && unit[end + 2] <= 1); end++) {
			}
			if (end + 3 > n) {
				end = n;
			}
			if (start >= n) {
				break;
			}
			at = end;
			if (((unit[start] & 31) == 7 || (unit[start] & 31) == 8)) {
				if (format == NULL && count < 8) {
					sets[count] = unit + start;
					sizes[count++] = end - start;
				}
				continue;
			}
			sample[used] = 0; sample[used + 1] = (uint8_t)((end - start) >> 16);
			sample[used + 2] = (uint8_t)((end - start) >> 8); sample[used + 3] = (uint8_t)(end - start);
			memcpy(sample + used + 4, unit + start, end - start);
			used += 4 + end - start;
		}
		if (format == NULL) {
			VTDecompressionOutputCallbackRecord record = { test_picture, NULL };

			error = CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, count, sets, sizes, 4, &format);
			if (error == 0) {
				error = VTDecompressionSessionCreate(NULL, format, NULL, NULL, &record, &session);
			}
			say("hakios: vt_test: %u x %u, %u pictures, %zu parameter sets: a session %d\n", head[1], head[2], frames, count, error);
			if (error != 0) {
				return NULL;
			}
			began = mach_absolute_time();
		}
		CMBlockBufferCreateWithMemoryBlock(NULL, sample, used, kCFAllocatorMalloc, NULL, 0, used, 0, &block);
		CMSampleBufferCreateReady(NULL, block, format, 1, 0, NULL, 1, &used, &buffer);
		error = VTDecompressionSessionDecodeFrame(session, buffer, 0, (void *)(long)f, NULL);
		if (error != 0 && test_wrong++ < 5) {
			say("hakios: vt_test: frame %u: %d\n", f, error);
		}
		CFRelease(buffer);
		CFRelease(block);
	}
	VTDecompressionSessionWaitForAsynchronousFrames(session);
	const double ms = (double)(mach_absolute_time() - began) * base_.numer / base_.denom / 1e6;

	say("hakios: vt_test: %u OF %u PICTURES THROUGH VIDEOTOOLBOX in %.0f ms (%.1f a second), %u wrong\n", test_got, frames, ms,
	    frames * 1000. / ms, test_wrong);
	if (compare) {
		say("hakios: vt_test: %u OF %u THE SAME TO THE BIT as the reference decoder's\n", test_same, frames);
	}
	VTDecompressionSessionInvalidate(session);
	CFRelease(session);
	CFRelease(format);
	free(head);
	close(fd);
	return NULL;
}

static void *
test(__unused void *nothing)
{
	sleep(20);
	for (int i = 0; i < 4; i++) {
		(void)test_film(i < 2 ? "/private/var/hakios/venus-test.vec" : "/private/var/hakios/venus-test2.vec", i & 1);
	}
	return NULL;
}

__attribute__((constructor))
static void
video15_init(void)
{
	void *v = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW);
	void *cm = dlopen("/System/Library/Frameworks/CoreMedia.framework/CoreMedia", RTLD_NOW);
	const char *name = getprogname();
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	int status;

	if (name == NULL || strcmp(name, "mediaserverd") != 0 || access("/dev/hakios-video", F_OK) != 0) {
		return;
	}
	vt.base_object = dlsym(v, "VTVideoDecoderGetCMBaseObject");
	vt.class_id = dlsym(v, "VTVideoDecoderGetClassID");
	vt.emit = dlsym(v, "VTDecoderSessionEmitDecodedFrame");
	vt.pool = dlsym(v, "VTDecoderSessionGetPixelBufferPool");
	vt.set_attributes = dlsym(v, "VTDecoderSessionSetPixelBufferAttributes");
	vt.enregister = dlsym(v, "VTRegisterVideoDecoderWithInfo");
	vt.storage = dlsym(cm, "CMBaseObjectGetDerivedStorage");
	vt.create = dlsym(cm, "CMDerivedObjectCreate");
	if (!vt.base_object || !vt.class_id || !vt.emit || !vt.pool || !vt.set_attributes || !vt.enregister || !vt.storage || !vt.create) {
		say("hakios: video: VideoToolbox is not as it was: no decoder\n");
		return;
	}
	CFStringRef *hardware = dlsym(v, "kVTVideoDecoder_IsHardwareAccelerated");
	const void *key = hardware != NULL ? *hardware : CFSTR("IsHardwareAccelerated"), *value = kCFBooleanTrue;
	CFDictionaryRef info = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	status = vt.enregister(kCMVideoCodecType_H264, info, (void *)create_instance);
	say("hakios: video: the video core's H.264 decoder registered with VideoToolbox (%d)\n", status);
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0 && strstr(arguments, "vt_test=1") != NULL) {
		pthread_t thread;

		pthread_create(&thread, NULL, test, NULL);
		pthread_detach(thread);
	}
}