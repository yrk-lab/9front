#include <u.h>
#include "fns.h"
#include "efi.h"

UINTN MK;
EFI_HANDLE IH;
EFI_SYSTEM_TABLE *ST;

void* (*open)(char *name);
int (*read)(void *f, void *data, int len);
void (*close)(void *f);
void (*stop)(void);

/*
 * on ia32 and amd64, we use IMAGE_FILE_RELOCS_STRIPPED which
 * disables relocations, so this is a no-op.
 *
 * on arm64, the EFI loader can move our code, so we need to
 * update some of our stored addresses (such as callbacks)
 * which assume we are loaded at our requested base address.
 */
extern void *rebase(void *addr);

void
putc(int c)
{
	CHAR16 w[2];

	w[0] = c;
	w[1] = 0;
	eficall(ST->ConOut->OutputString, ST->ConOut, w);
}

int
getc(void)
{
	EFI_INPUT_KEY k;

	if(eficall(ST->ConIn->ReadKeyStroke, ST->ConIn, &k))
		return 0;
	return k.UnicodeChar;
}

void
usleep(int us)
{
	eficall(ST->BootServices->Stall, (UINTN)us);
}

void
unload(void)
{
	eficall(ST->BootServices->ExitBootServices, IH, MK);
}

void
memconf(char **cfg)
{
	static uchar memtype[EfiMaxMemoryType] = {
		[EfiReservedMemoryType]		2,
		[EfiLoaderCode]			1,
		[EfiLoaderData]			1,
		[EfiBootServicesCode]		2,
		[EfiBootServicesData]		2,
		[EfiRuntimeServicesCode]	2,
		[EfiRuntimeServicesData]	2,
		[EfiConventionalMemory]		1,
		[EfiUnusableMemory]		2,
		[EfiACPIReclaimMemory]		3,
		[EfiACPIMemoryNVS]		4,
		[EfiMemoryMappedIO]		2,
		[EfiMemoryMappedIOPortSpace]	2,
		[EfiPalCode]			2,
	};
	UINTN mapsize, entsize;
	EFI_MEMORY_DESCRIPTOR *t;
	uchar mapbuf[96*1024], *p, m;
	UINT32 entvers;
	char *s;

	mapsize = sizeof(mapbuf);
	entsize = sizeof(EFI_MEMORY_DESCRIPTOR);
	entvers = 1;
	if(eficall(ST->BootServices->GetMemoryMap, &mapsize, mapbuf, &MK, &entsize, &entvers))
		return;

	/* only called to get MK for ExitBootServices() */
	if(cfg == nil)
		return;

	s = *cfg;
	for(p = mapbuf; mapsize >= entsize; p += entsize, mapsize -= entsize){
		t = (EFI_MEMORY_DESCRIPTOR*)p;

		m = 0;
		if(t->Type < EfiMaxMemoryType)
			m = memtype[t->Type];

		if(m == 0)
			continue;

		if(s == *cfg)
			memmove(s, "*e820=", 6), s += 6;
		s = hexfmt(s, 1, m), *s++ = ' ';
		s = hexfmt(s, 16, t->PhysicalStart), *s++ = ' ';
		s = hexfmt(s, 16, t->PhysicalStart + t->NumberOfPages * 4096ULL), *s++ = ' ';
	}
	*s = '\0';
	if(s > *cfg){
		s[-1] = '\n';
		/* print(*cfg); -- no printing allowed, can change MK */
		*cfg = s;
	}
}

