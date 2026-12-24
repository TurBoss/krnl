; Test of vrtl's hard disk of INT 13h, an image whose sectors begin with their numbers: exits with the failed step or 0.
; Copyright (C) 2026 René Rebe <rene@exactco.de>
; SPDX-License-Identifier: GPL-2.0-only
; nasm -f bin -o DISKTEST.COM disktest.asm

cpu 386
org 0x100

SECTORS equ 4096

%macro step 1
        mov byte [current], %1
%endmacro
%macro disk 1 ; AH; fails with the carry
        mov ah, %1
        mov dl, 0x80
        int 0x13
        jc fail
%endmacro

        mov [packet.segment], ds
        step 1 ; one disk of 16 heads and 63 sectors
        disk 0x08
        cmp dl, 1
        jne fail
        cmp dh, 15
        jne fail
        and cl, 63
        cmp cl, 63
        jne fail

        step 2 ; sectors by cylinder, head and sector
        mov bx, buffer
        mov cx, 0x0002
        xor dh, dh
        mov al, 1
        disk 0x02
        cmp dword [buffer], 1
        jne fail
        mov cx, 0x0103
        mov dh, 2
        mov al, 2
        disk 0x02
        cmp al, 2
        jne fail
        cmp dword [buffer], (1 * 16 + 2) * 63 + 2
        jne fail
        cmp dword [buffer + 512], (1 * 16 + 2) * 63 + 3
        jne fail

        step 3 ; by their numbers
        mov bx, 0x55AA
        disk 0x41
        cmp bx, 0xAA55
        jne fail
        mov si, packet
        disk 0x42
        cmp dword [buffer], 3000
        jne fail
        cmp dword [buffer + 512], 3001
        jne fail

        step 4 ; written and read again
        mov dword [buffer], "disk"
        mov dword [packet.sector], 5
        mov word [packet.count], 1
        mov si, packet
        disk 0x43
        mov dword [buffer], 0
        mov bx, buffer
        mov cx, 0x0006
        xor dh, dh
        mov al, 1
        disk 0x02
        cmp dword [buffer], "disk"
        jne fail

        step 5 ; its size
        mov word [buffer], 0x1A
        mov si, buffer
        disk 0x48
        cmp dword [buffer + 16], SECTORS
        jne fail
        cmp word [buffer + 24], 512
        jne fail

        step 6 ; what is not there
        mov dword [packet.sector], SECTORS - 1
        mov word [packet.count], 2
        mov si, packet
        mov ah, 0x42
        mov dl, 0x80
        int 0x13
        jnc fail
        cmp ah, 4
        jne fail
        cmp word [packet.count], 1
        jne fail
        mov ah, 0x08
        mov dl, 0x81
        int 0x13
        jnc fail
        step 0
fail:   mov ah, 0x4C
        mov al, [current]
        int 0x21

packet: db 16, 0
.count  dw 2
        dw buffer
.segment dw 0
.sector dq 3000
current db 0
buffer  times 1024 db 0
