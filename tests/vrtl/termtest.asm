; Test of vrtl's text screen on the terminal: cells written into the video memory and by DOS, until a key
; Copyright (C) 2026 René Rebe <rene@exactco.de>
; SPDX-License-Identifier: GPL-2.0-only
; nasm -f bin -o TERMTEST.COM termtest.asm

cpu 8086
org 0x100

        mov ax, 0xB800
        mov es, ax
        mov word [es:0], 0x0EC9                 ; a yellow corner of a double line
        mov word [es:(2 * 80 + 5) * 2], 0x1F48  ; "Hi", white on blue
        mov word [es:(2 * 80 + 6) * 2], 0x1F69
        mov word [es:(24 * 80 + 79) * 2], 0x4F5A ; the last cell
        mov ah, 2
        xor bh, bh
        mov dx, 0x0307
        int 0x10
        mov ah, 9
        mov dx, text
        int 0x21
        xor ah, ah
        int 0x16
        mov ax, 0x4C00
        int 0x21

text    db "ok$"
