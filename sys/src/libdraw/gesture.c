#include <u.h>
#include <libc.h>
#include <draw.h>
#include <mouse.h>

/*
 * How many lines of h pixels to scroll for a gesture: down through
 * the text when the fingers go up, as it follows them, or less than
 * 0 for back.  *y is the travel scrolled for already.
 */
int
gesturelines(Gesture *g, int *y, int h)
{
	int n;

	if(g->phase == 'b')
		*y = 0;
	n = (*y - g->d.y) / h;
	*y -= n*h;
	return n;
}
