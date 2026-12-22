/*
 * Boot-arg var_ram=1: /private/var in memory (bsd/miscfs/ramfs), for a Darwin whose root is read only and that has no
 * data volume yet (iPadOS 15.8.8 on the Galaxy Tab S2). Before the first process starts, the template of it that the
 * system volume carries is read, a memory filesystem mounted over it, and the template written there again: directories,
 * files, links, with their owners and modes; but not the staged applications and assets (300 MB). Then what a restore and
 * a first start leave on an iPad, and daemons wait for (darwin/tools/mkvarskel.py, darwin/userland/root26-darwin.sh).
 *
 * Everything written there is lost at the run's end. A data volume on the eMMC (fs/apfs/apfs_rw.c) is to take its place.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/kalloc.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/dirent.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/mount_internal.h>
#include <sys/namei.h>
#include <sys/stat.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/uio_internal.h>
#include <sys/vnode_internal.h>

#include "kernel.h"
#include "log.h"
#include "touch15_dylib.h"

#define TOUCH15 VAR "/hakios/touch15.dylib"

#define VAR                     "/private/var"
#define FILE_MOST               (4u * 1024 * 1024)
#define DIR_BUFFER              (16u * 1024)

struct entry {
	struct entry *next;
	enum vtype type;
	uint32_t mode, uid, gid;
	char *data;                     /* a file's contents, a link's target */
	uint32_t size, data_room;
	char path[MAXPATHLEN];
};

static const char *const left_out[] = { VAR "/staged_system_apps", VAR "/MobileAsset", VAR "/dirs_cleaner" };

#define PLIST(body)     "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" " \
	"\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\"><dict>" body "</dict></plist>\n"
/* usermanagerd ends without a manifest of personas, and runningboardd, backboardd and SpringBoard wait for it */
#define PERSONAS        PLIST("<key>UsePersonaManifestVersion</key><integer>1</integer><key>UsePersonaGenerationID</key>" \
	"<integer>1</integer><key>UserPersonaDictionary</key><dict/>")
/* no migration from an earlier version: this is the one that ran last */
#define MIGRATION       PLIST("<key>LastSystemVersion</key><string>19H422</string><key>DMLastMigrationResults</key><dict>" \
	"<key>success</key><true/><key>buildVersion</key><string>19H422</string></dict>")

/* the setup assistant has run, as it says so itself (userland/userland/build.sh) */
/* daemons that fill this memory and nothing waits for (ramfs logs, QEMU 2026-12-20): logd_helper copies the shared
 * cache's log text (77 MB), analyticsd grows config.sqlite-wal past 45 MB, awdd its persistent.db; watchdogd traps (BRK) at start and is restarted forever: no hardware watchdog of ours */
#define DISABLED        PLIST("<key>com.apple.logd_helper</key><true/><key>com.apple.analyticsd</key><true/>" \
	"<key>com.apple.awdd</key><true/><key>com.apple.watchdogd</key><true/>" \
	/* (studies photographs and what one does, for Siri and memories: nearly half a core for a minute after every start) */ \
	"<key>com.apple.mediaanalysisd</key><true/><key>com.apple.photoanalysisd</key><true/><key>com.apple.triald</key><true/>" \
	"<key>com.apple.suggestd</key><true/><key>com.apple.siriknowledged</key><true/>" \
	/* (22 December, board/probe.h: for three minutes after a start these had all seven cores busy, at 89 C: the home hub, suggestions, \
	 * updates, Find My, Siri's guesses, advertising, screen time, crash reports. None of it works, or is wanted, here) */ \
	"<key>com.apple.homed</key><true/><key>com.apple.mobileassetd</key><true/><key>com.apple.duetexpertd</key><true/>" \
	"<key>com.apple.icloud.searchpartyd</key><true/><key>com.apple.fitcore</key><true/><key>com.apple.fitcored</key><true/>" \
	"<key>com.apple.amsengagementd</key><true/><key>com.apple.softwareupdateservicesd</key><true/><key>com.apple.softwareupdated</key><true/>" \
	"<key>com.apple.mobile.softwareupdated</key><true/><key>com.apple.aggregated</key><true/><key>com.apple.ap.promotedcontentd</key><true/>" \
	"<key>com.apple.ap.adprivacyd</key><true/><key>com.apple.parsecd</key><true/><key>com.apple.parsec-fbf</key><true/>" \
	"<key>com.apple.siriinferenced</key><true/><key>com.apple.siriactionsd</key><true/><key>com.apple.watchlistd</key><true/>" \
	"<key>com.apple.navd</key><true/><key>com.apple.Maps.mapspushd</key><true/><key>com.apple.Maps.destinationd</key><true/>" \
	"<key>com.apple.destinationd</key><true/><key>com.apple.ScreenTimeAgent</key><true/><key>com.apple.peopled</key><true/>" \
	"<key>com.apple.proactiveeventtrackerd</key><true/><key>com.apple.biomesyncd</key><true/><key>com.apple.tipsd</key><true/>" \
	"<key>com.apple.geocorrectiond</key><true/><key>com.apple.askpermissiond</key><true/><key>com.apple.itunescloudd</key><true/>" \
	"<key>com.apple.routined</key><true/><key>com.apple.ReportCrash</key><true/><key>com.apple.ReportMemoryException</key><true/>" \
	"<key>com.apple.spindump</key><true/><key>com.apple.tailspind</key><true/><key>com.apple.tailspin</key><true/>" \
	"<key>com.apple.rapportd</key><true/><key>com.apple.dmd</key><true/><key>com.apple.mobile.obliteration</key><true/>" \
	"<key>com.apple.nanoregistryd</key><true/><key>com.apple.fmfd</key><true/><key>com.apple.icloud.fmfd</key><true/>" \
	"<key>com.apple.icloud.findmydeviced</key><true/><key>com.apple.followupd</key><true/><key>com.apple.ind</key><true/>")