static void
acpiconf(char **cfg)
{
	static EFI_GUID ACPI_20_TABLE_GUID = {
		0x8868e871, 0xe4f1, 0x11d3,
		0xbc, 0x22, 0x00, 0x80,
		0xc7, 0x3c, 0x88, 0x81,
	};
	static EFI_GUID ACPI_10_TABLE_GUID = {
		0xeb9d2d30, 0x2d88, 0x11d3,
		0x9a, 0x16, 0x00, 0x90,
		0x27, 0x3f, 0xc1, 0x4d,
	};
	EFI_CONFIGURATION_TABLE *t;
	uintptr pa;
	char *s;
	int n;

	pa = 0;
	t = ST->ConfigurationTable;
	n = ST->NumberOfTableEntries;
	while(--n >= 0){
		if(memcmp(&t->VendorGuid, &ACPI_10_TABLE_GUID, sizeof(EFI_GUID)) == 0){
			if(pa == 0)
				pa = (uintptr)t->VendorTable;
		} else if(memcmp(&t->VendorGuid, &ACPI_20_TABLE_GUID, sizeof(EFI_GUID)) == 0)
			pa = (uintptr)t->VendorTable;
		t++;
	}

	if(pa){
		s = *cfg;
		memmove(s, "*acpi=0x", 8), s += 8;
		s = hexfmt(s, 0, pa), *s++ = '\n';
		*s = '\0';
		*cfg = s;
	}
}


static int
topbit(ulong mask)
{
	int bit = 0;

	while(mask != 0){
		mask >>= 1;
		bit++;
	}
	return bit;
}

static int
lowbit(ulong mask)
{
	int bit = 0;

	while((mask & 1) == 0){
		mask >>= 1;
		bit++;
	}
	return bit;
}

static ulong
decval(char **s)
{
	ulong v;

	v = 0;
	while(**s >= '0' && **s <= '9')
		v = v*10 + *(*s)++ - '0';
	return v;
}

/*
 * the panel's shape from the gop's edid: the first detailed timing's
 * size in pixels, or else the picture's in cm; 0 if there is none.
 * Its width in mm too, 0 if not given
 */
static int
edidshape(EFI_HANDLE h, ulong *pw, ulong *ph, ulong *mm)
{
	static EFI_GUID EFI_EDID_ACTIVE_PROTOCOL_GUID = {
		0xbd8c1056, 0x9f36, 0x44ec,
		0x92, 0xa8, 0xa6, 0x33,
		0x7f, 0x81, 0x79, 0x86,
	};
	static EFI_GUID EFI_EDID_DISCOVERED_PROTOCOL_GUID = {
		0x1c0c34f6, 0xd380, 0x41fa,
		0xa0, 0x49, 0x8a, 0xd0,
		0x6c, 0x1a, 0x66, 0xaa,
	};
	EFI_EDID_PROTOCOL *e;
	uchar *b;

	e = nil;
	if(eficall(ST->BootServices->HandleProtocol, h, &EFI_EDID_ACTIVE_PROTOCOL_GUID, &e) || e == nil || e->SizeOfEdid < 128)
		if(eficall(ST->BootServices->HandleProtocol, h, &EFI_EDID_DISCOVERED_PROTOCOL_GUID, &e) || e == nil || e->SizeOfEdid < 128)
			return 0;
	b = e->Edid;
	if(b == nil || memcmp(b, "\0\xFF\xFF\xFF\xFF\xFF\xFF\0", 8) != 0)
		return 0;
	if(b[22] != 0)	/* else b[21] is a ratio */
		*mm = b[21]*10;
	if(b[54] != 0 || b[55] != 0){
		if(b[66] != 0 || (b[68]&0xF0) != 0)
			*mm = b[66] | (b[68]&0xF0)<<4;
		/* the preferred mode's own size, as auto asks for */
		*pw = b[56] | (b[58]&0xF0)<<4;
		*ph = b[59] | (b[61]&0xF0)<<4;
		return 2;
	}
	*pw = b[21];
	*ph = b[22];
	return *pw != 0 && *ph != 0;
}

/*
 * vgasize=auto or WxH[xD], as 9boot on a bios does: a gop mode of
 * that size, set just before the kernel runs, so the kernel's boot
 * screen is there from its first line; auto takes the size from the
 * monitor's edid (without one, the firmware's mode stays).  Without a mode of
 * that size the largest that fits will do, of the panel's shape if
 * one is, till vga(8) sets the size itself.  A mode not of the
 * panel's shape, which the panel stretches, gives *bootaspect; its
 * dpi, where the edid has its size, is *bootdpi.
 */
static void
gopmode(EFI_HANDLE h, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop, char **cfg)
{
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;
	UINTN size;
	char buf[64], *s;
	ulong w, h0, pw, ph, mm, x, y, area, sarea;
	int i, md, ms, dt;

	if(getconf("*bootscreen=", buf) != nil || (s = getconf("vgasize=", buf)) == nil)
		return;
	pw = ph = mm = 0;
	dt = edidshape(h, &pw, &ph, &mm);
	if(memcmp(s, "auto", 4) == 0 && (s[4] == 0 || s[4] == ',')){
		if(dt == 2){
			w = pw;
			h0 = ph;
		}else if(gop->Mode->Info != nil
		&& gop->Mode->Info->HorizontalResolution > 640
		&& gop->Mode->Info->VerticalResolution > 480){
			/* no edid: the firmware's own mode, mostly the panel's */
			w = gop->Mode->Info->HorizontalResolution;
			h0 = gop->Mode->Info->VerticalResolution;
		}else	/* or only its 640x480: the largest */
			w = h0 = 0xFFFF;
	}else{
		w = decval(&s);
		if(*s++ != 'x')
			return;
		h0 = decval(&s);
	}
	if(w == 0 || h0 == 0)
		return;
	/* bootaspect=w:h, the panel's shape, where neither says it */
	if((s = getconf("bootaspect=", buf)) != nil){
		x = decval(&s);
		if(*s++ == ':' && (y = decval(&s)) != 0 && x != 0){
			pw = x;
			ph = y;
		}
	}
	md = ms = -1;
	area = sarea = 0;
	for(i=0; i<gop->Mode->MaxMode; i++){
		info = nil;
		if(eficall(gop->QueryMode, gop, (UINTN)i, &size, &info) || info == nil)
			continue;
		if(info->PixelFormat >= PixelBltOnly)
			continue;
		x = info->HorizontalResolution;
		y = info->VerticalResolution;
		if(x > w || y > h0)
			continue;
		if(x*y > area){
			area = x*y;
			md = i;
		}
		if(pw != 0 && x*y > sarea && x*ph+x*ph/100 >= y*pw && y*pw+y*pw/100 >= x*ph){
			sarea = x*y;
			ms = i;
		}
	}
	/* no edid: the panel's shape is the mode's, the largest that fits */
	if(pw == 0 && md >= 0 && eficall(gop->QueryMode, gop, (UINTN)md, &size, &info) == 0 && info != nil){
		pw = info->HorizontalResolution;
		ph = info->VerticalResolution;
	}
	if(ms >= 0 && area != w*h0)	/* not over the very size asked for */
		md = ms;
	if(md < 0){
		print("gop: no mode to fit\n");
		return;
	}
	if(md != gop->Mode->Mode && eficall(gop->SetMode, gop, (UINTN)md))
		return;
	info = gop->Mode->Info;
	x = info->HorizontalResolution;
	y = info->VerticalResolution;
	if(pw != 0 && ph != 0 && pw*y != ph*x){
		s = *cfg;
		memmove(s, "*bootaspect=", 12), s += 12;
		s = decfmt(s, 0, pw), *s++ = ':';
		s = decfmt(s, 0, ph), *s++ = '\n';
		*s = '\0';
		*cfg = s;
	}
	/* as vga(8) works it out, so the boot screen's logo keeps its size */
	if(mm != 0 && (x = (x*254 + mm*5) / (mm*10)) >= 50 && x <= 1000){
		s = *cfg;
		memmove(s, "*bootdpi=", 9), s += 9;
		s = decfmt(s, 0, x), *s++ = '\n';
		*s = '\0';
		*cfg = s;
	}
}

