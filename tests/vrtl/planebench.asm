; Times writes to the VGA's planes in vrtl: prints the timer ticks (55 ms) of each kind of loop
; Copyright (C) 2026 René Rebe <rene@exactco.de>
; SPDX-License-Identifier: GPL-2.0-only
; nasm -f bin -o PLANEBEN.COM planebench.asm

cpu 386
org 0x100

BYTES   equ 16000
PASSES  equ 4000

%macro timed 2 ; label of the loop body, index of the result
        call ticks
        mov [since], ax
        mov bp, PASSES
%%pass: call %1
        dec bp
        jnz %%pass
        call ticks
        sub ax, [since]
        mov [results + %2 * 2], ax
%endmacro

        mov ax, 0x13
        int 0x10
        mov ax, 0xA000
        mov es, ax
        timed bytes_loop, 3     ; chained: plain memory
        mov dx, 0x3C4           ; unchained, all planes
        mov ax, 0x0604
        out dx, ax
        mov ax, 0x0F02
        out dx, ax
        timed string_fill, 0
        timed bytes_loop, 1
        mov dx, 0x3CE           ; write mode 1: copies of the latches
        mov ax, 0x4105
        out dx, ax
        timed string_copy, 2
        mov ax, 3
        int 0x10
        mov si, results
        mov cx, 4
.print: lodsw
        call number
        mov dl, ' '
        mov ah, 2
        int 0x21
        loop .print
        mov ax, 0x4C00
        int 0x21

string_fill:
        xor di, di
        mov cx, BYTES
        mov al, 0x55
        rep stosb
        ret
bytes_loop:
        xor di, di
        mov cx, BYTES
        mov al, 0x33
.next:  mov [es:di], al
        inc di
        dec cx
        jnz .next
        ret
string_copy:
        push ds
        push es
        pop ds
        xor si, si
        mov di, BYTES
        mov cx, BYTES
        rep movsb
        pop ds
        ret

ticks:  push es
        xor ax, ax
        mov es, ax
        mov ax, [es:0x46C]
        pop es
        ret
number: ; ax in decimal
        push cx
        xor cx, cx
        mov bx, 10
.digit: xor dx, dx
        div bx
        push dx
        inc cx
        test ax, ax
        jnz .digit
.out:   pop dx
        add dl, '0'
        mov ah, 2
        int 0x21
        loop .out
        pop cx
        ret

since   dw 0
results dw 0, 0, 0, 0
