/*
 * touch15.c: the touch screen for Darwin 21's backboardd (iPadOS 15): the touch part of userland/src/inject26.c.
 *
 * This library gives backboardd a "virtual" HID service that turns the samples of /dev/hakios-touch
 * into the events Apple's driver would have sent.
 *
 * Only public-ish IOKit HID calls are used.
 */

#include "ios.h"
#include "../../include/board/input.h"

#define PREFIX          "hakios: "
#define PREFIX15        "hakios15: "
_Static_assert(sizeof(PREFIX15) - sizeof(PREFIX) == 2, "two bytes are kept free for the longer prefix");

static void
say(const char *format, ...)
{
	char line[768];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line) - 2, format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 3) {
		n = sizeof(line) - 3;
	}
	if (n > (int)sizeof(PREFIX) - 1 && strncmp(line, PREFIX, sizeof(PREFIX) - 1) == 0) {
		memmove(line + sizeof(PREFIX15) - 1, line + sizeof(PREFIX) - 1, (size_t)n - (sizeof(PREFIX) - 1) + 1);
		memcpy(line, PREFIX15, sizeof(PREFIX15) - 1);
		n += (int)(sizeof(PREFIX15) - sizeof(PREFIX));
		if (n > (int)sizeof(line) - 1) {
			n = sizeof(line) - 1;
		}
	}
	{
		int console = open("/dev/console", O_WRONLY | O_NOCTTY);

		write(console >= 0 ? console : 2, line, (size_t)n);
		if (console >= 0) {
			close(console);
		}
	}
}


/* IOKit's HID event system, the part that has no public header on Darwin */
typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDEventSystemClient *IOHIDEventSystemClientRef;
typedef struct __IOHIDServiceClient *IOHIDServiceClientRef;

/* IOHIDVirtualServiceClientCallbacksV2 */
struct virtual_service_callbacks {
	uint64_t version;               /* 2 */
	void (*notification)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, CFDictionaryRef property);
	Boolean (*setProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key, CFTypeRef value);
	CFTypeRef (*copyProperty)(void *target, void *refcon, IOHIDServiceClientRef service, CFStringRef key);
	IOHIDEventRef (*copyEvent)(void *target, void *refcon, IOHIDServiceClientRef service, uint32_t type, IOHIDEventRef matching, uint32_t options);
	int (*setOutputEvent)(void *target, void *refcon, IOHIDServiceClientRef service, IOHIDEventRef event);
	CFTypeRef (*copyMatchingEvent)(void *target, void *refcon, IOHIDServiceClientRef service, CFDictionaryRef matching);
};

extern IOHIDEventSystemClientRef IOHIDEventSystemClientCreateWithType(CFAllocatorRef allocator, int type, CFDictionaryRef attributes);
extern void IOHIDEventSystemClientScheduleWithDispatchQueue(IOHIDEventSystemClientRef client, dispatch_queue_t queue);
extern IOHIDServiceClientRef IOHIDVirtualServiceClientCreateWithCallbacks(IOHIDEventSystemClientRef client, CFDictionaryRef attributes,
    const struct virtual_service_callbacks *callbacks, void *target, void *refcon);
extern Boolean IOHIDVirtualServiceClientRemove(IOHIDServiceClientRef service);
extern Boolean IOHIDVirtualServiceClientDispatchEvent(IOHIDServiceClientRef service, IOHIDEventRef event);
extern IOHIDEventRef IOHIDEventCreateDigitizerEvent(CFAllocatorRef allocator, uint64_t time, uint32_t transducer, uint32_t index,
    uint32_t identity, uint32_t event_mask, uint32_t button_mask, double x, double y, double z, double tip_pressure,
    double barrel_pressure, double twist, Boolean range, Boolean touch, uint32_t options);
extern IOHIDEventRef IOHIDEventCreateDigitizerFingerEvent(CFAllocatorRef allocator, uint64_t time, uint32_t index, uint32_t identity,
    uint32_t event_mask, double x, double y, double z, double tip_pressure, double twist, Boolean range, Boolean touch,
    uint32_t options);
extern IOHIDEventRef IOHIDEventCreateKeyboardEvent(CFAllocatorRef allocator, uint64_t time, uint32_t usage_page, uint32_t usage,
    Boolean down, uint32_t options);
