/*
 * void _progop(int op, u32int *d, u32int *a, u32int *b, u32int *c, int n)
 *
 * The operations of prog.h from Osign, 0, to Orsq, 13, but for dp3 and
 * dp4, on four numbers at a time; n is rounded up. progvec.c does the
 * same for machines without such a file.
 */

#define	LOOP(l)	ADDQ $16, SI; SUBL $4, CX; JGT l; RET

/* dst = -(dst < src), or with 3 where either is not a number; 6a and 6l do not agree about CMPPS */
#define	CMPP(s, d, how)	BYTE $0x0F; BYTE $0xC2; BYTE $(0xC0+(d)*8+(s)); BYTE $how

#define	ONES(x)	MOVL $0x3F800000, AX; MOVD AX, x; SHUFPS $0, x, x
#define	SIGN(x)	MOVL $0x80000000, AX; MOVD AX, x; SHUFPS $0, x, x

/* X0 to ⌊X0⌋: whole already if 2^23 or more, or not a number; X5 is ones, X6 signs, X7 2^23 */
#define	FLOOR	\
	CVTTPS2PL X0, X1; \
	CVTPL2PS X1, X1; \
	MOVAPS X0, X2; \
	CMPP(1, 2, 1); \
	ANDPS X5, X2; \
	SUBPS X2, X1; \
	MOVAPS X6, X3; \
	ANDPS X0, X3; \
	ORPS X3, X1; \
	MOVAPS X6, X2; \
	ANDNPS X0, X2; \
	CMPP(7, 2, 1); \
	ANDPS X2, X1; \
	ANDNPS X0, X2; \
	ORPS X2, X1

TEXT _progop(SB), 1, $0
	MOVQ	d+8(FP), DI
	MOVQ	a+16(FP), R8
	MOVQ	b+24(FP), R9
	MOVQ	c+32(FP), R10
	MOVL	n+40(FP), CX
	XORQ	SI, SI
	CMPL	BP, $0
	JEQ	neg
	CMPL	BP, $2
	JLT	mov
	JEQ	add
	CMPL	BP, $4
	JLT	mul
	JEQ	mad
	CMPL	BP, $8
	JLT	min
	JEQ	max
	CMPL	BP, $10
	JLT	cmp
	JEQ	flr
	CMPL	BP, $12
	JLT	frc
	JEQ	rcp
	JMP	rsq

neg:
	SIGN(X6)
neg1:
	MOVUPS	(R8)(SI*1), X0
	XORPS	X6, X0
	MOVUPS	X0, (DI)(SI*1)
	LOOP(neg1)
mov:
	MOVUPS	(R8)(SI*1), X0
	MOVUPS	X0, (DI)(SI*1)
	LOOP(mov)
add:
	MOVUPS	(R8)(SI*1), X0
	MOVUPS	(R9)(SI*1), X1
	ADDPS	X1, X0
	MOVUPS	X0, (DI)(SI*1)
	LOOP(add)
mul:
	MOVUPS	(R8)(SI*1), X0
	MOVUPS	(R9)(SI*1), X1
	MULPS	X1, X0
	MOVUPS	X0, (DI)(SI*1)
	LOOP(mul)
mad:
	MOVUPS	(R8)(SI*1), X0
	MOVUPS	(R9)(SI*1), X1
	MULPS	X1, X0
	MOVUPS	(R10)(SI*1), X1
	ADDPS	X1, X0
	MOVUPS	X0, (DI)(SI*1)
	LOOP(mad)
min:
	MOVUPS	(R8)(SI*1), X0
	MOVUPS	(R9)(SI*1), X1
	MOVAPS	X1, X2
	CMPP(2, 2, 3)	/* where b is not a number, a */
	MOVAPS	X2, X3
	ANDPS	X0, X3
	MINPS	X1, X0
	ANDNPS	X0, X2
	ORPS	X3, X2
	MOVUPS	X2, (DI)(SI*1)
	LOOP(min)
max:
	MOVUPS	(R8)(SI*1), X0
	MOVUPS	(R9)(SI*1), X1
	MOVAPS	X1, X2
	CMPP(2, 2, 3)
	MOVAPS	X2, X3
	ANDPS	X0, X3
	MAXPS	X1, X0
	ANDNPS	X0, X2
	ORPS	X3, X2
	MOVUPS	X2, (DI)(SI*1)
	LOOP(max)
cmp:
	XORPS	X4, X4
cmp1:
	MOVUPS	(R8)(SI*1), X0
	CMPP(4, 0, 1)
	MOVUPS	(R9)(SI*1), X1
	MOVUPS	(R10)(SI*1), X2
	ANDPS	X0, X1
	ANDNPS	X2, X0
	ORPS	X1, X0
	MOVUPS	X0, (DI)(SI*1)
	LOOP(cmp1)
flr:
	ONES(X5)
	SIGN(X6)
	MOVL	$0x4B000000, AX
	MOVD	AX, X7
	SHUFPS	$0, X7, X7
flr1:
	MOVUPS	(R8)(SI*1), X0
	FLOOR
	MOVUPS	X1, (DI)(SI*1)
	LOOP(flr1)
frc:
	ONES(X5)
	SIGN(X6)
	MOVL	$0x4B000000, AX
	MOVD	AX, X7
	SHUFPS	$0, X7, X7
frc1:
	MOVUPS	(R8)(SI*1), X0
	MOVAPS	X0, X4
	FLOOR
	SUBPS	X1, X4
	MOVUPS	X4, (DI)(SI*1)
	LOOP(frc1)
rcp:
	ONES(X5)
rcp1:
	MOVUPS	(R8)(SI*1), X0
	MOVAPS	X5, X1
	DIVPS	X0, X1
	MOVUPS	X1, (DI)(SI*1)
	LOOP(rcp1)
rsq:
	ONES(X5)
	SIGN(X6)
rsq1:
	MOVUPS	(R8)(SI*1), X0
	SQRTPS	X0, X1
	MOVAPS	X6, X0
	ANDNPS	X1, X0		/* √-0 is -0 */
	MOVAPS	X5, X1
	DIVPS	X0, X1
	MOVUPS	X1, (DI)(SI*1)
	LOOP(rsq1)
