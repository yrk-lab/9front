#include "x16.h"
#include "mem.h"

/*
 * int vbe(int ax, int bx, int cx): the VESA BIOS call ax,
 * with dx 0 and es:di the buffer at BIOSXCHG; returns ax
 */
TEXT vbe(SB), $0
	MOVL ax+4(SP), AX
	MOVL bx+8(SP), BX
	MOVL cx+12(SP), SI
	MOVL $BIOSXCHG, DI
	CALL rmode16(SB)
	MW(rSI, rCX)
	CLR(rDX)
	BIOSCALL(0x10)
	CALL16(pmode32(SB))
	ANDL $0xFFFF, AX
	RET