extern void IOHIDEventAppendEvent(IOHIDEventRef parent, IOHIDEventRef child, uint32_t options);
extern void IOHIDEventSetIntegerValue(IOHIDEventRef event, uint32_t field, CFIndex value);

#define HID_CLIENT_SIMPLE               4       /* a client that only sends */
#define HID_PAGE_DIGITIZER              0x0d
#define HID_USAGE_TOUCH_SCREEN          0x04
#define HID_PAGE_CONSUMER               0x0c
#define HID_USAGE_CONSUMER_CONTROL      0x01
#define DIGITIZER_HAND                  3       /* kIOHIDDigitizerTransducerTypeHand */
#define DIGITIZER_RANGE                 0x1     /* event mask: what has changed */
#define DIGITIZER_TOUCH                 0x2
#define DIGITIZER_POSITION              0x4
#define DIGITIZER_FROM_EDGE_TIP         0x800   /* not a change: this finger came in over an edge of the screen */
#define FIELD_IS_BUILT_IN               0x4
#define FIELD_DIGITIZER_DISPLAY_INTEGRATED 0xb0019

#define MAX_FINGERS     10

/*
 * A finger that lands this close to an edge of the screen (a fraction of the width or the height)
 * is said to have come in over that edge.
 */
#define EDGE_SIDE       (16.0 / 402)
#define EDGE_TOP        (16.0 / 874)
#define EDGE_BOTTOM     (34.0 / 874)

static struct {
	bool touching, edge;
	double x, y;
} fingers[MAX_FINGERS];

static CFNumberRef
number(int value)
{
	return CFNumberCreate(NULL, kCFNumberIntType, &value);
}

/* A service of ours (the callbacks' refcon): what it says of itself, and whether the event server has taken it. */
struct service {
	CFMutableDictionaryRef properties;
	volatile bool opened;
};

/* The properties of a service of ours; the event server asks for them one at a time. */
static CFTypeRef
service_copy_property(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, CFStringRef key)
{
	static CFMutableSetRef asked;
	CFTypeRef value = CFDictionaryGetValue(((struct service *)refcon)->properties, key);

	if (asked == NULL) {
		asked = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
	}
	if (value == NULL && !CFSetContainsValue(asked, key) && CFSetGetCount(asked) < 40) {
		char name[96] = "?";

		CFSetAddValue(asked, key);
		CFStringGetCString(key, name, sizeof(name), kCFStringEncodingUTF8);
		say("hakios: input: the event server asks for property \"%s\", which we do not have\n", name);
	}
	return value ? CFRetain(value) : NULL;
}

static Boolean
service_set_property(__unused void *target, void *refcon, __unused IOHIDServiceClientRef service, CFStringRef key,
    CFTypeRef value)
{
	/* the last thing the event server does when it opens a service; see make_service() */
	if (key != NULL && value != NULL && CFEqual(key, CFSTR("DeviceOpenedByEventSystem")) &&
	    CFGetTypeID(value) == CFBooleanGetTypeID() && CFBooleanGetValue(value)) {
		((struct service *)refcon)->opened = true;
	}
	return true;
}

static void
service_notification(__unused void *target, __unused void *refcon, __unused IOHIDServiceClientRef service,
    __unused uint32_t type, __unused CFDictionaryRef property)
{
}

static const struct virtual_service_callbacks service_callbacks = {
	.version = 2, .notification = service_notification, .setProperty = service_set_property,
	.copyProperty = service_copy_property,
};

/*
 * A HID service of ours inside the event server: built in, with one usage.
 */
