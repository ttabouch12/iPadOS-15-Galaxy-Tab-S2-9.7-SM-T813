/* The loader (PE32+, relocated by shim.c) and the XNUP payload (kernel, ramdisk, cmdline), carried in the image. */
	.section .blobs, "a"
	.balign	16
	.global	loader_efi, loader_efi_end, payload_bin, payload_bin_end
loader_efi:
	.incbin	"loader.efi"
loader_efi_end:
	.balign	16
payload_bin:
	.incbin	"payload.bin"
payload_bin_end: