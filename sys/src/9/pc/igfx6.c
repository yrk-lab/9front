/*
 * igfxtri.c's Gen6, Sandy Bridge (HD 2000 and 3000): its registers,
 * its batches, and how its shader instructions are encoded.
 *
 * Register and state layouts: the Sandy Bridge PRM, Mesa's
 * genxml/gen60.xml and elk_inst.h, igt's rendercopy_gen6.c.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "io.h"
#include "../port/pci.h"

#define	Image	IMAGE
#include <draw.h>
#include <memdraw.h>
#include <cursor.h>
#include "screen.h"
#include "../../libmemdraw/prog.h"
#include "igfx3d.h"

enum {
	Hwspga	= 0x4080/4,	/* the status page's graphics address */
	Arbmode	= 0x4030/4,	/* bit 4: tiled addresses swizzled */
	Fwake	= 0xA18C/4,	/* forcewake, and its ack */
	Fwack	= 0x130090/4,
	Instpm	= 0x20c0/4,	/* the render ring's INSTPM: masked bits */
	Tlbinval	= 1<<9,
	Syncflush	= 1<<5,

	/* state, offsets from State; dynamic state base is State */
	Ssurf	= 0,		/* RENDER_SURFACE_STATE: the target */
	Sbind	= 0x40,		/* binding table */
	Sccvp	= 0xA0,		/* CC_VIEWPORT */
	Sblend	= 0xC0,		/* BLEND_STATE, 64-aligned */
	Sdepth	= 0x100,	/* DEPTH_STENCIL_STATE */
	Scc	= 0x140,	/* COLOR_CALC_STATE */
	Ssamp	= 0x200,	/* SAMPLER_STATE, one a source */
	Sborder	= 0x300,	/* border colour: zero, transparent black */
	Ssrc	= 0x400,	/* RENDER_SURFACE_STATE: the sources, Srcsz each */
	Srcsz	= 0x20,
	Svargs	= Ssrc + Maxsrc*Srcsz,	/* and the args a vertex shader picks from */
	/*
	 * Their entry in the binding table, the last, which both shaders
	 * share: with one of its own, at entry 0, the vertex shader now
	 * and then read the pixel shader's 0, the target.
	 */
	Bargs	= 1 + Maxsrc,

	Sfdata	= 4,	/* the data port, through the sampler's cache */

	D24S8	= 2,	/* D24_UNORM_S8_UINT, a Z24S8's stencil in it: D24_UNORM_X8 drops computed depth's conversion */
	D16	= 5,
};

static int
wake(void)
{
	Pcidev *p;
	int i;

	p = ig.pci;
	switch(p->did){
	default:
		return -1;
	case 0x0102: case 0x0106: case 0x010a:	/* GT1 */
		ig.maxthreads = 40;
		ig.maxverts = 24;
		break;
	case 0x0112: case 0x0116: case 0x0122: case 0x0126:	/* GT2 */
		ig.maxthreads = 80;
		ig.maxverts = 60;
		break;
	}
	ig.gtt = (u32int*)((uchar*)ig.mmio + p->mem[0].size/2);
	ig.ngtt = p->mem[0].size/2/4;
	if((ig.mmio[Fwack] & 1) == 0){
		ig.mmio[Fwake] = 1;
		for(i = 0; i < 1000 && (ig.mmio[Fwack] & 1) == 0; i++)
			microdelay(10);
		if((ig.mmio[Fwack] & 1) == 0){
			print("igfx: no forcewake\n");
			return -1;
		}
	}
	ig.swizzle = (ig.mmio[Arbmode] & 1<<4) != 0;
	return 0;
}

/*
 * Have the idle render engine drop its translations, the status
 * page's among them (i915's intel_ring_setup_status_page, Gen6):
 * after a reboot into this kernel the engine still holds the old
 * kernel's, and its batches and stores go to the old pages.
 */
static void
tlbinval(void)
{
	int i;

	ig.mmio[Instpm] = (Tlbinval|Syncflush)<<16 | Tlbinval | Syncflush;
	for(i = 0; i < 1000 && (ig.mmio[Instpm] & Syncflush) != 0; i++)
		microdelay(1);
	if(ig.mmio[Instpm] & Syncflush)
		print("igfx: the TLB invalidation did not finish\n");
}

/*
 * The physical page, its bits 39:32 in bits 11:4, bits 2:1 2 for
 * last-level cached (coherent with the CPU's caches), bit 0 valid.
 */
static void
setgtt(ulong i, uvlong pa)
{
	ig.gtt[i] = (u32int)pa & ~0xFFF | (u32int)(pa>>32 & 0xFF)<<4 | 2<<1 | 1;
}

static void
sethws(void)
{
	ig.mmio[Hwspga] = Hws;
	USED(ig.mmio[Hwspga]);
}

static int
reset(void)
{
	int i;

	ig.mmio[Gdrst] = 1<<1;
	for(i = 0; i < 500 && (ig.mmio[Gdrst] & 1<<1) != 0; i++)
		microdelay(1000);
	return (ig.mmio[Gdrst] & 1<<1) != 0 ? -1 : 0;
}

static void
submit(u32int *r)
{
	*r++ = 0x31<<23 | 2<<6;	/* MI_BATCH_BUFFER_START, in the GTT */
	*r++ = Batch;
	/*
	 * Flush the target and depth to memory, and only then store the
	 * batch's number: the flush's own post-sync write, as i915 does.
	 * A store after the flush may be seen before the last pixels are
	 * written.
	 */
	*r++ = 0x7a000003;		/* PIPE_CONTROL */
	*r++ = 1<<20 | 1<<14 | 1<<12 | 1<<1 | 1<<0;
	*r++ = (Hws + Seqno*4) | 1<<2;	/* global GTT */
	*r++ = ig.seq;
	*r++ = 0;
	*r = 0;			/* the tail is on 8 bytes */
}

/*
 * A Gen6 instruction is four dwords, here in align1 mode (Sandy
 * Bridge PRM vol. 4 part 2; Mesa's elk_inst.h, Gfx6 column):
 *
 *	dw0	bits 6:0 opcode; 8 access mode 0, align1; 13:12 quarter
 *		control, which eight channels of the execution mask an
 *		instruction of eight in a SIMD16 thread uses (1: the
 *		second); 23:21 execution size, 3 for 8 channels, 4 for
 *		16; 27:24, for send, the shared function (SFID).
 *	dw1	1:0 dst register file (0 ARF, 1 GRF, 2 MRF), 4:2 dst
 *		type (1 D, 2 UW, 7 F); 6:5 src0 file, 9:7 src0 type;
 *		11:10 src1 file (3 immediate), 14:12 src1 type; 20:16
 *		dst subregister, in bytes; 28:21 dst register; 30:29 dst
 *		horizontal stride, 1.
 *	dw2	src0: 4:0 subregister in bytes; 12:5 register; 17:16
 *		horizontal stride, 20:18 width, 24:21 vertical stride,
 *		each as log2+1 (0 for 0). <0;1,0> is all 0, one value
 *		for every channel; <8;8,1> is 0x8D, eight consecutive
 *		floats a register, as a SIMD16 operand over two.
 *	dw3	src1, as dw2; or a send's message descriptor.
 */
static u32int*
inst(u32int *k, int op, int esize, int qtr, Op d, Op s0, Op s1)
{
	k[0] = op | qtr<<12 | esize<<21;
	k[1] = d.file | d.type<<2 | s0.file<<5 | s0.type<<7
		| s1.file<<10 | s1.type<<12 | d.sub<<16 | d.nr<<21 | 1<<29;
	k[2] = s0.neg<<14 | s0.sub | s0.nr<<5 | s0.region<<16;
	k[3] = s1.neg<<14 | s1.sub | s1.nr<<5 | s1.region<<16;
	return k+4;
}

/*
 * send d m(msg), the descriptor desc: dw0 bits 27:24 the shared
 * function; src1 an immediate D, the descriptor, whose bits are:
 * 31 end of thread; 28:25 message length in registers; 24:20
 * reply length; 19 header present; and the function's own below 19.
 */
static u32int*
send(u32int *k, int esize, int sfid, int dreg, int dfile, int msg, u32int desc)
{
	k[0] = Ofsend | esize<<21 | sfid<<24;
	k[1] = dfile | Tuw<<2 | Fmrf<<5 | Td<<7 | Fimm<<10 | Td<<12 | dreg<<21 | 1<<29;
	k[2] = msg<<5;
	k[3] = desc;
	return k+4;
}

