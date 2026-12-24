; DOS test program, an .EXE of two segments: files, directories, memory, child programs, x87 errors, timer and keyboard
; nasm -f bin -o DOSTEST.EXE dostest.asm; the same source with -DCHILD is the CHILD.COM it runs
; Copyright (C) 2026 René Rebe <rene@exactco.de>
; SPDX-License-Identifier: GPL-2.0-only

bits 16
cpu 8086

%ifdef CHILD
org 0x100
        mov al, [0x80]                  ; exits with the length of its command line
        mov ah, 0x4C
        int 0x21
%else

%define PARAS(n) (((n) + 15) >> 4)
%define HEADER 32

section .text vstart=0
header:
        db 'MZ'
        dw (HEADER + total) % 512, (HEADER + total + 511) / 512
        dw 1, HEADER / 16               ; relocations, paragraphs of the header
        dw 0x100, 0xFFFF                ; it may have all memory
        dw PARAS(total), 0x400          ; SS:SP
        dw 0, 0, 0                      ; checksum, IP, CS
        dw 0x1C, 0                      ; the table of relocations
        dw data_segment - code + 1, 0
        times HEADER - ($ - header) db 0

code:
%define OFF(x) (x - code)
start:
        mov [cs:OFF(psp)], es
data_segment:
        mov ax, (code_end - code) / 16  ; the loader adds the segment of the program
        mov ds, ax

        mov bx, PARAS(total) + 0x50     ; the program and its stack
        mov cx, ss
        mov ax, es
        sub cx, ax
        add cx, 0x41
        mov bx, cx
        mov ah, 0x4A
        int 0x21
        jc fail
        mov ah, 0x48                    ; more than there is
        mov bx, 0xFFFF
        int 0x21
        jnc fail
        mov ah, 0x48
        int 0x21                        ; all of it
        jc fail
        mov es, ax
        mov ah, 0x49
        int 0x21
        jc fail
        mov dx, ok_memory
        call print

        mov ah, 0x3C                    ; 5000 bytes to a file and back
        xor cx, cx
        mov dx, name
        int 0x21
        jc fail
        mov bx, ax
        mov cx, 5000
        mov di, buffer
        mov ax, ds
        mov es, ax
fill:   mov ax, cx
        stosb
        loop fill
        mov ah, 0x40
        mov cx, 5000
        mov dx, buffer
        int 0x21
        jc fail
        cmp ax, 5000
        jne fail
        mov ax, 0x4200
        xor cx, cx
        mov dx, 1000
        int 0x21
        jc fail
        mov ah, 0x3F
        mov cx, 5000
        mov dx, buffer
        int 0x21
        jc fail
        cmp ax, 4000
        jne fail
        cmp byte [buffer], 4000 & 0xFF
        jne fail
        mov ax, 0x4202
        xor cx, cx
        xor dx, dx
        int 0x21
        cmp ax, 5000
        jne fail
        mov ah, 0x3E
        int 0x21
        jc fail
        mov ah, 0x3E                    ; it is closed
        int 0x21
        jnc fail
        mov dx, ok_files
        call print

        mov ah, 0x39                    ; a directory with the file under another name
        mov dx, directory
        int 0x21
        jc fail
        mov ah, 0x56
        mov dx, name
        mov di, moved
        int 0x21
        jc fail
        mov ah, 0x3B
        mov dx, directory
        int 0x21
        jc fail
        mov ah, 0x47
        xor dl, dl
        mov si, buffer
        int 0x21
        cmp word [buffer], 'SU'
        jne fail
        mov ah, 0x1A
        mov dx, buffer
        int 0x21
        mov ah, 0x4E
        mov cx, 0
        mov dx, pattern
        int 0x21
        jc fail
        cmp word [buffer + 30], 'MO'
        jne fail
        cmp word [buffer + 26], 5000
        jne fail
        mov ah, 0x4F
        int 0x21
        jnc fail
        mov ah, 0x41
        mov dx, buffer + 30
        int 0x21
        jc fail
        mov ah, 0x3B
        mov dx, up
        int 0x21
        jc fail
        mov ah, 0x3A
        mov dx, directory
        int 0x21
        jc fail
        mov ah, 0x3D
        mov al, 0
        mov dx, moved
        int 0x21
        jnc fail
        cmp ax, 3                       ; path not found
        jne fail
        mov dx, ok_directories
        call print

        mov [block + 4], ds             ; a child
        mov ax, 0x4B00
        mov dx, child
        mov bx, block
        int 0x21
        jc fail
        mov ah, 0x4D
        int 0x21
        cmp ax, 5
        jne fail
        mov dx, ok_child
        call print

        push sp                         ; the flags of a 386
        pop ax
        cmp ax, sp
        jne flags_done                  ; it is older
