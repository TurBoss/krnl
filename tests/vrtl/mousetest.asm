; Test of vrtl's mouse driver: exits with the failed step or 0. With an argument it then waits in mode 12h for a key and
; exits with 40h, + 1 if its handler was called for a move, + 2 for one press of the left button, + 4 if the driver has the
; position that the handler got last.
; Copyright (C) 2026 René Rebe <rene@exactco.de>
; SPDX-License-Identifier: GPL-2.0-only
; nasm -f bin -o MOUSETST.COM mousetest.asm

cpu 386
org 0x100

%macro step 1
        mov byte [current], %1
%endmacro

        step 1 ; the driver, with three buttons
        xor ax, ax
        int 0x33
        cmp ax, 0xFFFF
        jne fail
        cmp bx, 3
        jne fail

        step 2 ; a place, in cells of 8 by 8 in text modes
        mov ax, 4
        mov cx, 100
        mov dx, 50
        int 0x33
        mov ax, 3
        int 0x33
        cmp cx, 96
        jne fail
        cmp dx, 48
        jne fail
        test bx, bx
        jnz fail

        step 3 ; kept within its range
        mov ax, 7
        mov cx, 80
        xor dx, dx
        int 0x33
        mov ax, 3
        int 0x33
        cmp cx, 80
        jne fail
        mov ax, 4
        mov cx, 600
        mov dx, 900
        int 0x33
        mov ax, 3
        int 0x33
        cmp cx, 80
        jne fail
        cmp dx, 192
        jne fail

        step 4 ; nothing has moved or was pressed
        mov ax, 0x0B
        int 0x33
        or cx, dx
        jnz fail
        mov ax, 5
        xor bx, bx
        int 0x33
        test bx, bx
        jnz fail

        step 5 ; its state can be saved, and it tells what it is
        mov ax, 0x15
        int 0x33
        test bx, bx
        jz fail
        cmp bx, 256
        ja fail
        mov ax, 0x16
        mov dx, buffer
        int 0x33
        xor ax, ax
        int 0x33
        mov ax, 0x17
        mov dx, buffer
        int 0x33
        mov ax, 3
        int 0x33
        cmp cx, 80
        jne fail
        mov ax, 0x24
        int 0x33
        cmp ch, 4
        jne fail

        step 0
        cmp byte [0x80], 0
        je fail
        mov ax, 0x12
        int 0x10
        xor ax, ax
        int 0x33
        mov ax, 0x0C
        mov cx, 0x7F
        mov dx, handler
        int 0x33
        mov ax, 1
        int 0x33
        xor ah, ah
        int 0x16
        mov ax, 5
        xor bx, bx
        int 0x33
        mov byte [current], 0x40
        cmp bx, 1
        jne .moved
        or byte [current], 2
.moved: cmp word [moves], 0
        je .same
        or byte [current], 1
.same:  mov ax, 3
        int 0x33
        cmp cx, [last_x]
        jne .done
        cmp dx, [last_y]
        jne .done
        or byte [current], 4
.done:  mov ax, 3
        int 0x10
fail:   mov ah, 0x4C
        mov al, [current]
        int 0x21

handler: ; called far by the driver
        push ds
        push cs
        pop ds
        test ax, 1
        jz .place
        inc word [moves]
.place: mov [last_x], cx
        mov [last_y], dx
        pop ds
        retf

current db 0
moves   dw 0
last_x  dw 0
last_y  dw 0
buffer  times 256 db 0