void
screenconf(char **cfg)
{
	static EFI_GUID EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID = {
		0x9042a9de, 0x23dc, 0x4a38,
		0x96, 0xfb, 0x7a, 0xde,
		0xd0, 0x80, 0x51, 0x6a,
	};
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
	EFI_HANDLE *Handles;
	UINTN Count;

	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info;
	ulong mr, mg, mb, mx, mc;
	int i, bits, depth;
	char *s;

	if(findconf("*bootscreen=") != nil)
		return;
	Count = 0;
	Handles = nil;
	if(eficall(ST->BootServices->LocateHandleBuffer,
		ByProtocol, &EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, nil, &Count, &Handles))
		return;

	for(i=0; i<Count; i++){
		gop = nil;
		if(eficall(ST->BootServices->HandleProtocol,
			Handles[i], &EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, &gop))
			continue;

		if(gop == nil)
			continue;
		gopmode(Handles[i], gop, cfg);
		if((info = gop->Mode->Info) == nil)
			continue;
		switch(info->PixelFormat){
		default:
			continue;	/* unsupported */

		case PixelRedGreenBlueReserved8BitPerColor:
			mr = 0x000000ff;
			mg = 0x0000ff00;
			mb = 0x00ff0000;
			mx = 0xff000000;
			break;

		case PixelBlueGreenRedReserved8BitPerColor:
			mb = 0x000000ff;
			mg = 0x0000ff00;
			mr = 0x00ff0000;
			mx = 0xff000000;
			break;

		case PixelBitMask:
			mr = info->PixelInformation.RedMask;
			mg = info->PixelInformation.GreenMask;
			mb = info->PixelInformation.BlueMask;
			mx = info->PixelInformation.ReservedMask;
			break;
		}

		if((depth = topbit(mr | mg | mb | mx)) == 0)
			continue;

		/* make sure we have linear framebuffer */
		if(gop->Mode->FrameBufferBase == 0)
			continue;
		if(gop->Mode->FrameBufferSize == 0)
			continue;

		goto Found;
	}
	return;

Found:
	s = *cfg;
	memmove(s, "*bootscreen=", 12), s += 12;
	s = decfmt(s, 0, info->PixelsPerScanLine), *s++ = 'x';
	s = decfmt(s, 0, info->VerticalResolution), *s++ = 'x';
	s = decfmt(s, 0, depth), *s++ = ' ';

	while(depth > 0){
		if(depth == topbit(mr)){
			mc = mr;
			*s++ = 'r';
		} else if(depth == topbit(mg)){
			mc = mg;
			*s++ = 'g';
		} else if(depth == topbit(mb)){
			mc = mb;
			*s++ = 'b';
		} else if(depth == topbit(mx)){
			mc = mx;
			*s++ = 'x';
		} else {
			break;
		}
		bits = depth - lowbit(mc);
		s = decfmt(s, 0, bits);
		depth -= bits;
	}
	*s++ = ' ';

	*s++ = '0', *s++ = 'x';
	s = hexfmt(s, 0, gop->Mode->FrameBufferBase), *s++ = '\n';
	*s = '\0';

	if(!bootquiet)
		print(*cfg);
	*cfg = s;
}

void
eficonfig(char **cfg)
{
	/* memconf(cfg); -- must be called right before unload() */
	acpiconf(cfg);
	/* screenconf at boot, after plan9.ini's vgasize */
}

EFI_STATUS
efimain(EFI_HANDLE ih, EFI_SYSTEM_TABLE *st)
{
	char path[MAXPATH], *kern;
	void *f;

	IH = ih;
	ST = st;

	f = nil;
	if(pxeinit(&f) && isoinit(&f) && fsinit(&f))
		print("no boot devices\n");

	open = rebase(open);
	read = rebase(read);
	close = rebase(close);
	if(stop) stop = rebase(stop);

	for(;;){
		kern = configure(f, path);
		f = open(kern);
		if(f == nil){
			print("not found\n");
			continue;
		}
		print(bootkern(f));
		print("\n");
		close(f);
		f = nil;
	}
}