#define SETUP_DONE      PLIST("<key>SetupDone</key><true/><key>SetupFinishedAllSteps</key><true/><key>ForceNoBuddy</key><true/>" \
	"<key>SetupVersion</key><integer>99</integer><key>SetupState</key><string>SetupUsingAssistant</string>" \
	"<key>SetupLastExit</key><date>2026-10-01T00:00:00Z</date>")

static const struct { const char *path; uint32_t mode, id; const char *text; } made[] = {
	{ VAR "/log", 0755, 0, NULL }, { VAR "/run", 0755, 0, NULL }, { VAR "/tmp", 01777, 0, NULL },
	{ VAR "/log/com.apple.xpc.launchd", 0755, 0, NULL }, { VAR "/db", 0755, 0, NULL },
	{ VAR "/db/uuidtext", 0755, 272, NULL }, { VAR "/db/diagnostics", 0755, 272, NULL },
	{ VAR "/db/diagnostics/timesync", 0755, 272, NULL }, { VAR "/db/timezone", 0755, 0, NULL },
	{ VAR "/db/com.apple.xpc.launchd", 0755, 0, NULL }, { VAR "/db/com.apple.xpc.launchd/disabled.plist", 0644, 0, DISABLED },
	{ VAR "/containers", 0755, 0, NULL }, { VAR "/containers/Data", 0755, 0, NULL },
	{ VAR "/containers/Shared", 0755, 0, NULL }, { VAR "/containers/Bundle", 0755, 0, NULL },
	{ VAR "/preferences", 0755, 0, NULL },
	{ VAR "/mobile", 0755, 501, NULL }, { VAR "/mobile/Containers", 0755, 501, NULL },
	{ VAR "/mobile/Containers/Data", 0755, 501, NULL }, { VAR "/mobile/Containers/Shared", 0755, 501, NULL },
	{ VAR "/mobile/Library", 0755, 501, NULL }, { VAR "/mobile/Library/Caches", 0755, 501, NULL },
	{ VAR "/mobile/Library/Preferences", 0755, 501, NULL }, { VAR "/mobile/Library/Logs", 0755, 501, NULL },
	{ VAR "/root", 0750, 0, NULL }, { VAR "/root/Library", 0700, 0, NULL }, { VAR "/root/Library/Caches", 0700, 0, NULL },
	{ VAR "/root/Library/Preferences", 0700, 0, NULL }, { VAR "/root/Library/Logs", 0700, 0, NULL },
	{ VAR "/keybags", 0700, 0, NULL }, { VAR "/keybags/persona.kb", 0600, 0, PERSONAS },
	{ VAR "/mobile/Library/Preferences/com.apple.migration.plist", 0600, 501, MIGRATION },
	{ VAR "/mobile/Library/Preferences/com.apple.purplebuddy.plist", 0600, 501, SETUP_DONE },
};

static struct entry *first, *last;
static unsigned counted, failures;

