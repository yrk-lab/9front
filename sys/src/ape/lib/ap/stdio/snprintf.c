/*
 * pANS stdio -- sprintf
 */
#include "iolib.h"

int snprintf(char *buf, size_t nbuf, const char *fmt, ...){
	int n;
	char c;
	FILE *f;
	va_list args;
	/* C99's length query: a byte, not a malloc'd buffer that leaks */
	if(buf==NULL || nbuf==0){
		buf=&c;
		nbuf=1;
	}
	f=_IO_sopenw();
	if(f==NULL)
		return 0;
	setvbuf(f, buf, _IOFBF, nbuf);
	va_start(args, fmt);
	n=vfprintf(f, fmt, args);
	va_end(args);
	_IO_sclose(f);
	return n;
}
