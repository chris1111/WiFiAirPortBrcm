/* Broadcom's microcode and tables, cut by build.tool out of Broadcom's own download */
#ifdef __APPLE__
	.section __DATA,__const
#define SYM(x) _##x
#else
	.section .rodata
#define SYM(x) x
#endif
	.globl SYM(wab_data)
	.globl SYM(wab_data_end)
	.p2align 6
SYM(wab_data):
	.incbin "broadcom-data.bin"
SYM(wab_data_end):
	.byte 0

/* the microcode of the 802.11n cards: Broadcom's directory, then its file */
	.globl SYM(wab_data_n)
	.globl SYM(wab_data_n_end)
	.p2align 6
SYM(wab_data_n):
	.incbin "broadcom-n.bin"
SYM(wab_data_n_end):
	.byte 0