static IOHIDServiceClientRef
make_service(const char *product, int page, int usage, bool display)
{
	IOHIDServiceClientRef service = NULL;
	CFMutableDictionaryRef properties = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFMutableDictionaryRef pair = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
	    &kCFTypeDictionaryValueCallBacks);
	CFStringRef name = CFStringCreateWithCString(NULL, product, kCFStringEncodingUTF8);
	CFNumberRef page_number = number(page), usage_number = number(usage), zero = number(0);
	CFArrayRef pairs;

	CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), page_number);
	CFDictionarySetValue(pair, CFSTR("DeviceUsage"), usage_number);
	pairs = CFArrayCreate(NULL, (const void **)&pair, 1, &kCFTypeArrayCallBacks);
	CFDictionarySetValue(properties, CFSTR("PrimaryUsagePage"), page_number);
	CFDictionarySetValue(properties, CFSTR("PrimaryUsage"), usage_number);
	CFDictionarySetValue(properties, CFSTR("DeviceUsagePage"), page_number);
	CFDictionarySetValue(properties, CFSTR("DeviceUsage"), usage_number);
	CFDictionarySetValue(properties, CFSTR("DeviceUsagePairs"), pairs);
	CFDictionarySetValue(properties, CFSTR("Built-In"), kCFBooleanTrue);
	CFDictionarySetValue(properties, CFSTR("Transport"), CFSTR("SPI"));
	CFDictionarySetValue(properties, CFSTR("Manufacturer"), CFSTR("HakiOS"));
	CFDictionarySetValue(properties, CFSTR("Product"), name);
	CFDictionarySetValue(properties, CFSTR("VendorID"), zero);
	CFDictionarySetValue(properties, CFSTR("ProductID"), zero);
	if (display) {
		CFDictionarySetValue(properties, CFSTR("DisplayIntegrated"), kCFBooleanTrue);
	}
	CFRelease(name);
	CFRelease(page_number);
	CFRelease(usage_number);
	CFRelease(zero);
	CFRelease(pairs);
	CFRelease(pair);
	/*
	 * Until it is open, however long that takes: without it there is no touch and no button. Each attempt with a
	 * connection and a state of its own (an attempt given up may still be opened late), and more patient than the one before.
	 */
	for (int attempt = 1;; attempt++) {
		struct service *made = calloc(1, sizeof(*made));
		IOHIDEventSystemClientRef client = IOHIDEventSystemClientCreateWithType(NULL, HID_CLIENT_SIMPLE, NULL);

		if (made != NULL && client != NULL) {
			made->properties = properties;
			IOHIDEventSystemClientScheduleWithDispatchQueue(client, dispatch_queue_create("hakios.input", NULL));
			service = IOHIDVirtualServiceClientCreateWithCallbacks(client, properties, &service_callbacks, NULL, made);
		}
		for (int tenths = 0; service != NULL && tenths < (attempt < 5 ? attempt * 20 : 100) && !made->opened; tenths++) {
			usleep(100000);
		}
		if (service != NULL && made->opened) {
			break;
		}
		say("hakios: input: the event server has not opened \"%s\" (attempt %d%s): making it again\n", product, attempt,
		    client == NULL ? ", no client" : service == NULL ? ", no service" : "");
		if (service != NULL) {
			IOHIDVirtualServiceClientRemove(service);
			service = NULL;         /* (not released, nor its client and state: calls for it may be on their way) */
		}
		sleep(1);
	}
	return service;
}

static pthread_mutex_t touch_lock = PTHREAD_MUTEX_INITIALIZER;

