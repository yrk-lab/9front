/* the SMBus of an Intel chipset, smbus.c */
int	smbusinit(void);
void	smbusend(void);
int	smbusread(int addr, int cmd, uchar *p, int n);
int	smbusreadbyte(int addr, int cmd);
int	smbuswrite(int addr, int cmd, uchar *p, int n);
int	smbusnotified(void);
int	smbuswait(int ms);
void	smbusalarm(void);
int	smbuscpu(void);
extern int	smbusintr;
