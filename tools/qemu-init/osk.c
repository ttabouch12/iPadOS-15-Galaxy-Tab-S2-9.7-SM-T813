/*
 * A keyboard on the screen for the shell, for a device that has a touch screen and no keys (boot-arg touchscreen=1).
 *
 * It is a process of its own: it reads /dev/hakios-touch, and types what is tapped into the console with TIOCSTI, so
 * that the console's echo, its erase character and whatever reads it (the shell, cat) work as with a real keyboard.
 * The keys are drawn with the console's own escape sequences below its scrolling region, each cell of it a pixel.
 *
 * Boot-arg osk_test=1: taps "uptime" and return by itself, through the touch device, to show that all of this works.
 */
#include "init.h"
#include "font8x8_basic.h"              /* (public domain) */

#define SYS_ioctl               54
#define O_RDWR                  2
#define TIOCSTI                 0x80017472l     /* one character typed, as if it were */
#define TIOCGWINSZ              0x40087468l

#define TOUCH_DOWN              1       /* include/board/input.h */
#define TOUCH_UP                3
struct touch {
	uint64_t time;
	uint32_t type, finger, x, y;
};

#define ROWS                    5
#define UNITS                   13      /* every row of keys is as wide as 13 of the narrowest */
#define KEY_LINES               10      /* a key's text lines: one above the label, the label's 8, the gap */
#define SHIFT                   1       /* (no key types these two characters) */
#define CTRL                    2

struct key {
	char plain, shifted;
	uint8_t units;
	const char *label;              /* NULL: the character itself */
};

static const struct key keys[ROWS][UNITS + 1] = {
	{ { '1', '!', 1, 0 }, { '2', '@', 1, 0 }, { '3', '#', 1, 0 }, { '4', '$', 1, 0 }, { '5', '%', 1, 0 }, { '6', '^', 1, 0 },
	  { '7', '&', 1, 0 }, { '8', '*', 1, 0 }, { '9', '(', 1, 0 }, { '0', ')', 1, 0 }, { '-', '_', 1, 0 }, { '=', '+', 1, 0 },
	  { 0x7f, 0x7f, 1, "<-" } },
	{ { 'q', 'Q', 1, 0 }, { 'w', 'W', 1, 0 }, { 'e', 'E', 1, 0 }, { 'r', 'R', 1, 0 }, { 't', 'T', 1, 0 }, { 'y', 'Y', 1, 0 },
	  { 'u', 'U', 1, 0 }, { 'i', 'I', 1, 0 }, { 'o', 'O', 1, 0 }, { 'p', 'P', 1, 0 }, { '[', '{', 1, 0 }, { ']', '}', 1, 0 },
	  { '\\', '|', 1, 0 } },
	{ { 'a', 'A', 1, 0 }, { 's', 'S', 1, 0 }, { 'd', 'D', 1, 0 }, { 'f', 'F', 1, 0 }, { 'g', 'G', 1, 0 }, { 'h', 'H', 1, 0 },
	  { 'j', 'J', 1, 0 }, { 'k', 'K', 1, 0 }, { 'l', 'L', 1, 0 }, { ';', ':', 1, 0 }, { '\'', '"', 1, 0 },
	  { '\n', '\n', 2, "RET" } },
	{ { SHIFT, SHIFT, 2, "SHFT" }, { 'z', 'Z', 1, 0 }, { 'x', 'X', 1, 0 }, { 'c', 'C', 1, 0 }, { 'v', 'V', 1, 0 },
	  { 'b', 'B', 1, 0 }, { 'n', 'N', 1, 0 }, { 'm', 'M', 1, 0 }, { ',', '<', 1, 0 }, { '.', '>', 1, 0 }, { '/', '?', 1, 0 },
	  { '`', '~', 1, 0 } },
	{ { CTRL, CTRL, 2, "CTRL" }, { '\t', '\t', 2, "TAB" }, { ' ', ' ', 7, "" }, { 0x1b, 0x1b, 2, "ESC" } },
};

