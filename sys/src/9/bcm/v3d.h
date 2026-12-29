/*
 * VideoCore IV 3D (V3D 2.1): registers, control list packets and
 * QPU instruction fields used by v3d.c.
 * Reference: Broadcom, VideoCore IV 3D Architecture Reference Guide
 * (2013); names as in Mesa's vc4_packet.h and vc4_qpu_defines.h.
 */

/* registers, guide section 10, byte offsets */
enum {
	IDENT0	= 0x000,	/* 'V','3','D', tech version */
	L2CACTL	= 0x020,	/* 1<<2 clears the L2 cache */
	SLCACTL	= 0x024,	/* 1 bits clear the slice caches */
	INTCTL	= 0x030,	/* status; writing 1 bits clears them */
	INTENA	= 0x034,
	INTDIS	= 0x038,
		Ifrdone	= 1<<0,	/* a frame rendered */
	CT0CS	= 0x100,	/* control thread 0: binning */
	CT1CS	= 0x104,	/* control thread 1: rendering */
	CT0EA	= 0x108,	/* end address; writing it starts the thread */
	CT1EA	= 0x10c,
	CT0CA	= 0x110,	/* current address */
	CT1CA	= 0x114,
	BFC	= 0x134,	/* binning flush count; write 1 to clear */
	RFC	= 0x138,	/* rendering frame count; write 1 to clear */
	BPOA	= 0x308,	/* binner: overflow pool address */
	BPOS	= 0x30c,	/* binner: overflow pool size */
	DBGE	= 0xf00,	/* and four FEP registers after it: what is stuck */
	ERRSTAT	= 0xf20,

	CTRSTA	= 1<<15,	/* CTnCS: reset the thread */
};

/* control list opcodes, guide section 9, and their fields */
enum {
	Flush		= 4,	/* end of binning: closes the tile lists */
	Starttilebin	= 6,
	Listformat	= 56,	/* u8: primitives and index width */
	Incsemaphore	= 7,	/* binning done: the render list may go */
	Waitsemaphore	= 8,	/* the render list waits for it */
	Branchsub	= 17,	/* u32 address of a sub-list */
	Storegeneral	= 28,	/* u16 bits, u32 address|flags */
	Loadgeneral	= 29,	/* u16 bits, u32 address */
	Vertexarray	= 33,	/* u8 mode, u32 count, u32 first */
	Nvshader	= 65,	/* u32 address of an NV shader record */
	Configbits	= 96,	/* u8 x 3 */
	Clipwindow	= 102,	/* u16 left, top, width, height */
	Viewportoff	= 103,	/* s16 x, y (1/16 pixel) */
	Binmode		= 112,	/* u32 alloc, size, tsda; u8 w, h, cfg */
	Rendermode	= 113,	/* u32 address, u16 w, u16 h, u16 config */
	Clearcolours	= 114,	/* u32 c0, u32 c1, u32 zs, u8 stencil */
	Tilecoords	= 115,	/* u8 column, u8 row */

	/* Storegeneral and Loadgeneral u16: bits 0-2 which buffer */
	Bufnone		= 0,
	Bufcolour	= 1,
	Bufzs		= 2,
	Raster		= 0<<4,	/* bits 4-5 tiling: 0 raster, 2 LT */
	Lt		= 2<<4,	/* LT: 4x4 pixel micro-tiles, in raster order */
	Rgba8888	= 0<<8,	/* bits 8-9 pixel format */
	Nocolourclear	= 1<<13,	/* Storegeneral: keep the colour */
	Nozsclear	= 1<<14,	/* keep z and stencil */
	Novgclear	= 1<<15,	/* keep the VG mask */
	Eof		= 1<<3,	/* address word: last store of the frame */

	/* Rendermode config u16 */
	Cfgrgba8888	= 1<<2,

	/* Binmode config u8: initialise the tile state data array,
	 * 32-byte blocks for the tile lists */
	Binautotsda	= 1<<2,

	/* Configbits byte 0 */
	Cfgfront	= 1<<0,
	Cfgback		= 1<<1,
	/* byte 1: the depth function in bits 4-6 (never, less, equal,
	 * less or equal, greater, not equal, greater or equal, always:
	 * draw3d's Zless, Zequal and Zgreater bits, as it happens), z
	 * update bit 7 */
	Cfgzshift	= 4,
	Cfgzupdate	= 1<<7,