static void
note(const char *what, const char *path, int error)
{
	if (failures++ < 10) {
		printf("var_ram: %s: %s: error %d\n", path, what, error);
	}
}

/* one name of the template remembered: what it is, and what is in it */
static void
take(const char *dir, const char *name, vfs_context_t ctx)
{
	struct entry *e = kalloc_type(struct entry, Z_WAITOK | Z_ZERO | Z_NOFAIL);
	struct vnode_attr va;
	vnode_t vp = NULLVP;
	int error;

	snprintf(e->path, sizeof(e->path), "%s/%s", dir, name);
	for (unsigned i = 0; i < sizeof(left_out) / sizeof(left_out[0]); i++) {
		if (strcmp(e->path, left_out[i]) == 0) {
			goto drop;
		}
	}
	error = vnode_lookup(e->path, VNODE_LOOKUP_NOFOLLOW, &vp, ctx);
	if (error) {
		note("not found again", e->path, error);
		goto drop;
	}
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_mode);
	VATTR_WANTED(&va, va_uid);
	VATTR_WANTED(&va, va_gid);
	VATTR_WANTED(&va, va_data_size);
	error = vnode_getattr(vp, &va, ctx);
	e->type = vnode_vtype(vp);
	if (error == 0 && (e->type == VREG || e->type == VLNK)) {
		e->data_room = e->type == VLNK ? MAXPATHLEN : (uint32_t)MIN(va.va_data_size, FILE_MOST) + 1;
		e->data = kalloc_data(e->data_room, Z_WAITOK | Z_ZERO);         /* (more than 128 KB is not to be had with Z_NOFAIL) */
		if (e->data == NULL) {
			vnode_put(vp);
			note("no memory", e->path, ENOMEM);
			goto drop;
		}
		if (e->type == VREG) {
			int left = 0;

			e->size = e->data_room - 1;
			error = e->size == 0 ? 0 : vn_rdwr(UIO_READ, vp, e->data, (int)e->size, 0, UIO_SYSSPACE, 0,
			    vfs_context_ucred(ctx), &left, vfs_context_proc(ctx));
			e->size -= (uint32_t)left;
		} else {
			char buffer[UIO_SIZEOF(1)];
			uio_t uio = uio_createwithbuffer(1, 0, UIO_SYSSPACE, UIO_READ, buffer, sizeof(buffer));

			uio_addiov(uio, CAST_USER_ADDR_T(e->data), MAXPATHLEN - 1);
			error = VNOP_READLINK(vp, uio, ctx);
		}
	}
	vnode_put(vp);
	if (error || (e->type != VDIR && e->type != VREG && e->type != VLNK)) {
		note("not read", e->path, error);
		goto drop;
	}
	e->mode = va.va_mode & 07777;
	e->uid = va.va_uid;
	e->gid = va.va_gid;
	*(last != NULL ? &last->next : &first) = e;
	last = e;
	counted++;
	return;
drop:
	if (e->data != NULL) {
		kfree_data(e->data, e->data_room);
	}
	kfree_type(struct entry, e);
}

static void
take_directory(const char *path, vfs_context_t ctx)
{
	char *buffer = kalloc_data(DIR_BUFFER, Z_WAITOK | Z_NOFAIL);
	vnode_t vp = NULLVP;
	off_t offset = 0;
	int error = vnode_lookup(path, 0, &vp, ctx), eof = 0;

	while (error == 0 && !eof) {
		char room[UIO_SIZEOF(1)];
		uio_t uio = uio_createwithbuffer(1, offset, UIO_SYSSPACE, UIO_READ, room, sizeof(room));
		int items = 0;
		size_t got;

		uio_addiov(uio, CAST_USER_ADDR_T(buffer), DIR_BUFFER);
		error = VNOP_READDIR(vp, uio, 0, &eof, &items, ctx);
		got = DIR_BUFFER - (size_t)uio_resid(uio);
		offset = uio_offset(uio);
		if (error || got == 0) {
			break;
		}
		for (size_t at = 0; at + 8 < got;) {
			struct dirent *d = (struct dirent *)(void *)(buffer + at);

			if (d->d_reclen == 0 || at + d->d_reclen > got) {
				break;
			}
			at += d->d_reclen;
			if (d->d_namlen != 0 && strcmp(d->d_name, ".") != 0 && strcmp(d->d_name, "..") != 0) {
				take(path, d->d_name, ctx);
			}
		}
	}
	if (vp != NULLVP) {
		vnode_put(vp);
	}
	if (error) {
		note("directory not read", path, error);
	}
	kfree_data(buffer, DIR_BUFFER);
}