static void
send_touch_locked(IOHIDServiceClientRef screen, const struct hakios_touch *t)
{
	uint32_t change = t->type == HAKIOS_TOUCH_MOVE ? DIGITIZER_POSITION : DIGITIZER_RANGE | DIGITIZER_TOUCH;
	IOHIDEventRef hand, finger;
	bool any = false;
	unsigned f = t->finger;

	if (f >= MAX_FINGERS || (t->type != HAKIOS_TOUCH_DOWN && !fingers[f].touching)) {
		return;
	}
	fingers[f].touching = t->type != HAKIOS_TOUCH_UP;
	fingers[f].x = t->x / 65535.0;
	fingers[f].y = t->y / 65535.0;
	if (t->type == HAKIOS_TOUCH_DOWN) {
		fingers[f].edge = fingers[f].x < EDGE_SIDE || fingers[f].x > 1 - EDGE_SIDE || fingers[f].y < EDGE_TOP ||
		    fingers[f].y > 1 - EDGE_BOTTOM;
	}
	for (unsigned i = 0; i < MAX_FINGERS; i++) {
		any |= fingers[i].touching;
	}

	hand = IOHIDEventCreateDigitizerEvent(NULL, t->time, DIGITIZER_HAND, 0, 0, change & ~DIGITIZER_RANGE, 0, fingers[f].x,
	    fingers[f].y, 0, 0, 0, 0, any, any, 0);
	IOHIDEventSetIntegerValue(hand, FIELD_DIGITIZER_DISPLAY_INTEGRATED, 1);
	IOHIDEventSetIntegerValue(hand, FIELD_IS_BUILT_IN, 1);
	for (unsigned i = 0; i < MAX_FINGERS; i++) {
		if (!fingers[i].touching && i != f) {
			continue;
		}
		finger = IOHIDEventCreateDigitizerFingerEvent(NULL, t->time, i + 1, i + 2,
		    (i == f ? change : 0) | (fingers[i].edge ? DIGITIZER_FROM_EDGE_TIP : 0), fingers[i].x, fingers[i].y, 0,
		    fingers[i].touching ? 1.0 : 0.0, 0, fingers[i].touching, fingers[i].touching, 0);
		IOHIDEventSetIntegerValue(finger, FIELD_DIGITIZER_DISPLAY_INTEGRATED, 1);
		IOHIDEventAppendEvent(hand, finger, 0);
		CFRelease(finger);
	}
	IOHIDVirtualServiceClientDispatchEvent(screen, hand);
	CFRelease(hand);
}

static void
send_touch(IOHIDServiceClientRef screen, const struct hakios_touch *t)
{
	pthread_mutex_lock(&touch_lock);
	send_touch_locked(screen, t);
	pthread_mutex_unlock(&touch_lock);
}

/*
 * /dev/hakios-touch, opened for reading.
 */
static int
open_touch_device(void)
{
	int device;
	bool said = false;

	while ((device = open(HAKIOS_TOUCH_DEVICE, O_RDONLY)) < 0 && (errno == EBUSY || errno == EINTR)) {
		if (errno == EBUSY && !said) {
			say("hakios: input: %s: %s: waiting for the other reader to let it go\n", HAKIOS_TOUCH_DEVICE, strerror(errno));
			said = true;
		}
		sleep(1);
	}
	if (device < 0) {
		say("hakios: input: %s: %s\n", HAKIOS_TOUCH_DEVICE, strerror(errno));
	} else if (said) {
		say("hakios: input: %s: ours now\n", HAKIOS_TOUCH_DEVICE);
	}
	return device;
}

/* the tablet's keys, which come on the same device as the touches */
static void
send_button(IOHIDServiceClientRef buttons, const struct hakios_touch *t)
{
	static const uint32_t usages[] = {
		[HAKIOS_BUTTON_LOCK] = 0x30, [HAKIOS_BUTTON_VOLUME_UP] = 0xe9, [HAKIOS_BUTTON_VOLUME_DOWN] = 0xea,
		[HAKIOS_BUTTON_HOME] = 0x40,
	};
	IOHIDEventRef event;

	if (t->finger >= sizeof(usages) / sizeof(usages[0]) || usages[t->finger] == 0) {
		return;
	}
	event = IOHIDEventCreateKeyboardEvent(NULL, t->time, HID_PAGE_CONSUMER, usages[t->finger], t->type == HAKIOS_BUTTON_DOWN, 0);
	IOHIDEventSetIntegerValue(event, FIELD_IS_BUILT_IN, 1);
	IOHIDVirtualServiceClientDispatchEvent(buttons, event);
	CFRelease(event);
}

static void *
input_thread(__unused void *arg)
{
	IOHIDServiceClientRef screen, buttons;
	struct hakios_touch t;

	pthread_setname_np("hakios input");
	screen = make_service("HakiOS touch screen", HID_PAGE_DIGITIZER, HID_USAGE_TOUCH_SCREEN, true);
	buttons = make_service("HakiOS buttons", HID_PAGE_CONSUMER, HID_USAGE_CONSUMER_CONTROL, false);
	say("hakios: input: touch screen service %p, buttons %p\n", (void *)screen, (void *)buttons);

	for (;;) {
		int device = open_touch_device();

		if (device < 0) {
			sleep(1);
			continue;
		}
		while (read(device, &t, sizeof(t)) == (long)sizeof(t)) {
			if (t.type == HAKIOS_BUTTON_DOWN || t.type == HAKIOS_BUTTON_UP) {
				say("hakios: input: button %u %s\n", t.finger, t.type == HAKIOS_BUTTON_DOWN ? "DOWN" : "UP");
				if (buttons != NULL) {
					send_button(buttons, &t);
				}
				continue;
			}
			if (t.type != HAKIOS_TOUCH_MOVE) {
				say("hakios: input: %s finger %u at %u %u\n", t.type == HAKIOS_TOUCH_DOWN ? "DOWN" : "UP  ", t.finger, t.x, t.y);
			}
			send_touch(screen, &t);
		}
		close(device);
		sleep(1);
	}
}

