/* flt.c: float32 arithmetic with integers; a float is its bits */
enum
{
	Fone	= 0x3F800000,
};

u32int	_fladd(u32int, u32int);
u32int	_flsub(u32int, u32int);
u32int	_flmul(u32int, u32int);
u32int	_fldiv(u32int, u32int);
u32int	_flneg(u32int);
u32int	_flrsq(u32int);
u32int	_fllg2(u32int);
u32int	_flex2(u32int);
u32int	_flflr(u32int);
int	_flless(u32int, u32int);
int	_flfinite(u32int);
vlong	_flfix(u32int, int);
u32int	_flflt(vlong, int);
ushort	_fltohalf(u32int);
u32int	_flofhalf(ushort);
