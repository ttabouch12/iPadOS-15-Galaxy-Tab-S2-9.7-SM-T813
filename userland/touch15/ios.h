/* The few declarations of Apple's headers touch15.c needs, for a build without an SDK */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef const void *CFTypeRef; typedef const struct __CFString *CFStringRef; typedef const struct __CFAllocator *CFAllocatorRef;
typedef const struct __CFNumber *CFNumberRef; typedef const struct __CFBoolean *CFBooleanRef; typedef const struct __CFArray *CFArrayRef;
typedef const struct __CFDictionary *CFDictionaryRef; typedef struct __CFDictionary *CFMutableDictionaryRef; typedef struct __CFSet *CFMutableSetRef;
typedef long CFIndex; typedef unsigned char Boolean; typedef unsigned long CFTypeID; typedef long ssize_t;
typedef struct { char opaque[128]; } CFCallBacks;
extern const CFCallBacks kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks, kCFTypeArrayCallBacks, kCFTypeSetCallBacks;
extern const CFBooleanRef kCFBooleanTrue;
#define CFSTR(text) ((CFStringRef)__builtin___CFStringMakeConstantString(text))
#define kCFNumberIntType 9
#define kCFStringEncodingUTF8 0x08000100
CFNumberRef CFNumberCreate(CFAllocatorRef, CFIndex, const void *); CFTypeRef CFDictionaryGetValue(CFDictionaryRef, const void *);
void CFDictionarySetValue(CFMutableDictionaryRef, const void *, const void *); CFTypeRef CFRetain(CFTypeRef); void CFRelease(CFTypeRef);
CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef, CFIndex, const CFCallBacks *, const CFCallBacks *);
CFMutableSetRef CFSetCreateMutable(CFAllocatorRef, CFIndex, const CFCallBacks *); Boolean CFSetContainsValue(CFMutableSetRef, const void *);
CFIndex CFSetGetCount(CFMutableSetRef); void CFSetAddValue(CFMutableSetRef, const void *);
Boolean CFStringGetCString(CFStringRef, char *, CFIndex, uint32_t); CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char *, uint32_t);
Boolean CFEqual(CFTypeRef, CFTypeRef); CFTypeID CFGetTypeID(CFTypeRef); CFTypeID CFBooleanGetTypeID(void); Boolean CFBooleanGetValue(CFBooleanRef);
CFArrayRef CFArrayCreate(CFAllocatorRef, const void **, CFIndex, const CFCallBacks *);
typedef struct dispatch_queue_s *dispatch_queue_t; dispatch_queue_t dispatch_queue_create(const char *, void *);
typedef struct _opaque_pthread_t *pthread_t; typedef struct { long sig; char opaque[56]; } pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER { 0x32AAABA7, { 0 } }
int pthread_mutex_lock(pthread_mutex_t *); int pthread_mutex_unlock(pthread_mutex_t *); int pthread_setname_np(const char *);
int pthread_create(pthread_t *, const void *, void *(*)(void *), void *); int pthread_detach(pthread_t);
int open(const char *, int, ...); int close(int); ssize_t read(int, void *, size_t); ssize_t write(int, const void *, size_t);
unsigned sleep(unsigned); int usleep(unsigned); int getpid(void); int *__error(void); char *strerror(int); const char *getprogname(void);
void *calloc(size_t, size_t); int strcmp(const char *, const char *); int strncmp(const char *, const char *, size_t);
void *memmove(void *, const void *, size_t); void *memcpy(void *, const void *, size_t); int vsnprintf(char *, size_t, const char *, va_list);
#define errno (*__error())
#define EINTR 4
#define EBUSY 16
#define O_RDONLY 0
#define O_WRONLY 1
#define O_NOCTTY 0x20000
#define __unused __attribute__((unused))
void *objc_getClass(const char *); void *class_getInstanceMethod(void *, void *); void *sel_registerName(const char *);
const char *method_getTypeEncoding(void *); void *method_getImplementation(void *); void *method_setImplementation(void *, void *);