static void
input_start(void)
{
	pthread_t thread;

	if (pthread_create(&thread, NULL, input_thread, NULL) == 0) {
		pthread_detach(thread);
	}
}

/*
 * In SpringBoard: the idle timer dims the screen and locks a day later (the idea and the method are
 * components/brightness/inject_backlight.c's). The power key still turns the screen off and on.
 */
typedef double (*timeout_fn)(void *self, void *selector, double base);
static timeout_fn original_timeout;

static double
longer_timeout(void *self, void *selector, double base)
{
	double t = original_timeout(self, selector, base);

	return t > 0 ? t + 24 * 60 * 60 : t;
}

static void
idle_timer_start(void)
{
	void *timer = objc_getClass("SBBacklightIdleTimer");
	void *method = timer ? class_getInstanceMethod(timer, sel_registerName("_effectiveTimeoutForBaseTimeout:")) : NULL;
	const char *types = method ? method_getTypeEncoding(method) : "none";

	if (method == NULL || types[0] != 'd') {
		say("hakios: SpringBoard: no idle timer method (%s): the screen will sleep\n", types);
		return;
	}
	original_timeout = (timeout_fn)method_getImplementation(method);
	method_setImplementation(method, (void *)longer_timeout);
	say("hakios: SpringBoard: the screen dims and sleeps a day later\n");
}

/*
 * In SpringBoard, as userland/src/inject26.c and inject_sb.c have it: this tablet is no Apple device, nothing can activate it
 * and it has no network, so the setup assistant ends at "Connect to Mac or PC". Activated (2, at SBLockdownManager's _state),
 * and never in need of the assistant (reason 0).
 */
static bool (*original_setup_reason)(void *self, void *selector, unsigned long reason);

static void
activated(void *self, __unused void *selector)
{
	*(int *)((char *)self + 8) = 2;
}

static bool
not_bricked(__unused void *self, __unused void *selector)
{
	return false;
}

static bool
no_setup(void *self, void *selector, unsigned long reason)
{
	if (reason != 0) {
		say("hakios: SpringBoard wants the setup assistant (reason %lu): refused\n", reason);
	}
	return original_setup_reason(self, selector, 0);
}

static void *
replace(const char *class_name, const char *selector, void *with)
{
	void *class = objc_getClass(class_name);
	void *method = class ? class_getInstanceMethod(class, sel_registerName(selector)) : NULL;

	if (method == NULL) {
		say("hakios: SpringBoard: no -[%s %s]\n", class_name, selector);
		return NULL;
	}
	return method_setImplementation(method, with);
}

static void
setup_skip(void)
{
	void *class = objc_getClass("SBSetupManager");
	void *method = class ? class_getInstanceMethod(class, sel_registerName("_setSetupRequiredReason:")) : NULL;

	replace("SBLockdownManager", "_setupActivationState", (void *)activated);
	replace("SBLockdownManager", "brickedDevice", (void *)not_bricked);
	if (method != NULL) {
		original_setup_reason = (bool (*)(void *, void *, unsigned long))method_getImplementation(method);
		replace("SBSetupManager", "_setSetupRequiredReason:", (void *)no_setup);
		say("hakios: SpringBoard: no setup assistant\n");
	}
}

/*
 * In SpringBoard: light text over the wallpaper (icon labels, clock, status bar), as an iPad has over the wallpaper it comes with. Here
 * what works out a wallpaper's brightness (SBRendererService) ends without a Metal device, and since the data volume lasts what was
 * made of that stays too: dark text, purple where it takes its colour from what is behind it.
 */