static int
put(const char *path, enum vtype type, uint32_t mode, uint32_t uid, uint32_t gid, const char *data, uint32_t size,
    vfs_context_t ctx)
{
	char *parent = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL), *leaf;
	struct componentname cn = { };
	struct vnode_attr va;
	vnode_t dvp = NULLVP, vp = NULLVP;
	int error;

	strlcpy(parent, path, MAXPATHLEN);
	leaf = strrchr(parent, '/');
	*leaf++ = '\0';
	error = vnode_lookup(parent, 0, &dvp, ctx);
	if (error == 0) {
		cn.cn_nameiop = CREATE;
		cn.cn_flags = ISLASTCN;
		cn.cn_context = ctx;
		cn.cn_pnbuf = cn.cn_nameptr = leaf;
		cn.cn_namelen = (int)strlen(leaf);
		cn.cn_pnlen = cn.cn_namelen + 1;
		VATTR_INIT(&va);
		VATTR_SET(&va, va_type, type);
		VATTR_SET(&va, va_mode, (mode_t)mode);
		VATTR_SET(&va, va_uid, uid);
		VATTR_SET(&va, va_gid, gid);
		error = type == VDIR ? VNOP_MKDIR(dvp, &vp, &cn, &va, ctx) :
		    type == VLNK ? VNOP_SYMLINK(dvp, &vp, &cn, &va, __DECONST(char *, data), ctx) :
		    VNOP_CREATE(dvp, &vp, &cn, &va, ctx);
	}
	if (error == 0 && type == VREG && size != 0) {
		error = vn_rdwr(UIO_WRITE, vp, __DECONST(char *, data), (int)size, 0, UIO_SYSSPACE, 0, vfs_context_ucred(ctx), NULL,
		    vfs_context_proc(ctx));
	}
	if (error == 0 && vp != NULLVP) {
		/* (whoever made it: the owner it is to have) */
		VATTR_INIT(&va);
		VATTR_SET(&va, va_uid, uid);
		VATTR_SET(&va, va_gid, gid);
		if (type != VLNK) {
			VATTR_SET(&va, va_mode, (mode_t)mode);
		}
		(void)vnode_setattr(vp, &va, ctx);
	}
	if (vp != NULLVP) {
		vnode_put(vp);
	}
	if (dvp != NULLVP) {
		vnode_put(dvp);
	}
	kfree_data(parent, MAXPATHLEN);
	return error;
}

extern char exec_inject_conf[4096];     /* kern.exec_inject (bsd/kern/kern_exec.c) */

/* what gives backboardd the touch screen (userland/touch15), put there and named to the kernel's exec (kern.exec_inject) */
static void
touch_library(vfs_context_t ctx)
{
	char *whole = kalloc_data(TOUCH15_SIZE, Z_WAITOK | Z_ZERO);
	unsigned from = 0;
	int error;

	if (whole == NULL) {
		printf("var_ram: no memory for " TOUCH15 "\n");
		return;
	}
	for (unsigned i = 0; i < sizeof(touch15_pieces) / sizeof(touch15_pieces[0]); i++) {
		memcpy(whole + touch15_pieces[i].at, touch15_bytes + from, touch15_pieces[i].size);
		from += touch15_pieces[i].size;
	}
	error = put(VAR "/hakios", VDIR, 0755, 0, 0, NULL, 0, ctx);
	if (error == 0 || error == EEXIST) {
		error = put(TOUCH15, VREG, 0755, 0, 0, whole, TOUCH15_SIZE, ctx);
	}
	if (error == 0) {
		strlcpy(exec_inject_conf, TOUCH15 " backboardd SpringBoard Preferences SBRendererService MobileSafari MobileSlideShow MobileNotes MobileMail MobileCal "
		    "DocumentsApp Files Music Podcasts Books AppStore News Maps Reminders Home FaceTime MobileSMS Shortcuts Tips VoiceMemos Stocks "
		    "PhotosReliveWidget chronod IconServicesAgent iconservicesagent; " VAR "/hakios/libhakios-video15.dylib mediaserverd; "
		    VAR "/hakios/libhakios-brightness.dylib backboardd SpringBoard Preferences", sizeof(exec_inject_conf));
		uint32_t stacks = 0;

		if (PE_parse_boot_argn("stack15", &stacks, sizeof(stacks)) && stacks != 0) {
			strlcat(exec_inject_conf, "; " VAR "/hakios/libhakios-stack.dylib SpringBoard backboardd lsd containermanagerd installd mobile_installation_proxy "
			    "mobileassetd runningboardd usermanagerd keybagd", sizeof(exec_inject_conf));
		}
	}
	kfree_data(whole, TOUCH15_SIZE);
	printf("var_ram: " TOUCH15 " for backboardd: error %d\n", error);
}

