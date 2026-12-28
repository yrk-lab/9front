struct Tpm
{
	int	fd;
	int	vers;		/* 12 or 20 */
	uchar	*p;		/* next byte of buf to fill or take */
	uchar	*ep;		/* end of the reply */
	uchar	buf[4096];
};

#define	get2(p)	((p)[0]<<8 | (p)[1])
#define	get4(p)	((ulong)((p)[0]<<24 | (p)[1]<<16 | (p)[2]<<8 | (p)[3]))

/* tpm.c */
void	start(Tpm*, int, ulong);
void	put1(Tpm*, int);
void	put2(Tpm*, int);
void	put4(Tpm*, ulong);
void	putn(Tpm*, void*, int);
ulong	rpc(Tpm*);
uchar*	take(Tpm*, int);
int	fail(ulong);

/* tpm12.c */
ulong	startup12(Tpm*);
int	seal12(Tpm*, char*, void*, int, uchar*, int);
int	unseal12(Tpm*, char*, uchar*, int, void*, int);
char*	state12(Tpm*, char*, char*);

/* tpm20.c */
ulong	startup20(Tpm*);
ulong	probe20(Tpm*);
void	flush20(Tpm*);
void	shutdown20(Tpm*);
int	seal20(Tpm*, char*, void*, int, uchar*, int);
int	unseal20(Tpm*, char*, uchar*, int, void*, int);
char*	state20(Tpm*, char*, char*);
