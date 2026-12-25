/* color.c */
extern	void		choosecolor(Vnc*);
extern	void		(*cvtpixels)(uchar*, uchar*, int);
extern  void            settranslation(Vnc*);

/* cursor.c */
extern	void		initcursor(void);
extern	void		docursor(Vnc*, Rectangle);
extern	void		domaccursor(Vnc*, Rectangle);

/* draw.c */
extern	void		sendencodings(Vnc*);
extern	void		requestupdate(Vnc*, int);
extern	void		askagain(Vnc*);
extern	int		haveall(Vnc*);
extern	void		senddim(Vnc*);
extern	void		initfb(Vnc*);
extern	void		redraw(Vnc*);
extern	void		readfromserver(Vnc*);
extern	uchar*		fbaddr(Point);
extern	void		fillrect(Rectangle, uchar*);
extern	Point		winpt(Vnc*, Point);
extern	Point		srvpt(Vnc*, Point);
extern	int		vpixb;
extern	int		pixb;
extern	void		(*pixcp)(uchar*, uchar*);

extern	uchar	zero[];

/* scale.c */
extern	void		setscale(Point, Point);
extern	Rectangle	scalerect(Rectangle);
extern	void		scale(ulong*, Rectangle);

/* tri.c */
extern	int		hastri(void);
extern	int		trisize(Point, Point);
extern	void		trifree(void);
extern	void		triload(Rectangle, uchar*, long, Rectangle, Point, Point);

/* zrle.c */
extern	void		dozrle(Vnc*, Rectangle);

/* vncv.c */
extern	void		startproc(void(*)(Vnc*), Vnc*);
extern	char		*charset;
extern	char		*encodings;
extern	int		autoscale;
extern	int		bpp12;
extern	int		bpp16;
extern	Vnc*		vnc;
extern	int		mousefd;

/* wsys.c */
extern	void		adjustwin(Vnc*, int);
extern	void		readkbd(Vnc*);
extern	void		initmouse(void);
extern	void		mousewarp(Vnc*, Point);
extern	void		readmouse(Vnc*);
extern  void            writesnarf(Vnc*, long);
extern  void            checksnarf(Vnc*);
