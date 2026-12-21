org 0x2800

define COLOR_WHITE 0xffffffff
define COLOR_BLACK 0

la	si, msg
mov	edx, COLOR_WHITE
xor	eex, eex

push	si
push	edx
push	eex
call	printmsg
add	sp, 4 * 3

xor	ah, ah
xor	al, al

mov	si, 0x2a00
mov	edx, 1
mov	eex, 0x00050001
int	0x2

cmp	edx, 0
jne	s2_read_fail

jmp	0x2a00

.printmsg
	push	bp
	mov	bp, sp
	pshall

	mov	si, dword[bp + 16]
	mov	edx, dword[bp + 12]
	mov	eex, dword[bp + 8]
	mov	ah, 2
	int	0x1

	popall
	mov	sp, bp
	pop	bp
	ret

.s2_read_fail
	la	si, s2_rf
	mov	edx, COLOR_WHITE
	xor	eex, eex
	call	printmsg
	jmp	$


.msg defb "Loading second stage bootloader.", 0
.s2_rf defb "Failed to read the second stage bootloader.", 0