extern void *objc_msgSend(void);

static void *
light_text(__unused void *self, __unused void *selector, __unused long variant)
{
	return ((void *(*)(void *, void *, long))objc_msgSend)(objc_getClass("_UILegibilitySettings"),
	           sel_registerName("sharedInstanceForStyle:"), 1);
}

/*
 * The status bar's Wi-Fi sign: shown when Wi-Fi is on, joined and "the primary interface" (SBSystemStatusWifiDataProvider's
 * _updateWifiActive); that last is not so here (the USB network beside it, it seems), and nothing else connects this tablet.
 */
static bool
wifi_is_primary(__unused void *self, __unused void *selector)
{
	return true;
}

static void
light_text_start(void)
{
	replace("SBWiFiManager", "isPrimaryInterface", (void *)wifi_is_primary);
	replace("SBWallpaperController", "legibilitySettingsForVariant:", (void *)light_text);
	replace("SBWallpaperViewController", "legibilitySettingsForVariant:", (void *)light_text);
	replace("SBWallpaperLegibilitySettingsProvider", "legibilitySettings", (void *)light_text);
	replace("SBFWallpaperView", "legibilitySettings", (void *)light_text);
}

/*
 * An OpenGL ES library for CoreAnimation (userland/userland/src/eagl.c, Mesa behind it), where the kernel has put one and has
 * a GPU (the service HakiosGPU), or with boot-arg gl=1 (Mesa's software driver: for QEMU); gl=0: never. Without a Metal
 * device CA::WindowServer::EAGLServer::renderer() makes an EAGLContext, which the library stands behind, if CoreAnimation
 * has been told that it may (CA_ENABLE_OGL; the flag it sets, for 19H422's QuartzCore, should it have looked already).
 */
extern void *dlopen(const char *path, int mode);
extern void *dlsym(void *handle, const char *symbol);
extern char *dlerror(void);
extern int access(const char *path, int mode);
extern int setenv(const char *name, const char *value, int overwrite);
extern char *strstr(const char *in, const char *what);
extern int sysctlbyname(const char *name, void *old, size_t *oldlen, void *new_value, size_t newlen);
#define RTLD_NOW        2
#define RTLD_DEFAULT    ((void *)-2)
#define R_OK            4
#define GL_LIBRARY      "/private/var/hakios/libhakios-gl.dylib"
#define CA_OGL_FLAG     0x1f3737bb1ul
#define CA_OGL_KNOWN    0x1c079a078ul           /* glBindTexture there, for the shared cache's slide */

static void
opengl_es(void)
{
	char arguments[1024] = "";
	size_t size = sizeof(arguments) - 1;
	const char *argument;
	int wanted = -1;
	void *known;

	if (access(GL_LIBRARY, R_OK) != 0) {
		return;
	}
	if (sysctlbyname("kern.bootargs", arguments, &size, NULL, 0) == 0 && (argument = strstr(arguments, " gl=")) != NULL) {
		wanted = argument[4] != '0';
	}
	if (wanted < 0) {
		unsigned (*matching)(unsigned, void *) = dlsym(RTLD_DEFAULT, "IOServiceGetMatchingService");
		void *(*named)(const char *) = dlsym(RTLD_DEFAULT, "IOServiceMatching");

		wanted = matching != NULL && named != NULL && matching(0, named("HakiosGPU")) != 0;
	}
	if (!wanted) {
		say("hakios: OpenGL ES: no GPU to draw with: CoreAnimation keeps its software renderer\n");
		return;
	}
	setenv("CA_ENABLE_OGL", "1", 1);
	if (dlopen(GL_LIBRARY, RTLD_NOW) == NULL) {
		say("hakios: OpenGL ES: %s\n", dlerror());
		return;
	}
	known = dlsym(RTLD_DEFAULT, "glBindTexture");
	if (known != NULL && ((uintptr_t)known & 0xfff) == (CA_OGL_KNOWN & 0xfff)) {
		volatile unsigned char *flag = (volatile unsigned char *)(CA_OGL_FLAG + ((uintptr_t)known - CA_OGL_KNOWN));

		say("hakios: OpenGL ES: loaded; CoreAnimation's flag was %u\n", *flag);
		*flag = 1;
	} else {
		say("hakios: OpenGL ES: loaded, but this is not the QuartzCore known here (glBindTexture at %p)\n", known);
	}
}


