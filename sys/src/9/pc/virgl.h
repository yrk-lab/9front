/*
 * virgl, the 3D command stream of virtio-gpu, as virgltri.c uses it:
 * a few Gallium enums and the transport each platform provides
 * (vgavirtio.c in the kernel; a vtest client in draw3d's harness).
 */
enum {
	/* commands */
	VCcreate = 1,
	VCbind,
	VCdestroy,
	VCviewport,
	VCframebuffer,
	VCvertexbuffers,
	VCclear,
	VCdraw,
	VCinlinewrite,
	VCsamplerviews,
	VCindexbuffer,
	VCconstbuf,
	VCstencilref,
	VCblendcolor,
	VCscissor,
	VCblit,
	VCcopyregion,
	VCsamplerstates,
	VCbindshader = 31,

	/* objects */
	VOblend = 1,
	VOrasterizer,
	VOdsa,
	VOshader,
	VOvelems,
	VOsview,
	VOsampler,
	VOsurface,

	/* formats */
	VFb8g8r8a8 = 1,
	VFb8g8r8x8 = 2,
	VFz16 = 16,
	VFz32 = 17,
	VFz32f = 18,
	VFs8z24 = 20,
	VFr32g32 = 29,
	VFr32g32b32a32 = 31,
	VFr8g8b8a8 = 67,
	VFr16g16b16a16f = 94,
	VFa8b8g8r8 = 121,
	VFr8g8b8x8 = 134,
	VFr8 = 64,

	/* bind */
	VBdepth = 1<<0,
	VBrender = 1<<1,
	VBsampler = 1<<3,
	VBvertex = 1<<4,

	/* targets */
	VTbuffer = 0,
	VT2d = 2,

	/* shader types */
	VSvertex = 0,
	VSfragment = 1,
};

/* the transport: resources with a CPU copy, stride w*bpp */
int	vgnewres(int target, int fmt, int bind, int w, int h, int bpp, int levels);	/* levels: no CPU copy */
void	vgfreeres(int);
uchar*	vgmem(int);
int	vgput(int, int, int, int, int);	/* res, x, y, w, h: CPU copy to the GPU */
int	vgget(int, int, int, int, int);	/* GPU to CPU copy, done on return */
int	vgsubmit(u32int*, int);	/* dwords */
int	vgfence(void);	/* the host done with all sent */
int	vgscreen(uchar*, int*);	/* the scanout's resource if bdata is its memory, and its generation */
extern int	(*vgflushhook)(Rectangle);	/* 1: the scanout's r is on the host already */
