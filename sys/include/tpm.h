#pragma	lib	"libtpm.a"
#pragma	src	"/sys/src/libtpm"

typedef struct Tpm Tpm;
#pragma incomplete Tpm

enum {
	Tpmmaxdata	= 128,		/* most that tpmseal takes */
	Tpmmaxblob	= 400,		/* room for what it returns */
};

extern	char	Etpmpin[];		/* errstr after a wrong pin */

extern	Tpm*	tpmopen(void);
extern	void	tpmclose(Tpm*);
extern	int	tpmseal(Tpm*, char*, void*, int, uchar*, int);
extern	int	tpmunseal(Tpm*, char*, uchar*, int, void*, int);
extern	char*	tpmstate(Tpm*, char*, char*);
