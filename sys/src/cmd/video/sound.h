/* sound.c: a film's sound; needs mp4.h */
void	soundstart(Mp4*);
vlong	soundtime(void);	/* where in the film it is, ns; -1 no sound now */
void	soundpause(int);
void	soundstop(void);