/*
 * The OpenGL ES library the window server draws with when there is a GPU (userland/touch15 loads it): "lib/" of the image
 * that travels with the kernel, put where a program can map it. An image without it changes nothing.
 */
extern const uint8_t *hakios_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);

static void
graphics_library(vfs_context_t ctx)
{
	static const struct { const char *dir, *name; } files[] = {
		{ "lib", "libOSMesa.8.dylib" }, { "lib", "libhakios-gl.dylib" },
		{ "lib", "libhakios-video15.dylib" },           /* mediaserverd: the video core for VideoToolbox (userland/video15) */
		{ "lib", "libhakios-brightness.dylib" },        /* the slider, to hw.backlight (components/brightness) */
		{ "lib", "libhakios-stack.dylib" },             /* boot-arg stack15=SEC (userland/video15/stack15.c) */
		{ "fw", "venus-test.vec" }, { "fw", "venus-test2.vec" },    /* ... and the films of its test */
	};

	for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		char path[96];
		uint64_t size = 0;
		const uint8_t *data = hakios_image_file(files[i].dir, files[i].name, &size, NULL);

		if (data == NULL || size == 0 || size > 64u << 20) {
			continue;
		}
		snprintf(path, sizeof(path), VAR "/hakios/%s", files[i].name);
		printf("var_ram: %s: %llu KB, error %d\n", path, size >> 10,
		    put(path, VREG, 0755, 0, 0, (const char *)data, (uint32_t)size, ctx));
	}
}

/* a memory filesystem over DIR of the read-only system, with what DIR had in it */
static int
memory_over(const char *dir, bool flash, vfs_context_t ctx)
{
	int error = ENOENT;
	bool kept = false;

	take_directory(dir, ctx);
	for (struct entry *e = first; e != NULL; e = e->next) {
		if (e->type == VDIR) {
			take_directory(e->path, ctx);           /* (what it finds goes to the list's end, and has its turn) */
		}
	}
	if (flash) {
		/* kept: the data volume on the eMMC, made empty once from TWRP (shim/mkvar.ps1); what DIR had goes in the first time */
		vnode_t vp = NULLVP;

		error = kernel_mount("apfs", NULLVP, NULLVP, dir, __DECONST(char *, "/dev/emmcvar,rw"), 0, 0, KERNEL_MOUNT_KMOUNT, ctx);
		kept = error == 0 && vnode_lookup(VAR "/hakios", 0, &vp, ctx) == 0;
		if (vp != NULLVP) {
			vnode_put(vp);
		}
		hakios_say("var_ram: %s on the eMMC: error %d%s\n", dir, error, error ? ": in memory instead" : kept ? ", as it was left" : ", new");
	}
	if (error) {
		error = kernel_mount("ramfs", NULLVP, NULLVP, dir, NULL, 0, 0, KERNEL_MOUNT_KMOUNT, ctx);
	}
	if (error) {
		printf("var_ram: the memory filesystem is not mounted: error %d\n", error);
	}
	for (struct entry *e = first, *next; e != NULL; e = next) {
		next = e->next;
		if (error == 0 && !kept) {
			int wrong = put(e->path, e->type, e->mode, e->uid, e->gid, e->data, e->size, ctx);

			if (wrong) {
				note("not made", e->path, wrong);
			}
		}
		if (e->data != NULL) {
			kfree_data(e->data, e->data_room);
		}
		kfree_type(struct entry, e);
	}
	first = last = NULL;
	return error;
}

