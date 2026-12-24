; Test of vrtl's file control blocks and long file names: the exit status is the step that failed or 0.
; Copyright (C) 2026 René Rebe <rene@exactco.de>
; SPDX-License-Identifier: GPL-2.0-only
; nasm -f bin -o NAMETEST.COM nametest.asm

cpu 386
org 0x100

%macro step 1
        mov byte [current], %1
%endmacro
%macro fcbcall 2 ; AH, the result in AL
        mov ah, %1
        mov dx, fcb
        int 0x21
        cmp al, %2
        jne fail
%endmacro
%macro long 1 ; AX; fails with the carry
        mov ax, %1
        stc
        int 0x21
        jc fail
%endmacro

        mov ah, 0x1A
        mov dx, records
        int 0x21

        step 1 ; a file of three records of 16 bytes
        fcbcall 0x16, 0
        mov word [fcb + 0x0E], 16
        mov cx, 3
.write: push cx
        fcbcall 0x15, 0
        add dx, 16
        add word [dta], 16
        mov ah, 0x1A
        mov dx, [dta]
        int 0x21
        pop cx
        loop .write
        cmp dword [fcb + 0x10], 48
        jne fail
        fcbcall 0x10, 0

        step 2 ; its size in records
        mov dword [fcb + 0x21], 0
        fcbcall 0x23, 0
        cmp word [fcb + 0x21], 3
        jne fail

        step 3 ; records at any place, and the end
        mov ah, 0x1A
        mov dx, buffer
        int 0x21
        fcbcall 0x0F, 0
        mov word [fcb + 0x0E], 16
        mov dword [fcb + 0x21], 1
        fcbcall 0x21, 0
        cmp dword [buffer], "seco"
        jne fail
        mov cx, 5
        mov ah, 0x27
        mov dx, fcb
        int 0x21
        cmp al, 1 ; the end came first
        jne fail
        cmp cx, 2
        jne fail
        cmp dword [buffer + 16], "thir"
        jne fail
        cmp word [fcb + 0x21], 3
        jne fail
        fcbcall 0x14, 1
        fcbcall 0x10, 0

        step 4 ; found by a pattern
        mov dword [fcb + 4], "????"
        fcbcall 0x11, 0
        cmp dword [buffer + 1], "FCBT"
        jne fail
        cmp dword [buffer + 1 + 0x1C], 48
        jne fail
        fcbcall 0x12, 0xFF

        step 5 ; a new name for all that the pattern has, then none of them is left
        mov dword [fcb + 0x11], "NEW?"
        mov dword [fcb + 0x15], "????"
        mov dword [fcb + 0x19], "???" | 0x20 << 24
        fcbcall 0x17, 0
        fcbcall 0x11, 0xFF
        mov dword [fcb + 1], "NEWT"
        mov dword [fcb + 5], "EST "
        fcbcall 0x11, 0
        fcbcall 0x13, 0
        fcbcall 0x13, 0xFF

        step 6 ; long names are there
        mov dx, root
        mov di, buffer
        mov cx, 32
        long 0x71A0
        test bx, 0x4000
        jz fail
        cmp cx, 255
        jne fail

        step 7 ; a file with one
        mov si, long_name
        mov bx, 2
        xor cx, cx
        mov dx, 0x12
        long 0x716C
        mov bx, ax
        mov ah, 0x40
        mov cx, 5
        mov dx, records
        int 0x21
        mov ah, 0x3E
        int 0x21

        step 8 ; found with both of its names
        mov dx, long_pattern
        mov di, buffer
        mov cx, 0
        mov si, 1
        long 0x714E
        mov bx, ax
        cmp dword [buffer + 0x2C], "A lo"
        jne fail
        cmp dword [buffer + 0x2C + 12], "name"
        jne fail
        cmp dword [buffer + 0x20], 5 ; its size
        jne fail
        cmp byte [buffer + 0x130 + 6], '~'
        jne fail
        mov di, buffer
        mov ax, 0x714F
        stc
        int 0x21
        jnc fail
        long 0x71A1

        step 9 ; DOS opens it by the short one
        mov ax, 0x3D00
        mov dx, buffer + 0x130
        int 0x21
        jc fail
        mov bx, ax
        mov ah, 0x3F
        mov cx, 16
        mov dx, buffer
        int 0x21
        cmp ax, 5
        jne fail
        cmp dword [buffer], "firs"
        jne fail
        mov ah, 0x3E
        int 0x21

        step 10 ; another name, then gone
        mov dx, long_name
        mov di, other_name
        long 0x7156
        mov dx, other_name
        xor si, si
        long 0x7141
        mov dx, long_pattern
        mov di, buffer
        xor cx, cx
        mov si, 1
        mov ax, 0x714E
        stc
        int 0x21
        jnc fail
        step 0
fail:   mov ah, 0x4C
        mov al, [current]
        int 0x21

fcb     db 0, "FCBTEST DAT"
        times 25 db 0
records db "first record 16b", "second record 16", "third record 16b"
dta     dw records
root    db "C:\", 0
long_name db "A long file name.text", 0
long_pattern db "a LONG*", 0
other_name db "Another name, with a comma.txt", 0
current db 0
buffer  times 400 db 0
