/*
 * Messages to and from the VideoCore's firmware: a service, by its
 * four letters.
 */
typedef struct Vchi Vchi;
struct Vchi
{
	void	(*recv)(void*, int);	/* called by the kproc: may not send or wait */

	/* vchiq.c's */
	ulong	msgid;	/* ports */
	int	open;
	struct {
		QLock;		/* held while one is under way */
		Rendez;
		int	busy;
		int	actual;
		uchar	*list;
	} bulk[2];
};

enum {
	Vctx,		/* bulk to the firmware */
	Vcrx,		/* and from it */
};

char*	vchiopen(Vchi*, char *name, int version, int minversion);
int	vchisend(Vchi*, void*, int);
int	vchibulk(Vchi*, int dir, void*, long);
int	vcwaitfor(Rendez*, int(*)(void*), void*, int ms);

int	vcvchiq(ulong);	/* vcore.c */