/*
 * sample (message type 0, bits 15:12) with sampler s (11:8) from
 * binding table entry t (7:0), no header; SIMD16 (17:16 2, esize 4),
 * mlen 4, rlen 8: u and v in m2-m5, R G B A into g(d)-g(d+7); SIMD8
 * (1, 3) has half of the registers. With lod it is sample_l (2), and
 * the level is the fifth number, in m10-m11.
 */
static u32int*
sample(u32int *k, int esize, int lod, int s, int t, int d)
{
	return send(k, esize, Sfsampler, d, Fgrf, 2, ((lod ? 5 : 2)<<25 | 4<<20)<<esize-3
		| esize-2<<16 | (lod ? 2 : 0)<<12 | s<<8 | t);
}

/*
 * Render target write (message type 12, bits 16:13) to entry 0,
 * the last (bit 12), of one source, SIMD16 (10:8 0) or SIMD8 (4),
 * mlen 8 or 4 and what depth and a header (bit 19) take, no reply, end
 * of thread. The header, of a program that has kil, says which pixels. Its dst is the null
 * register's encoding as tested (ARF 0x20).
 */
static u32int*
rtwrite(u32int *k, int esize, int mlen, int kil)
{
	return send(k, esize, Sfrender, 0x20, Farf, 2, 1<<31 | mlen<<25 | 0<<20 | kil<<19 | 12<<13 | 1<<12
		| (esize == 3 ? 4 : 0)<<8);
}

/*
 * OWord dual block read (message type 2, bits 16:13), one of 128 bits
 * for each vertex: m1 the header, m2 which, as integers. Past the
 * surface it reads 0.
 */
static u32int*
pull(u32int *k, int d, int a)
{
	k = argno(threadhead(k, 1), 2, a);
	return send(k, 3, Sfdata, d, Fgrf, 1, 2<<25 | 1<<20 | 1<<19 | 2<<13 | Bargs);
}

/*
 * URB write (opcode 0), the two vertices' interleaved (bits 11:10 1),
 * and used and complete (14, 15): m0 the header, up to m(n).
 */
static u32int*
vwrite(u32int *k, int n)
{
	k = threadhead(k, 0);
	return send(k, 3, Sfurb, 0x20, Farf, 0, 1<<31 | n<<25 | 1<<19 | 1<<15 | 1<<14 | 1<<10);
}

/* RENDER_SURFACE_STATE of a texture */
static void
texsurf(u32int *s, Csrc *t)
{
	s[0] = 1<<29 | t->fmt<<18;		/* SURFTYPE_2D */
	s[1] = t->ga;
	s[2] = (t->h-1)<<19 | (t->w-1)<<6 | t->lod<<2;	/* the levels lie as mip.c puts them */
	s[3] = (t->pitch-1)<<3;
	if(t->tiled)
		s[3] |= 1<<1 | 1<<0;	/* tiled, Y major */
}

/* SAMPLER_STATE, lod levels past the first: wrap, or §5.3's 0 outside, or the edge */
static void
sampler(u32int *s, int how, int wrapu, int wrapv, int lod)
{
	int smooth;

	smooth = (how & Gsmooth) != 0;
	s[0] = (lod != 0)<<20		/* mip filter: 1 the nearest level, 0 none */
		| smooth<<17		/* mag filter: 1 linear, 0 nearest */
		| smooth<<14;		/* min filter */
	/* TCX, TCY: 0 wrap, 2 clamp to the edge, 4 to the border */
	s[1] = lod<<18			/* max LOD, U4.6 */
		| (how & Gclampu ? 2 : wrapu ? 0 : 4)<<6
		| (how & Gclampv ? 2 : wrapv ? 0 : 4)<<3;
	s[2] = Sborder;			/* border colour pointer */
	if(smooth)
		s[3] = 0x3F<<13;	/* address rounding, as Mesa for linear */
}

/* one side's test and what comes of it, as Gen6 has them from bit 3 */
static u32int
side(Stencilside *t)
{
	return "\1\2\3\4\5\6\7\0"[t->func]<<9 | t->fail<<6 | t->zfail<<3 | t->pass;
}