static unsigned columns, top;           /* the console's, and the keyboard's first line (from 0) */
static int shift, ctrl;

static size_t
put_at(char *line, size_t at, size_t size, unsigned row, unsigned column)
{
	at = append(line, at, size, "\033[");
	at = append_number(line, at, size, row + 1);
	at = append(line, at, size, ";");
	at = append_number(line, at, size, column + 1);
	return append(line, at, size, "H");
}

/* key I of row R: where it begins, in units */
static unsigned
units_before(unsigned r, unsigned i)
{
	unsigned units = 0;

	while (i-- > 0) {
		units += keys[r][i].units;
	}
	return units;
}

/* a key, dark on light; `pressed': light on dark */
static void
draw_key(unsigned r, unsigned i, int pressed)
{
	const struct key *k = &keys[r][i];
	unsigned left = units_before(r, i) * columns / UNITS;
	unsigned width = (units_before(r, i) + k->units) * columns / UNITS - left - 1;
	char one[2] = { shift ? k->shifted : k->plain, 0 }, line[1024];
	const char *label = k->label != NULL ? k->label : one;
	unsigned glyphs = (unsigned)length(label), margin = width > glyphs * 8 ? (width - glyphs * 8) / 2 : 0;

	for (unsigned y = 0; y < KEY_LINES - 1; y++) {
		int light = -1;
		size_t at = append(line, 0, sizeof(line), "\0337");

		at = put_at(line, at, sizeof(line), top + r * KEY_LINES + y, left);
		for (unsigned x = 0; x < width; x++) {
			unsigned in = x - margin;
			int ink = y > 0 && x >= margin && in < glyphs * 8 &&
			    (font8x8_basic[(unsigned char)label[in / 8]][y - 1] >> (in % 8) & 1);

			if (light != (ink == pressed)) {
				light = ink == pressed;
				at = append(line, at, sizeof(line), light ? "\033[7m" : "\033[0m");
			}
			at = append(line, at, sizeof(line), " ");
		}
		at = append(line, at, sizeof(line), "\0338");
		syscall6(SYS_write, console, (long)line, (long)at, 0, 0, 0);
	}
}

static void
draw_all(void)
{
	for (unsigned r = 0; r < ROWS; r++) {
		for (unsigned i = 0; keys[r][i].units != 0; i++) {
			draw_key(r, i, (keys[r][i].plain == SHIFT && shift) || (keys[r][i].plain == CTRL && ctrl));
		}
	}
}

/* the screen emptied and the text kept above the keys; nothing without a keyboard */
void
osk_redraw(void)
{
	char line[64];
	size_t at;

	if (columns == 0) {
		return;
	}
	at = append(line, 0, sizeof(line), "\033[0m\033[2J\033[1;");
	at = append_number(line, at, sizeof(line), top);
	at = append(line, at, sizeof(line), "r\033[1;1H");
	syscall6(SYS_write, console, (long)line, (long)at, 0, 0, 0);
	draw_all();
}

static void
tapped(unsigned r, unsigned i)
{
	const struct key *k = &keys[r][i];
	char c = shift ? k->shifted : k->plain;

	if (c == SHIFT) {
		shift = !shift;
		draw_all();
		return;
	}
	if (c == CTRL) {
		ctrl = !ctrl;
		draw_key(r, i, ctrl);
		return;
	}
	if (ctrl) {
		c &= 0x1f;
	}
	syscall6(SYS_ioctl, console, TIOCSTI, (long)&c, 0, 0, 0);
	if (shift || ctrl) {
		shift = ctrl = 0;
		draw_all();
	}
}