/* the audio server's output device (components/audio): a plug-in beside Apple's own; without it in the image nothing changes */
#define PLUGINS         "/System/Library/Audio/Plug-Ins/HAL"
static void
audio_plugin(vfs_context_t ctx)
{
	uint64_t size = 0, info_size = 0;
	const uint8_t *data = hakios_image_file("lib", "HakiosAudio", &size, NULL), *info = hakios_image_file("lib", "HakiosAudio.plist", &info_size, NULL);
	int error;

	if (data == NULL || info == NULL || memory_over(PLUGINS, false, ctx) != 0) {
		return;
	}
	error = put(PLUGINS "/HakiosAudio.driver", VDIR, 0755, 0, 0, NULL, 0, ctx);
	if (error == 0) {
		error = put(PLUGINS "/HakiosAudio.driver/HakiosAudio", VREG, 0755, 0, 0, (const char *)data, (uint32_t)size, ctx);
	}
	if (error == 0) {
		error = put(PLUGINS "/HakiosAudio.driver/Info.plist", VREG, 0644, 0, 0, (const char *)info, (uint32_t)info_size, ctx);
	}
	printf("var_ram: the audio server's plug-in: error %d\n", error);
}

extern int unlink1(vfs_context_t, vnode_t, user_addr_t, enum uio_seg, int);      /* vfs_syscalls.c */

/*
 * With staged_apps=1 (fs/apfs/apfs_vfsops.c) for the first time: installd and lsd are to look at /Applications again. installd does
 * when it does not know which build it last ran on, lsd when it has no database.
 */
static void
staged_forget(const char *path, vfs_context_t ctx)
{
	int error = unlink1(ctx, NULLVP, CAST_USER_ADDR_T(path), UIO_SYSSPACE, 0);

	hakios_say("staged_apps: %s: removed, error %d\n", path, error);
}

static void
staged_rescan(vfs_context_t ctx)
{
	struct entry *next;
	uint32_t staged = 0;
	char *path;

	if (!PE_parse_boot_argn("staged_apps", &staged, sizeof(staged)) || staged == 0 ||
	    put(VAR "/.staged_apps", VREG, 0644, 0, 0, "1", 1, ctx) != 0) {
		return;                         /* (there already: done) */
	}
	path = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
	staged_forget(VAR "/installd/Library/MobileInstallation/LastBuildInfo.plist", ctx);
	first = last = NULL;
	take_directory(VAR "/containers/Data/System", ctx);
	for (struct entry *e = first, *end = last; e != NULL; e = e->next) {
		vnode_t there = NULLVP;

		snprintf(path, MAXPATHLEN, "%s/Library/Caches", e->path);
		if (vnode_lookup(path, 0, &there, ctx) == 0) {
			vnode_put(there);
			take_directory(path, ctx);
		}
		if (e == end) {
			break;
		}
	}
	for (struct entry *e = first; e != NULL; e = next) {
		next = e->next;
		if (strnstr(e->path, "com.apple.LaunchServices", MAXPATHLEN) != NULL && strnstr(e->path, ".csstore", MAXPATHLEN) != NULL) {
			staged_forget(e->path, ctx);
		}
		if (e->data != NULL) {
			kfree_data(e->data, e->data_room);
		}
		kfree_type(struct entry, e);
	}
	first = last = NULL;
	kfree_data(path, MAXPATHLEN);
}

/*
 * Boot-arg sd_files=1: the microSD card (an APFS volume over all of it, made empty by shim/mksd.sh) as the folder "SD Card" of
 * "On My iPad" in Files. That is a directory of the group container of Files' own provider, whose name is another on every
 * installation: found by what the container's metadata says of it, once containermanagerd has made it.
 */
#define APP_GROUPS                  VAR "/mobile/Containers/Shared/AppGroup"
#define FILES_GROUP             "group.com.apple.FileProvider.LocalStorage"

static bool
holds(const struct entry *e, const char *what)
{
	const size_t length = strlen(what);

	for (size_t at = 0; e->data != NULL && at + length <= e->size; at++) {
		if (memcmp(e->data + at, what, length) == 0) {
			return true;
		}
	}
	return false;
}

