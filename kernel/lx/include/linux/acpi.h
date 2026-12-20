/* No ACPI here: as much of it as ath10k's mac.c names to ask for the country a PC was sold in. It gets none. */
#ifndef _LX_LINUX_ACPI_H_
#define _LX_LINUX_ACPI_H_
#include <linux/types.h>
typedef void *acpi_handle;
typedef u32 acpi_status;
typedef char *acpi_string;
struct acpi_buffer { u64 length; void *pointer; };
union acpi_object {
	u32 type;
	struct { u32 type; u64 value; } integer;
	struct { u32 type; u32 count; union acpi_object *elements; } package;
	struct { u32 type; u32 length; char *pointer; } string;
	struct { u32 type; u32 length; u8 *pointer; } buffer;
};
#define ACPI_ALLOCATE_BUFFER	0
#define ACPI_TYPE_INTEGER	1
#define ACPI_TYPE_PACKAGE	4
#define ACPI_HANDLE(dev)	((acpi_handle)0)
#define ACPI_FAILURE(s)		((s) != 0)
#define ACPI_SUCCESS(s)		((s) == 0)
static inline acpi_status acpi_get_handle(acpi_handle h, const char *n, acpi_handle *o) { return (1); }
static inline acpi_status acpi_evaluate_object(acpi_handle h, const char *n, void *a, struct acpi_buffer *b) { return (1); }
#endif