/* The touch screen is upright, the console lies on its side: the console's columns go along y, its lines against x. */
static int
key_at(uint32_t x, uint32_t y, unsigned lines, unsigned *row, unsigned *index)
{
	unsigned line = (65535 - x) * lines / 65536, unit = y * UNITS / 65536, r, i;

	if (line < top || (r = (line - top) / KEY_LINES) >= ROWS) {
		return 0;
	}
	for (i = 0; unit >= units_before(r, i + 1); i++) {
	}
	*row = r;
	*index = i;
	return 1;
}

static void
test_taps(int touch, unsigned lines)
{
	for (const char *c = "uptime\n"; *c != 0; c++) {
		for (unsigned r = 0; r < ROWS; r++) {
			for (unsigned i = 0; keys[r][i].units != 0; i++) {
				struct touch t = { 0, TOUCH_DOWN, 0, 0, 0 };

				if (keys[r][i].plain != *c) {
					continue;
				}
				t.x = 65535 - (top + r * KEY_LINES + KEY_LINES / 2) * 65536 / lines;
				t.y = (units_before(r, i) * 2 + keys[r][i].units) * 65536 / (UNITS * 2);
				syscall6(SYS_write, touch, (long)&t, sizeof(t), 0, 0, 0);
				sleep_us(100000);
				t.type = TOUCH_UP;
				syscall6(SYS_write, touch, (long)&t, sizeof(t), 0, 0, 0);
				sleep_us(100000);
			}
		}
	}
}

static int
boot_arg(const char *args, const char *wanted)
{
	for (size_t n = length(wanted); *args != 0; args++) {
		if (bytes_same(args, wanted, n)) {      /* (the longest of them is shorter than what follows the arguments) */
			return 1;
		}
	}
	return 0;
}

/* called once, by the first process, with the console open */
void
osk_start(void)
{
	static char args[1024 + 32];
	struct { uint16_t lines, columns, x, y; } size = { 0, 0, 0, 0 };
	struct touch t[8];
	unsigned held_row = 0, held_index = 0;
	int in_child, held = 0;
	long touch, got;

	if (!sysctl_string("kern.bootargs", args, 1024) || !boot_arg(args, "touchscreen=1")) {
		return;
	}
	touch = syscall6(SYS_open, (long)"/dev/hakios-touch", O_RDWR, 0, 0, 0, 0);
	got = syscall6(SYS_ioctl, console, TIOCGWINSZ, (long)&size, 0, 0, 0);
	if (touch < 0 || got < 0 || size.lines < ROWS * KEY_LINES + 10 || size.columns < 160 || size.columns > 400) {
		say("on-screen keyboard: not started: touch ");
		say_number((uint64_t)touch);
		say(", columns ");
		say_number(size.columns);
		say(", lines ");
		say_number(size.lines);
		say("\n");
		return;
	}
	columns = size.columns;
	top = size.lines - ROWS * KEY_LINES;
	osk_redraw();
	if (syscall_fork(&in_child) < 0 || !in_child) {
		return;
	}
	if (boot_arg(args, "osk_test=1") && syscall_fork(&in_child) >= 0 && in_child) {
		sleep_us(3000000);
		test_taps((int)touch, size.lines);
		syscall6(SYS_exit, 0, 0, 0, 0, 0, 0);
	}
	for (;;) {
		got = syscall6(SYS_read, touch, (long)t, sizeof(t), 0, 0, 0);
		for (long i = 0; i < got / (long)sizeof(t[0]); i++) {
			/* (one key at a time: a second finger's tap ends the first's) */
			if (held && (t[i].type == TOUCH_DOWN || t[i].type == TOUCH_UP)) {
				held = 0;
				draw_key(held_row, held_index, 0);
			}
			if (t[i].type == TOUCH_DOWN && key_at(t[i].x, t[i].y, size.lines, &held_row, &held_index)) {
				char c = keys[held_row][held_index].plain;

				tapped(held_row, held_index);
				held = c != SHIFT && c != CTRL;
				if (held) {
					draw_key(held_row, held_index, 1);
				}
			}
		}
	}
}