static void
sd_folder(__unused void *parameter, __unused wait_result_t w)
{
	vfs_context_t ctx = vfs_context_kernel();
	char *path = kalloc_data(MAXPATHLEN, Z_WAITOK | Z_NOFAIL);
	bool found = false;

	for (unsigned tries = 0; tries < 120 && !found; tries++) {
		struct entry *next;

		delay_for_interval(tries == 0 ? 6 : 5, NSEC_PER_SEC);
		first = last = NULL;
		vnode_t there = NULLVP;

		if (vnode_lookup(APP_GROUPS, 0, &there, ctx) != 0) {
			continue;
		}
		vnode_put(there);
		take_directory(APP_GROUPS, ctx);
		for (struct entry *e = first, *end = last; e != NULL && !found; e = e->next) {
			struct entry *before = last;

			take(e->path, ".com.apple.mobile_container_manager.metadata.plist", ctx);
			if (last != before && holds(last, FILES_GROUP)) {
				strlcpy(path, e->path, MAXPATHLEN);
				found = true;
			}
			if (e == end) {
				break;
			}
		}
		for (struct entry *e = first; e != NULL; e = next) {
			next = e->next;
			if (e->data != NULL) {
				kfree_data(e->data, e->data_room);
			}
			kfree_type(struct entry, e);
		}
		first = last = NULL;
		failures = 0;
	}
	if (found) {
		int error;
		vnode_t vp = NULLVP;

		strlcat(path, "/File Provider Storage", MAXPATHLEN);
		(void)put(path, VDIR, 0755, 501, 501, NULL, 0, ctx);
		strlcat(path, "/SD Card", MAXPATHLEN);
		error = put(path, VDIR, 0755, 501, 501, NULL, 0, ctx);
		if (error == 0 || error == EEXIST) {
			error = kernel_mount("apfs", NULLVP, NULLVP, path, __DECONST(char *, "/dev/sd0,rw"), 0, 0, KERNEL_MOUNT_KMOUNT, ctx);
		}
		if (error == 0 && vnode_lookup(path, 0, &vp, ctx) == 0) {
			struct vnode_attr va;

			VATTR_INIT(&va);
			VATTR_SET(&va, va_uid, 501);
			VATTR_SET(&va, va_gid, 501);
			VATTR_SET(&va, va_mode, 0755);
			error = vnode_setattr(vp, &va, ctx);
			vnode_put(vp);
		}
		hakios_say("sd: the card in Files (%s): error %d\n", path, error);
	} else {
		hakios_say("sd: Files has no container: the card is not shown\n");
	}
	kfree_data(path, MAXPATHLEN);
	thread_terminate(current_thread());
}

void hakios_var_ram_init(void);

void
hakios_var_ram_init(void)
{
	vfs_context_t ctx = vfs_context_kernel();
	uint32_t enabled = 0;
	int error;

	if (!PE_parse_boot_argn("var_ram", &enabled, sizeof(enabled)) || enabled != 1) {
		return;
	}
	uint32_t on_flash = 0;

	PE_parse_boot_argn("var_apfs", &on_flash, sizeof(on_flash));
	error = memory_over(VAR, on_flash != 0, ctx);
	if (error == 0 && on_flash != 0) {
		int made_now = put(VAR "/hakios", VDIR, 0755, 0, 0, NULL, 0, ctx);

		if (made_now != 0 && made_now != EEXIST) {
			note("not made", VAR "/hakios", made_now);
		}
		(void)memory_over(VAR "/hakios", false, ctx);    /* (the libraries: new with every image) */
	}
	for (unsigned i = 0; error == 0 && i < sizeof(made) / sizeof(made[0]); i++) {
		/* (a kept volume has the list of an earlier kernel, or launchd's own of it) */
		if (strnstr(made[i].path, "disabled.plist", MAXPATHLEN) != NULL) {
			(void)unlink1(ctx, NULLVP, CAST_USER_ADDR_T(made[i].path), UIO_SYSSPACE, 0);
		}
		int wrong = put(made[i].path, made[i].text != NULL ? VREG : VDIR, made[i].mode, made[i].id, made[i].id, made[i].text,
		    made[i].text != NULL ? (uint32_t)strlen(made[i].text) : 0, ctx);

		if (wrong == EEXIST && made[i].text != NULL) {
			printf("var_ram: %s: the template has one, kept\n", made[i].path);
		}
		if (wrong && wrong != EEXIST) {
			note("not made", made[i].path, wrong);
		}
	}
	if (error == 0) {
		touch_library(ctx);
		graphics_library(ctx);
		audio_plugin(ctx);
	}
	uint32_t card = 0;
	thread_t thread;

	if (error == 0) {
		staged_rescan(ctx);
	}
	if (error == 0 && PE_parse_boot_argn("sd_files", &card, sizeof(card)) && card != 0 &&
	    kernel_thread_start(sd_folder, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
	printf("var_ram: " VAR " in memory: %u names of the template, %u failures\n", counted, failures);
}