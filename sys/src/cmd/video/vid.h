/* vid.c */
void	vidinit(void);
void	viddecode(Avc*, uchar*, ulong);
void	vidshow(Avc*, int, Image**);
double	vidrate(Avc*);
int	vidflags(Avc*);
void	vidstats(void);
