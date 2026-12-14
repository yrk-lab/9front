/* virtio-gpu commands, for vgavirtio.c and its users */
enum {
	Ghdr = 24,		/* type, flags, fence (8), ctx, ring, pad */
	Gflagfence = 1<<0,

	Cdisplayinfo = 0x100,
	Cres2d,
	Cresunref,
	Csetscanout,
	Cresflush,
	Ctransfer2d,
	Cattachbacking,
	Cdetachbacking,
	Ccapsetinfo,
	Ccapset,
	Cedid,

	Cctxcreate = 0x200,
	Cctxdestroy,
	Cctxattach,
	Cctxdetach,
	Cres3d,
	Ctransferto3d,
	Ctransferfrom3d,
	Csubmit3d,

	Rnodata = 0x1100,
	Rdisplayinfo,
	Rcapsetinfo,
	Rcapset,
	Redid,

	/* formats */
	Fb8g8r8a8 = 1,
	Fb8g8r8x8 = 2,
	Fa8r8g8b8 = 3,
	Fx8r8g8b8 = 4,
	Fr8g8b8a8 = 67,
	Fx8b8g8r8 = 68,
	Fa8b8g8r8 = 121,
	Fr8g8b8x8 = 134,
};

int	virtiogpucmd(void*, int, void*, int);
int	virtiogpubacking(int, void*, ulong);