static void
stencil(Stencil *st)
{
	u32int *s;

	s = gpage(State + Sdepth);
	s[0] = 1<<31 | side(&st->front)<<19 | 1<<18	/* test, and write */
		| 1<<15 | side(&st->back)<<3;		/* the back has its own */
	s[1] = (st->rmask<<8 | st->wmask)*0x10001;
	*(u32int*)gpage(State + Scc) = st->ref<<24 | st->ref<<16;
}

/* the state of a call, and its kernel */
static void
setstate(Call *c)
{
	Csrc *t;
	u32int *s;
	int i, zf, sf, df;

	memset(gpage(State), 0, Skern);
	s = gpage(State + Ssurf);
	if(c->zonly)
		s[0] = 7<<29 | B8G8R8A8<<18;	/* SURFTYPE_NULL */
	else{
		s[0] = 1<<29 | c->rtfmt<<18;	/* SURFTYPE_2D */
		s[1] = c->rtga;
		s[2] = (c->rth-1)<<19 | (c->rtw-1)<<6;
		s[3] = (c->rtpitch-1)<<3;	/* linear */
	}
	s = gpage(State + Sbind);
	s[0] = Ssurf;			/* entry 0: the target */
	for(i = 0; i < c->ns; i++){	/* the others: the sources */
		t = &c->s[i];
		s[1+i] = Ssrc + i*Srcsz;
		texsurf(gpage(State + Ssrc + i*Srcsz), t);
		sampler(gpage(State + Ssamp + i*0x10), t->how, t->wrapu, t->wrapv, t->lod);
	}
	s = gpage(State + Sccvp);
	s[0] = fu(-1e35);		/* min depth */
	s[1] = fu(1e35);		/* max depth */
	s = gpage(State + Sblend);	/* BLEND_STATE, target 0 */
	if(blendfactors(c, &sf, &df)){
		s[0] = 1<<31			/* colour blend enable */
			| sf<<20 | df<<15	/* alpha */
			| sf<<5 | df;		/* colour, premultiplied */
		if(c->rtfmt == B8G8R8A8)
			s[1] = 1<<1 | 1<<0;	/* clamp to unorm before and after: saturate */
	}
	if(c->op == D)
		s[1] |= 0xF<<24;		/* write disable: alpha, red, green, blue */
	if(c->z != nil){
		s = gpage(State + Sdepth);	/* DEPTH_STENCIL_STATE */
		/* Zless 1, Zequal 2, Zgreater 4 to the compare functions */
		zf = "\1\2\3\4\5\6\7\0"[c->mode & Zfuncmask];
		s[2] = 1<<31 | zf<<27 | ((c->mode & Zwrite) != 0)<<26;
		if(c->stencil != nil)
			stencil(c->stencil);
	}
	if(c->vert != nil){
		vertstate(c);
		s = gpage(State + Svp);		/* SF_VIEWPORT, and CLIP_VIEWPORT after it */
		s[8] = s[10] = fu(-1);
		s[9] = s[11] = fu(1);
		if(c->vert->rel){
			i = c->narg/4 - 1;
			s = gpage(State + Svargs);	/* SURFTYPE_BUFFER, R32G32B32A32_FLOAT */
			s[0] = 4<<29;
			s[1] = Vbuf + Vargs;
			s[2] = (i>>7 & 0x1FFF)<<19 | (i & 0x7F)<<6;
			s[3] = (i>>20)<<21 | 15<<3;
			s = gpage(State + Sbind);
			s[Bargs] = Svargs;
		}
	}
	if(c->kern != nil){
		memmove(gpage(State + Spush), c->push, sizeof c->push);
		memmove(gpage(State + Skern), c->kern->k, c->kern->n*sizeof(u32int));
	}else if(c->yuv)
		mkyuvkernel(gpage(State + Skern), c->mat);
	else
		mkkernel(gpage(State + Skern), c);
}