	Modetriangles	= 4,
	Fmttriangles	= 2,	/* Listformat */
	Fmt16index	= 1<<4,
	Nvsingle	= 1<<0,	/* NV record: fragment shader single threaded */
	Tile		= 64,
};

/*
 * QPU instructions, guide section 3: 64 bits, stored low word
 * first. An ALU instruction:
 *	63-60 sig	the signal
 *	55-52 pack	of a write to file A (pm 0)
 *	51-49 cond_add, 48-46 cond_mul
 *	43-38 waddr_add, 37-32 waddr_mul
 *	31-29 op_mul, 28-24 op_add
 *	23-18 raddr_a, 17-12 raddr_b (or a small immediate)
 *	11-9 add_a, 8-6 add_b, 5-3 mul_a, 2-0 mul_b: input muxes,
 *	0-5 r0-r5, 6 file A, 7 file B
 */
enum {
	Signone		= 1,
	Sigend		= 3,	/* thread end; two more instructions run */
	Sigsbwait	= 4,	/* wait for the scoreboard */
	Sigsbdone	= 5,	/* scoreboard unlock */
	Sigloadc	= 8,	/* the tile buffer's colour into r4 */
	Sigloadtmu0	= 10,	/* TMU 0's next result into r4 */
	Sigloadtmu1	= 11,
	Sigsmallimm	= 13,	/* raddr_b is a small immediate */

	Condalways	= 1,
	Condzc		= 3,	/* Z clear: not 0 */
	Condns		= 4,	/* N set: negative */
	Sf		= 1<<13,	/* set the flags */
	Ws		= 1<<12,	/* hi: add writes file B, mul A */

	/* add ALU */
	Opfadd		= 1,
	Opfsub		= 2,
	Opfmin		= 3,
	Opfmax		= 4,
	Opftoi		= 7,	/* toward zero */
	Opitof		= 8,
	Opadd		= 12,
	Opsub		= 13,
	Opshr		= 14,
	Opand		= 20,
	Opshl		= 17,
	Opmin		= 18,	/* signed */
	Opmax		= 19,
	Opror		= 16,
	Opor		= 21,	/* or: mov when both inputs are the same */
	Opnot		= 23,
	Opv8adds	= 30,	/* bytes, saturating */
	/* mul ALU */
	Opfmul		= 1,
	Opmul24		= 2,	/* 24 bits of each, 32 of the product */
	Opv8min		= 4,	/* mov when both inputs are the same */
	Opv8muld	= 3,	/* bytes: a·b/255 */

	Mux0		= 0,
	Mux1,
	Mux2,
	Mux3,
	Mux4,
	Mux5,		/* a varying's C, the read after vary */
	Muxa,
	Muxb,		/* file B, or the small immediate */

	/* read addresses */
	Ra1		= 1,
	Ra2		= 2,
	Runif		= 32,	/* the next uniform */
	Rvary		= 35,	/* file A: the next varying */
	Relem		= 38,	/* file A: 0-15, the pixel's place in the thread, by blocks of 2×2 */
	Rnop		= 39,
	Rxy		= 41,	/* file A: pixel x; file B: pixel y */
	/* write addresses */
	Wr0		= 32,
	Wr1,
	Wr2,
	Wr3,
	Wnop		= 39,
	Wtlbz		= 44,	/* the tile buffer's depth, 24 bits */
	Wtlbcolour	= 46,
	Wsfurecip	= 52,	/* 1/x into r4, two instructions later */
	Wsfursqrt,	/* 1/√x */
	Wsfuexp,	/* 2 to the x */
	Wsfulog,	/* the logarithm to base 2 */
	Wtmu0s		= 56,	/* alone: a 32-bit read at that bus address */
	Wtmu1s		= 60,

	/* small immediates: 0-15 as such, 16-31 -16 to -1 (a shift
	 * uses the low 5 bits), 40 is 1/256 */
	Im1		= 1,
	Im2		= 2,
	Im4		= 4,
	Im7		= 7,
	Im8		= 8,
	Im16		= 16,
	Im20		= 20,	/* -12: a shift by 20 */
	Im24		= 24,
	Imneg1		= 31,
	Imf1		= 32,	/* 1.0 */
	Imf2		= 33,	/* 2.0 */
	Imhalf		= 47,
	Im1by256	= 40,
	Imrot		= 48,	/* and n: mul's result, of accumulators, is that of the pixel n before */

	Pack8a		= 4,	/* pack the low 8 bits into byte 0 of ra */
};