/*
 * CoreImage in the programs. Without a Metal device a CIContext makes itself an EAGLContext, and only the window server has the library
 * behind one: -[EAGLContext getMacroContextPrivate] is nil elsewhere, and CI::GLContext::init() calls through it (22 December: Settings
 * ended with a jump to 0, drawing an icon). So each is asked for with the option "software_renderer".
 */
extern CFMutableDictionaryRef CFDictionaryCreateMutableCopy(CFAllocatorRef allocator, CFIndex capacity, CFDictionaryRef from);
static void *(*original_ci_init)(void *, void *, CFDictionaryRef);

static void *
ci_init(void *self, void *selector, CFDictionaryRef options)
{
	CFMutableDictionaryRef with = options != NULL ? CFDictionaryCreateMutableCopy(NULL, 0, options) :
	    CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	void *made;

	CFDictionarySetValue(with, CFSTR("software_renderer"), kCFBooleanTrue);
	made = original_ci_init(self, selector, with);
	CFRelease(with);
	return made;
}

/* the name and the reason of an exception nobody took, into the log: the crash alone says neither */
extern void *objc_setUncaughtExceptionHandler(void (*handler)(void *));

static void
exception_said(void *exception)
{
	static const char *const what[] = { "name", "reason" };
	char text[2][300] = { "?", "?" };

	for (unsigned i = 0; i < 2; i++) {
		CFStringRef s = ((CFStringRef (*)(void *, void *))objc_msgSend)(exception, sel_registerName(what[i]));

		if (s != NULL) {
			CFStringGetCString(s, text[i], sizeof(text[i]), kCFStringEncodingUTF8);
		}
	}
	say("hakios: %s: exception %s: %s\n", getprogname(), text[0], text[1]);
}

/*
 * SBRendererService (the wallpaper's and the blurred pictures' maker) puts the Metal device into a dictionary, and there is none:
 * NSInvalidArgumentException, three times a start. Pairs without an object are left out there.
 */
static void *(*original_pairs)(void *, void *, void *const *, void *const *, unsigned long);

static void *
pairs(void *self, void *selector, void *const *objects, void *const *keys, unsigned long count)
{
	void *o[64], *k[64];
	unsigned long n = 0;

	if (count > 64) {
		return original_pairs(self, selector, objects, keys, count);
	}
	for (unsigned long i = 0; i < count; i++) {
		if (objects[i] != NULL && keys[i] != NULL) {
			o[n] = objects[i];
			k[n++] = keys[i];
		}
	}
	return original_pairs(self, selector, o, k, n);
}

static void
program_start(void)
{
	void *class = objc_getClass("CIContext");
	void *method = class ? class_getInstanceMethod(class, sel_registerName("initWithOptions:")) : NULL;

	if (method != NULL) {
		original_ci_init = (void *(*)(void *, void *, CFDictionaryRef))method_getImplementation(method);
		method_setImplementation(method, (void *)ci_init);
	}
	objc_setUncaughtExceptionHandler(exception_said);
	if (strcmp(getprogname(), "SBRendererService") == 0) {
		class = objc_getClass("__NSPlaceholderDictionary");
		method = class ? class_getInstanceMethod(class, sel_registerName("initWithObjects:forKeys:count:")) : NULL;
		if (method != NULL) {
			original_pairs = (void *(*)(void *, void *, void *const *, void *const *, unsigned long))method_getImplementation(method);
			method_setImplementation(method, (void *)pairs);
		}
	}
}

__attribute__((constructor))
static void
touch15_init(void)
{
	const char *name = getprogname();

	say("hakios: loaded into %s (pid %d)\n", name ? name : "?", getpid());
	if (name != NULL && strcmp(name, "backboardd") == 0) {
		opengl_es();
		input_start();
	} else if (name != NULL && strcmp(name, "SpringBoard") == 0) {
		idle_timer_start();
		setup_skip();
		light_text_start();
		program_start();
	} else {
		program_start();
	}
}
