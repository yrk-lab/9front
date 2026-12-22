/* prfm pldl1keep, [R1, #256] and [R1, #-256]: a hint, never a fault */
#define	PREFETCH	WORD $0xF9808020
#define	PREFETCHB	WORD $0xF8900020

TEXT memcpy(SB), 1, $-4
TEXT memmove(SB), $0
	MOV	from+8(FP), R1
	MOV	n+16(FP), R2

	CMP	R0, R1
	BEQ	_done
	BLT	_backward

_forward:
	MOV	R0, R7
	ADD	R0, R2, R3
	BIC	$63, R2, R4
	CBZ	R4, _f16
	ADD	R0, R4, R4

_floop64:
	PREFETCH
	MOVP	0(R1), R5, R6
	MOVP	16(R1), R8, R9
	MOVP	32(R1), R10, R11
	MOVP	48(R1), R12, R13
	MOVP	R5, R6, 0(R7)
	MOVP	R8, R9, 16(R7)
	MOVP	R10, R11, 32(R7)
	MOVP	R12, R13, 48(R7)
	ADD	$64, R1
	ADD	$64, R7
	CMP	R4, R7
	BNE	_floop64

_f16:
	SUB	R7, R3, R2
	BIC	$15, R2, R4
	CBZ	R4, _floop1
	ADD	R7, R4, R4

_floop16:
	MOVP	(R1)16!, R5, R6
	MOVP	R5, R6, (R7)16!
	CMP	R4, R7
	BNE	_floop16

_floop1:
	CMP	R3, R7
	BEQ	_done
	MOVBU	(R1)1!, R5
	MOVBU	R5, (R7)1!
	B	_floop1

_done:
	RETURN

_backward:
	ADD	R2, R1, R1
	ADD	R2, R0, R3
	BIC	$63, R2, R4
	CBZ	R4, _b16
	SUB	R4, R3, R4

_bloop64:
	SUB	$64, R1
	SUB	$64, R3
	PREFETCHB
	MOVP	48(R1), R12, R13
	MOVP	32(R1), R10, R11
	MOVP	16(R1), R8, R9
	MOVP	0(R1), R5, R6
	MOVP	R12, R13, 48(R3)
	MOVP	R10, R11, 32(R3)
	MOVP	R8, R9, 16(R3)
	MOVP	R5, R6, 0(R3)
	CMP	R4, R3
	BNE	_bloop64

_b16:
	SUB	R0, R3, R2
	BIC	$15, R2, R4
	CBZ	R4, _bloop1
	SUB	R4, R3, R4

_bloop16:
	MOVP	-16(R1)!, R5, R6
	MOVP	R5, R6, -16(R3)!
	CMP	R4, R3
	BNE	_bloop16

_bloop1:
	CMP	R0, R3
	BEQ	_done
	MOVBU	-1(R1)!, R5
	MOVBU	R5, -1(R3)!
	B	_bloop1
