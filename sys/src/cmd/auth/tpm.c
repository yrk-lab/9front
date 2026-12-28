/*
 * show the machine's tpm; seal the nvram with it, or undo that.
 * nvramfs(4) does the work.
 */
#include <u.h>
#include <libc.h>
#include <authsrv.h>

char ctl[] = "/mnt/nvram/ctl";

void
usage(void)
{
	fprint(2, "usage: auth/tpm [seal [-p] | unseal | pin]\n");
	exits("usage");
}

void
show(void)
{
	char buf[512];
	int fd, n;

	if((fd = open(ctl, OREAD)) < 0)
		sysfatal("no auth/nvramfs here: %r");
	while((n = read(fd, buf, sizeof buf)) > 0)
		write(1, buf, n);
	if(n < 0)
		sysfatal("%r");
}

void
tell(char *cmd, char *pin)
{
	int fd;

	if((fd = open(ctl, OWRITE)) < 0)
		sysfatal("no auth/nvramfs here: %r");
	if(fprint(fd, *pin != '\0'? "%s %s": "%s", cmd, pin) < 0)
		sysfatal("%r");
}

char*
askpin(char *prompt)
{
	char *p;

	if((p = readcons(prompt, nil, 1)) == nil || *p == '\0')
		sysfatal("no pin");
	return p;
}

void
main(int argc, char **argv)
{
	char *pin;

	argv0 = "auth/tpm";
	if(argc == 1)
		show();
	else if(argc == 2 && strcmp(argv[1], "seal") == 0)
		tell("seal", "");
	else if(argc == 3 && strcmp(argv[1], "seal") == 0 && strcmp(argv[2], "-p") == 0){
		pin = askpin("new tpm pin");
		if(strcmp(pin, askpin("confirm tpm pin")) != 0)
			sysfatal("pin mismatch");
		tell("seal", pin);
	}else if(argc == 2 && strcmp(argv[1], "unseal") == 0)
		tell("unseal", "");
	else if(argc == 2 && strcmp(argv[1], "pin") == 0)
		tell("pin", askpin("tpm pin"));
	else
		usage();
	exits(nil);
}