/* the batch drawing the n vertices at Vbuf; returns its length */
static int
mkbatch(Call *c, int n)
{
	Kern *kn;
	Vkern *v;
	u32int *b;
	int i, j, attrs, setup;

	v = c->vert;
	kn = c->kern;
	if(kn != nil){
		attrs = (c->m.nf-4)/4;
		setup = kn->setup;
	}else{
		attrs = c->m.tex ? 2 : 1;	/* c, and u v */
		setup = (c->m.tex && c->gouraud ? 10 : 6) + 2*c->zdiscard;	/* past source depth */
	}
	b = gpage(Batch);
	i = 0;
	/*
	 * Sandy Bridge, 3DSTATE_VS: a pipeline flush, CS stall and a
	 * post-sync operation, before VS Function Enable changes; and
	 * before a render cache flush, a post-sync operation.
	 */
	b[i++] = 0x7a000003;		/* PIPE_CONTROL */
	b[i++] = 1<<20 | 1<<1;		/* CS stall, stall at the pixel scoreboard */
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;
	b[i++] = 3<<14;			/* post-sync: write the timestamp, the batch's start */
	b[i++] = (Hws + Tstamp + 16*ig.slot) | 1<<2;	/* global GTT */
	b[i++] = 0; b[i++] = 0;
	/*
	 * The CPU wrote the images: drop what the GPU holds of them
	 * (its render and depth caches keep lines across batches), and
	 * the windows' GTT entries changed. Dropping the translations
	 * needs a post-sync write, as i915's gen6_emit_flush_rcs has it.
	 */
	b[i++] = 0x7a000003;
	b[i++] = 1<<20 | 1<<18 | 1<<14 | 1<<12 | 1<<11 | 1<<10 | 1<<4 | 1<<3 | 1<<2 | 1<<0;
	b[i++] = (Hws + Scratch*4) | 1<<2;
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x69040000;		/* PIPELINE_SELECT 3D */
	b[i++] = 0x680b0001;		/* 3DSTATE_VF_STATISTICS */
	b[i++] = 0x790d0001;		/* 3DSTATE_MULTISAMPLE: one sample, centre */
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78180000;		/* 3DSTATE_SAMPLE_MASK */
	b[i++] = 1;
	b[i++] = 0x61010008;		/* STATE_BASE_ADDRESS, all at State */
	b[i++] = State | 1;		/* general */
	b[i++] = State | 1;		/* surface */
	b[i++] = State | 1;		/* dynamic */
	b[i++] = State | 1;		/* indirect */
	b[i++] = State | 1;		/* instruction */
	b[i++] = 0xfffff001; b[i++] = 0xfffff001; b[i++] = 0xfffff001; b[i++] = 0xfffff001;
	b[i++] = 0x61020000;		/* STATE_SIP */
	b[i++] = 0;
	b[i++] = 0x78050001;		/* 3DSTATE_URB: VS 24 entries or more, in 128 bytes, no GS */
	b[i++] = v != nil ? ((v->nfield > 2+attrs ? v->nfield : 2+attrs)-1)/8<<16 | 2*ig.maxverts
		: (2+attrs-1)/8<<16 | 24;
	b[i++] = 0;
	b[i++] = 0x780d1c02;		/* 3DSTATE_VIEWPORT_STATE_POINTERS */
	b[i++] = Svp + 0x20;
	b[i++] = Svp;
	b[i++] = Sccvp;
	b[i++] = 0x78150003;		/* 3DSTATE_CONSTANT_VS: none */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	if(v != nil){
		b[i-5] |= 1<<12;
		b[i-4] = Vbuf + Vpush - State | (v->nuni+1)/2 - 1;
	}
	b[i++] = 0x78100004;		/* 3DSTATE_VS: off */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	if(v != nil){
		b[i-5] = Vbuf - State;
		b[i-4] = (v->rel ? 1+Bargs : 0)<<18;	/* binding table entries */
		b[i-2] = 1<<20		/* constants and fields from g1 */
			| (v->nfield+1)/2<<11;	/* two fields in each */
		b[i-1] = (ig.maxverts-1)<<25 | 1<<10 | 1<<0;
		/*
		 * The constants are taken in only at a flush, and those of
		 * several draws at once hang the unit (Mesa's crocus, i965).
		 */
		b[i++] = 0x7a000003;
		b[i++] = 1<<13 | 1<<11 | 1<<2;
		b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}
	b[i++] = 0x78160003;		/* 3DSTATE_CONSTANT_GS */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78110005;		/* 3DSTATE_GS: off */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78120002;		/* 3DSTATE_CLIP */
	b[i++] = 1<<10;			/* statistics */
	b[i++] = 0<<31			/* clipping off, as blorp: tri() clips */
		| 4<<13			/* CLIPMODE_ACCEPT_ALL */
		| 1<<9			/* perspective divide off: w is q */
		| 1<<8;			/* non-perspective barycentrics, for c */
	if(v != nil)
		b[i-1] = 1<<31 | 1<<30	/* clipping, z from 0 */
			| 1<<28 | 1<<27 | 1<<26	/* at x, y, z and the guard band, the same as x and y */
			| 1<<8;
	b[i++] = 0;
	b[i++] = 0x78170003;		/* 3DSTATE_CONSTANT_PS */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	if(kn != nil && kn->s->nuni > 0){
		b[i-5] |= 1<<12;		/* buffer 0, its length in registers less 1 */
		b[i-4] = Spush | (kn->s->nuni-1)/8;
	}
	/* a depth stall and flush around a depth buffer change */
	b[i++] = 0x7a000003;
	b[i++] = 1<<13;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;
	b[i++] = 1<<0;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;
	b[i++] = 1<<13;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x79050005;		/* 3DSTATE_DEPTH_BUFFER */
	if(c->z != nil){
		b[i++] = 1<<29			/* SURFTYPE_2D */
			| 1<<27 | 1<<26		/* tiled, Y major: Gen6 draws depth no other way */
			| (c->z->bpp == 2 ? D16 : D24S8)<<18
			| (c->z->pitch-1);
		b[i++] = c->zga;
		b[i++] = (c->rth-1)<<19 | (c->rtw-1)<<6;
		b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}else{
		b[i++] = 7<<29 | 1<<18;		/* SURFTYPE_NULL */
		b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	}
	b[i++] = 0x79100000;		/* 3DSTATE_CLEAR_PARAMS */
	b[i++] = 0;
	b[i++] = 0x79000002;		/* 3DSTATE_DRAWING_RECTANGLE, inclusive */
	b[i++] = c->dr.min.y<<16 | c->dr.min.x;
	b[i++] = (c->dr.max.y-1)<<16 | (c->dr.max.x-1);
	b[i++] = 0;
	b[i++] = 0x780e0002;		/* 3DSTATE_CC_STATE_POINTERS */
	b[i++] = Sblend | 1;
	b[i++] = Sdepth | 1;
	b[i++] = Scc | 1;
	b[i++] = 0x78021002;		/* 3DSTATE_SAMPLER_STATE_POINTERS: PS */
	b[i++] = 0; b[i++] = 0;
	b[i++] = c->ns > 0 ? Ssamp : 0;
	b[i++] = 0x78130012;		/* 3DSTATE_SF */
	b[i++] = attrs<<22		/* output attributes */
		| (attrs+1)/2<<11	/* URB read length, two in each */
		| 1<<4;			/* read offset 1: past the header and position */
	b[i++] = 1<<10			/* statistics; no viewport transform */
		| ((c->mode & Gcw) == 0)<<0;	/* the front counterclockwise */
	b[i++] = 1<<29;			/* cull none: culled before (Noback, Nofront) */
	if(v != nil){
		b[i-2] |= 1<<1;		/* a viewport */
		b[i-1] = cullmode(c)<<29;
	}
	b[i++] = 1<<12;			/* 4 subpixel bits; provoking vertex 0 */
	b[i++] = 0; b[i++] = 0; b[i++] = 0;	/* depth offset */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;	/* attribute swizzles */
	b[i++] = 0; b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0;			/* point sprite */
	b[i++] = kn != nil || c->gouraud ? 0 : 1;	/* constant interpolation of c when flat */
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x78140007;		/* 3DSTATE_WM */
	b[i++] = Skern;
	b[i++] = (c->ns+3)/4<<27	/* samplers, in fours */
		| (1 + c->ns)<<18;	/* binding table entries */
	b[i++] = 0;			/* no scratch */
	b[i++] = 1<<31			/* statistics */
		| setup<<16;		/* constants and setup data from */
	/*
	 * Threads: from about 24, overlapping triangles a few apart in
	 * a batch lose colour writes now and then (a later one's write
	 * lost or landing before an earlier one's) on this linear
	 * target; a Y-tiled target loses none at 40 or 80. Frames are
	 * as fast at 8. A call none of whose fragments share a pixel
	 * (igfxcopy's) has nothing to order and takes every thread.
	 */
	b[i++] = ((c->disjoint ? ig.maxthreads : 8)-1)<<25	/* threads */
		| (c->zdiscard || kn != nil && kn->kil)<<21	/* the shader computes depth */
		| (c->zdiscard || kn != nil && kn->kil)<<20	/* from the source depth */
		| !c->zonly<<19		/* dispatch enable; depth alone needs no shader, as Mesa */
		| (kn != nil && kn->kil)<<22
		| (kn != nil && !kn->wide ? 1<<0 : 1<<1);	/* SIMD8, SIMD16 */
	b[i++] = attrs<<20		/* SF output attributes */
		| (kn != nil || c->m.tex || !c->gouraud ? 1<<10 : 0)	/* perspective pixel barycentrics */
		| (c->gouraud ? 1<<13 : 0);		/* non-perspective, for c */
	b[i++] = 0;
	b[i++] = 0;
	if(v != nil){
		b[i++] = 0x78090000 | 2*v->nfield-1;
		memmove(b+i, v->elem, 2*v->nfield*sizeof(u32int));
		i += 2*v->nfield;
	}else{
		if(kn == nil)
			attrs = 2;		/* a vertex has both */
		b[i++] = 0x78090000 | 2*(2+attrs)-1;	/* 3DSTATE_VERTEX_ELEMENTS */
		b[i++] = 1<<25 | 0x000<<16 | 0;	/* VUE header: zeros */
		b[i++] = 2<<28 | 2<<24 | 2<<20 | 2<<16;
		for(j = 0; j < 1+attrs; j++){	/* x y z w, the attributes: R32G32B32A32_FLOAT */
			b[i++] = 1<<25 | 0x000<<16 | 16*j;
			b[i++] = 1<<28 | 1<<24 | 1<<20 | 1<<16;
		}
	}
	b[i++] = 0x78011102;		/* 3DSTATE_BINDING_TABLE_POINTERS: VS and PS */
	b[i++] = Sbind;
	b[i++] = 0;
	b[i++] = Sbind;
	b[i++] = 0x78080003;		/* 3DSTATE_VERTEX_BUFFERS */
	if(v != nil){
		b[i++] = 0<<26 | c->vsize;
		b[i++] = c->vga;
		b[i++] = c->vga + c->nv*c->vsize - 1;
	}else{
		b[i++] = 0<<26 | c->m.nf*4;
		b[i++] = Vbuf;
		b[i++] = Vbuf + n*c->m.nf*4 - 1;
	}
	b[i++] = 0;
	if(v != nil && c->iga != 0){
		b[i++] = 0x780a0001 | 1<<8;	/* 3DSTATE_INDEX_BUFFER: of 16 bits */
		b[i++] = c->iga;
		b[i++] = c->iga + c->ibytes - 1;
	}
	b[i++] = 0x7b000000 | 4<<10 | 4;	/* 3DPRIMITIVE: TRILIST, sequential */
	b[i++] = n;
	b[i++] = 0;
	b[i++] = 1;
	b[i++] = 0;
	b[i++] = 0;
	if(v != nil){
		b[i-4] = c->first;
		if(c->iga != 0){
			b[i-6] |= 1<<15;	/* by the indices */
			b[i-1] = c->base;
		}else
			b[i-4] += c->base;
	}
	b[i++] = 0x7a000003;		/* PIPE_CONTROL: stall */
	b[i++] = 1<<20 | 1<<1;
	b[i++] = 0; b[i++] = 0; b[i++] = 0;
	b[i++] = 0x7a000003;		/* post-sync, before the flush: the end */
	b[i++] = 3<<14;
	b[i++] = (Hws + Tstamp + 16*ig.slot + 8) | 1<<2;
	b[i++] = 0; b[i++] = 0;
	b[i++] = 0x05000000;		/* MI_BATCH_BUFFER_END; run's flush follows */
	b[i++] = 0;
	return i;
}

Igen igfx6 = {
	.gen	= 6,
	.mhz10	= 125,
	.nring	= 8,
	.wake	= wake,
	.setgtt	= setgtt,
	.sethws	= sethws,
	.tlbinval	= tlbinval,
	.reset	= reset,
	.submit	= submit,
	.inst	= inst,
	.sample	= sample,
	.rtwrite	= rtwrite,
	.pull	= pull,
	.vwrite	= vwrite,
	.setstate	= setstate,
	.mkbatch	= mkbatch,
};