cpu 386
        pushfd
        pop eax
        mov ecx, eax
        xor eax, 1 | 0x400
        push eax
        popfd
        pushfd
        pop eax
        xor eax, ecx
        push ecx
        popfd
        cmp eax, 1 | 0x400
        jne fail
        pushfd
        push dword 0
        mov [esp], cs
        push dword OFF(flags_done)
        iretd
cpu 8086
        jmp fail
flags_done:
        mov dx, ok_flags
        call print

        push ds                         ; single steps, also of what the monitor carries out
        mov ax, cs
        mov ds, ax
        mov ax, 0x2501
        mov dx, OFF(step_irq)
        int 0x21
        pop ds
        pushf
        pop bx
        or bh, 1
        push bx
        popf
        mov cx, bx
        cli
        in al, 0x61
        pushf
        pop bx
        and bh, 0xFE
        push bx
        popf
        cmp byte [cs:OFF(steps)], 8     ; of the last one, too, which clears the flag
        jne fail
        sti

        xor ax, ax                      ; 4 ticks of the timer
        mov es, ax
        mov bx, [es:0x46C]
wait_:  hlt
        mov ax, [es:0x46C]
        sub ax, bx
        cmp ax, 4
        jb wait_
        mov al, 0xB4                    ; a control word stops channel 2 where it is
        out 0x43, al
        mov al, 0xFF
        out 0x42, al
        out 0x42, al
        in al, 0x61
        or al, 1
        out 0x61, al
        mov cx, 64                      ; about 1 ms, by the refresh bit
refresh: in al, 0x61
        and al, 0x10
        cmp al, ah
        je refresh
        mov ah, al
        loop refresh
        mov al, 0xB4
        out 0x43, al
        in al, 0x42
        mov ah, al
        in al, 0x42
        cmp al, 0xFF
        je fail
        xchg al, ah
        mov bx, ax
        hlt
        in al, 0x42
        cmp al, bl
        jne fail
        in al, 0x42
        cmp al, bh
        jne fail
        mov dx, ok_timer
        call print

        push ds                         ; an x87 error by IRQ 13
        mov ax, cs
        mov ds, ax
        mov ax, 0x2575
        mov dx, OFF(fpu_irq)
        int 0x21
        pop ds
        fninit
        fldcw [divide]
        fld1
        fldz
        fdivp st1, st0
        fwait
        cmp byte [cs:OFF(fpu_irqs)], 1
        jne fail
        mov dx, ok_fpu
        call print

        mov ah, 0x00                    ; a key by the BIOS, then a line by DOS
        int 0x16
        cmp ax, 0x1E61                  ; a
        jne fail
        mov ah, 0x3F
        xor bx, bx
        mov cx, 100
        mov dx, buffer
        int 0x21
        jc fail
        mov cx, ax
        mov bx, 1
        mov ah, 0x40
        int 0x21
        mov dx, ok_keyboard
        call print
        mov ax, 0x4C2A
        int 0x21

fail:   push ax
        mov dx, failed
        call print
        pop ax
        mov ax, 0x4C01
        int 0x21
print:  mov ah, 9
        int 0x21
        ret
fpu_irq:
        push ax
        inc byte [cs:OFF(fpu_irqs)]
        out 0xF0, al
        fnclex
        mov al, 0x20
        out 0xA0, al
        out 0x20, al
        pop ax
        iret
fpu_irqs: db 0
step_irq:
        inc byte [cs:OFF(steps)]
        iret
steps:  db 0
psp:    dw 0
        align 16, db 0
code_end:

section .data vstart=0 follows=.text
name:           db 'Test.txt', 0
directory:      db 'c:\sub', 0
moved:          db 'SUB\moved.dat', 0
pattern:        db '*.D?T', 0
up:             db '..', 0
child:          db 'CHILD.COM', 0
tail:           db 5, ' four', 13
block:          dw 0, tail, 0, 0, 0, 0, 0
ok_memory:      db 'dos: memory ok', 13, 10, '$'
ok_files:       db 'dos: files ok', 13, 10, '$'
ok_directories: db 'dos: directories ok', 13, 10, '$'
ok_child:       db 'dos: child ok', 13, 10, '$'
ok_flags:       db 'dos: flags ok', 13, 10, '$'
ok_timer:       db 'dos: timer ok', 13, 10, '$'
ok_fpu:         db 'dos: x87 ok', 13, 10, '$'
divide:         dw 0x37B
ok_keyboard:    db 'dos: keyboard ok', 13, 10, '$'
failed:         db 'dos: FAILED', 13, 10, '$'
buffer:         times 5000 db 0
data_end:
total equ (code_end - code) + (data_end - name)
%endif
