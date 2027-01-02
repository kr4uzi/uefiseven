;------------------------------------------------------------------------------
; @file
; Provide the firmware's linear mode to the Windows 7 VGA driver, and standard
; VGA mode 12h for its stop screen or if the linear mode cannot be described.
;
; Adapted from VbeShim.asm from the Qemu project.
;
; Copyright (c) 2020, Seungjoo Kim
; Copyright (c) 2016, Dawid Ciecierski
; Copyright (c) 2014, Red Hat, Inc.
; Copyright (c) 2013 - 2014, Intel Corporation. All rights reserved.<BR>
;
; This program and the accompanying materials are licensed and made available
; under the terms and conditions of the BSD License which accompanies this
; distribution.  The full text of the license may be found at
; http://opensource.org/licenses/bsd-license.php
;
; THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS, WITHOUT
; WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.
;
;------------------------------------------------------------------------------

; Assemble with -DDEBUG to trace every call on COM1 (115200 8N1).
%macro DebugLog 1
%ifdef DEBUG
  push       si
  mov        si, %1
  call       SerialPrint
  pop        si
%endif
%endmacro

BITS 16
ORG 0

; The current video mode of the BIOS data area, 0040:0049. It is the only
; memory this handler writes besides the caller's buffers. The image itself
; is never modified, so it also works from the read-only video ROM area.
%define BDA_SEGMENT     0x40
%define BDA_VIDEO_MODE  0x49

; The record in which the EFI application describes the display. The layout
; is shared with VBE_RECORD in UefiSeven.h. All 16 bytes add up to RECORD_SUM.
%define RECORD_WIDTH         0
%define RECORD_HEIGHT        2
%define RECORD_SCAN_LINE     4              ; bytes per scan line
%define RECORD_FRAMEBUFFER   6              ; physical address, 32 bits
%define RECORD_VIDEO_MEMORY  10             ; in units of 64 KiB
%define RECORD_FLAGS         12
%define RECORD_SIZE          16
%define RECORD_SUM           0x5a
%define RECORD_MODE          0x01           ; the linear mode is offered
%define RECORD_BGR           0x02           ; blue is the lowest byte of a pixel
%define RECORD_VGA           0x04           ; the card's VGA registers can be reached

; Fields of the VBE controller and mode blocks that come from the record.
%define INFO_MODE_LIST       0x0e
%define INFO_VIDEO_MEMORY    0x12
%define MODE_SCAN_LINE       0x10
%define MODE_WIDTH           0x12
%define MODE_HEIGHT          0x14
%define MODE_RED_POSITION    0x20
%define MODE_BLUE_POSITION   0x24
%define MODE_FRAMEBUFFER     0x28
%define MODE_LINEAR          0x32           ; scan line, then masks as from 0x1f
%define MODE_LINEAR_RED      0x37
%define MODE_LINEAR_BLUE     0x3b


; The EFI application fills both blocks when it installs the handler. The
; controller block lists no mode and the mode block has no geometry.
VbeInfo:
TIMES 256 nop


VbeModeInfo:
TIMES 256 nop


; The record, and the pointer through which the handler reads it. The EFI
; application writes the record for the last time when boot services end. The
; video ROM area is write-protected by then. A handler there is pointed to
; 0040:00F0 instead and the bytes here stay zero. The offsets up to the entry
; are shared with UefiSeven.h.
Record:
TIMES RECORD_SIZE db 0
RecordPointer:
dw 0, 0                   ; offset, segment


InterruptHandlerEntry:
  ; http://wiki.osdev.org/BIOS#Common_functions
  ; BP holds the record's flags until Leave. DS is the BIOS data area unless
  ; a function loads the record pointer. SI is free and strings move upwards.
  push       ds
  push       si
  push       bp
  push       BDA_SEGMENT
  pop        ds
  cld
  DebugLog   StrEntry
  call       LoadRecord

  cmp        ah, 0x00
  je         SetLegacyMode
  ; Other BIOS video services have no common error convention, so leave
  ; the caller's registers alone.
  cmp        ah, 0x4f
  jne        Return

  cmp        al, 0x00
  je         GetInfo
  cmp        al, 0x03
  je         GetMode
  cmp        al, 0x15
  je         ReadEdid
  ; Without the linear mode, no mode can be queried or set.
  test       bp, RECORD_MODE
  jz         Unsupported
  cmp        al, 0x01
  je         GetModeInfo
  cmp        al, 0x02
  je         SetMode
  jmp        Unsupported


GetInfo:
  ; Function 00: Return Controller Information
  ; Inputs:
  ;   ES:DI = pointer to VESA_BIOS_EXTENSIONS_INFORMATION_BLOCK buffer
  ; Notes:
  ;   A caller presets the signature 'VBE2' to announce a 512 byte buffer.
  ;   Every string and the mode list are far pointers into this handler, so
  ;   the 256 bytes that any caller provides hold the complete answer and
  ;   the optional OemData half is left untouched.
  DebugLog   StrGetInfo

  mov        si, VbeInfo
  mov        ax, 256
  call       CopyOut
  jc         Unsupported
  ; The list pointer of the image names the terminator that follows the one
  ; mode number. Stepping back to the number offers the mode.
  test       bp, RECORD_MODE
  jz         Success
  sub        word [es:di + INFO_MODE_LIST], 2
  lds        si, [cs:RecordPointer]
  mov        ax, [si + RECORD_VIDEO_MEMORY]
  mov        [es:di + INFO_VIDEO_MEMORY], ax
  jmp        Success


GetModeInfo:
  ; Function 01: Return Mode Information
  ; Inputs:
  ;   CX    = mode number
  ;   ES:DI = pointer to VESA_BIOS_EXTENSIONS_MODE_INFORMATION_BLOCK buffer
  DebugLog   StrGetModeInfo

  cmp        cx, 0x00f1
  je         .known
  cmp        cx, 0x40f1   ; callers may include the linear framebuffer bit
  jne        Unsupported
.known:
  mov        si, VbeModeInfo
  mov        ax, 256
  call       CopyOut
  jc         Unsupported
  ; Complete the caller's copy with the geometry of the record.
  lds        si, [cs:RecordPointer]
  mov        ax, [si + RECORD_WIDTH]
  mov        [es:di + MODE_WIDTH], ax
  mov        ax, [si + RECORD_HEIGHT]
  mov        [es:di + MODE_HEIGHT], ax
  mov        ax, [si + RECORD_SCAN_LINE]
  mov        [es:di + MODE_SCAN_LINE], ax
  mov        [es:di + MODE_LINEAR], ax
  mov        ax, [si + RECORD_FRAMEBUFFER]
  mov        [es:di + MODE_FRAMEBUFFER], ax
  mov        ax, [si + RECORD_FRAMEBUFFER + 2]
  mov        [es:di + MODE_FRAMEBUFFER + 2], ax
  mov        ax, 0x1000   ; AL = red position, AH = blue position
  test       bp, RECORD_BGR
  jz         .masks
  xchg       al, ah
.masks:
  ; Legacy clients may use the original direct-color fields for linear modes.
  mov        [es:di + MODE_RED_POSITION], al
  mov        [es:di + MODE_BLUE_POSITION], ah
  mov        [es:di + MODE_LINEAR_RED], al
  mov        [es:di + MODE_LINEAR_BLUE], ah
  jmp        Success


CopyOut:
  ; Copy AX bytes from CS:SI to the caller's ES:DI.
  ; Outputs:
  ;   CF    = set if the block does not fit. Nothing is written then.
  push       cx
  push       dx
  mov        cx, ax
  dec        ax
  add        ax, di       ; final byte must fit the segment
  jc         .done
  shr        ax, 4
  mov        dx, es
  add        ax, dx       ; and must not wrap the real mode address space
  jc         .done
  push       di
  db         0x2E         ; CS override as a byte: NASM 2 and 3 order it
  rep movsb               ; differently against REP. Leaves CF clear.
  pop        di
.done:
  pop        dx
  pop        cx
  ret


SetMode:
  ; Function 02: Set Mode
  ; Inputs:
  ;   BX    = desired mode to set
  ;           bits 0-8 mode number, bit 11 caller's CRTC timings,
  ;           bit 14 linear framebuffer, bit 15 keep display memory,
  ;           other bits reserved and zero
  DebugLog   StrSetMode

  ; Only the mode already configured by the EFI application is available.
  ; It has no windowed model and its timings belong to the firmware, so
  ; bit 14 is required and bit 11 fails. Bit 15 is the caller's choice.
  mov        ax, bx
  and        ax, 0x7fff
  cmp        ax, 0x40f1
  jne        Unsupported
  ; Standard VGA registers cannot bring the firmware's linear mode back.
  call       IsPlanar
  je         Unsupported
  jmp        Success


GetMode:
  ; Function 03: Return Current Mode
  ; Outputs:
  ;   BX    = current mode
  DebugLog   StrGetMode

  call       IsPlanar
  je         .planar
  ; Without a mode, the firmware's display mode has no VBE number.
  test       bp, RECORD_MODE
  jz         Unsupported
  mov        bx, 0x40f1
  jmp        Success
.planar:
  mov        bx, 0x12
  jmp        Success


IsPlanar:
  ; Outputs:
  ;   ZF    = set if SetLegacyMode has switched the display to mode 12h
  mov        si, bp
  not        si
  test       si, RECORD_VGA
  jnz        .done
  cmp        byte [BDA_VIDEO_MODE], 0x12
.done:
  ret


LoadRecord:
  ; Outputs:
  ;   BP    = flags of the record, or zero if its bytes do not add up. The
  ;           handler then offers no mode and leaves mode 12h alone.
  ;           Only the low byte holds flags.
  push       ax
  push       cx
  push       ds
  lds        si, [cs:RecordPointer]
  mov        cx, RECORD_SIZE
  mov        ah, RECORD_SUM
.sum:
  lodsb
  sub        ah, al
  loop       .sum         ; keeps ZF of the last subtraction
  mov        bp, [si + RECORD_FLAGS - RECORD_SIZE]
  pop        ds
  jz         .done
  xor        bp, bp
  DebugLog   StrDamagedRecord
.done:
  pop        cx
  pop        ax
  ret


ReadEdid:
  ; VBE/DDC 4F15h. Only the selected GOP's cached base block is available.
  ; It describes the monitor and does not depend on the mode list.
  ; Inputs:
  ;   BL    = 0 report capabilities, 1 read EDID
  ;   CX    = controller, DX = EDID block number
  ;   ES:DI = pointer to a 128 byte buffer (BL = 1)
  DebugLog   StrReadEdid

  test       cx, cx       ; controller zero
  jnz        Unsupported
  cmp        bl, 1
  ja         Unsupported

  ; An absent block is all zeroes and would pass a checksum alone.
  cmp        word [cs:EdidBlock], 0xff00
  jne        Unsupported
  cmp        word [cs:EdidBlock + 2], 0xffff
  jne        Unsupported
  cmp        word [cs:EdidBlock + 4], 0xffff
  jne        Unsupported
  cmp        word [cs:EdidBlock + 6], 0x00ff
  jne        Unsupported
  mov        si, EdidBlock
  mov        cx, 128
  xor        al, al
.checksum:
  add        al, [cs:si]
  inc        si
  loop       .checksum    ; restores CX to zero
  test       al, al
  jnz        Unsupported

  test       bl, bl
  jnz        .read
  mov        bx, 0x0102   ; DDC2, no blanking, one second rounded up
  jmp        Success

.read:
  test       dx, dx       ; no extension blocks
  jnz        Unsupported
  mov        ax, es
  or         ax, di
  jz         Unsupported  ; null destination
  mov        si, EdidBlock
  mov        ax, 128
  call       CopyOut
  jc         Unsupported
  jmp        Success


SetLegacyMode:
  ; Inputs:
  ;   AL    = video mode
  ; Outputs:
  ;   AL    = video mode flag (20h for mode > 7, 30h for 0-5,7 and 3Fh for 6)
  ; Notes:
  ;   Windows asks for mode 12h (640x480, four planes) to draw a stop
  ;   screen, or at its start if there is no linear mode. It is programmed
  ;   if the VGA registers can be reached. There is no way back.
  ;   Text mode 03h is part of every start between two calls of SetMode. It
  ;   is acknowledged and must not touch the display.
  ;   Any other mode returns with AX as passed.
  DebugLog   StrSetLegacyMode

  cmp        al, 0x03
  je         .text
  cmp        al, 0x12
  jne        Return
  mov        al, 0x20
  test       bp, RECORD_VGA
  jz         Return

  pusha
  push       cs
  pop        ds

  ; Only registers of the original IBM VGA are written. BOOTVID then
  ; loads the palette and draws at A000:0000, 80 bytes per scanline.
  mov        dx, 0x3c2    ; miscellaneous output: 25 MHz, 480 lines
  mov        al, 0xe3
  out        dx, al
  mov        si, Mode12Registers
  mov        dx, 0x3c4    ; sequencer
  mov        cx, 5
  call       .indexed
  mov        dx, 0x3d4    ; CRTC
  mov        ax, 0x0e11   ; clear the write protection of registers 0-7
  out        dx, ax
  mov        cx, 25
  call       .indexed
  mov        dx, 0x3ce    ; graphics controller
  mov        cx, 9
  call       .indexed

  ; The attribute controller takes index and data on one port. Reading
  ; input status 1 makes the next write an index.
  mov        dx, 0x3da
  in         al, dx
  mov        dx, 0x3c0
  mov        cx, 5
  mov        bl, 0x10
.attribute:
  mov        al, bl
  out        dx, al
  lodsb
  out        dx, al
  inc        bl
  loop       .attribute
  mov        al, 0x20     ; show the picture again
  out        dx, al

  push       BDA_SEGMENT
  pop        ds
  mov        byte [BDA_VIDEO_MODE], 0x12

  popa
  jmp        Return

.text:
  mov        al, 0x30
  jmp        Return

.indexed:
  ; Write CX values from DS:SI to registers 0, 1, ... of the index/data
  ; port pair at DX.
  xor        bx, bx
.next:
  lodsb
  mov        ah, al
  mov        al, bl
  out        dx, ax
  inc        bx
  loop       .next
  ret

Mode12Registers:
  ; Sequencer 00h-04h
  db 0x03, 0x01, 0x0f, 0x00, 0x06
  ; CRTC 00h-18h
  db 0x5f, 0x4f, 0x50, 0x82, 0x54, 0x80, 0x0b, 0x3e
  db 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
  db 0xea, 0x8c, 0xdf, 0x28, 0x00, 0xe7, 0x04, 0xe3, 0xff
  ; Graphics controller 00h-08h
  db 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0f, 0xff
  ; Attribute controller 10h-14h
  db 0x01, 0x00, 0x0f, 0x00, 0x00


Success:
  mov        ax, 0x004f
  DebugLog   StrSuccess
  jmp        Leave


Unsupported:
  mov        ax, 0x014f
  DebugLog   StrUnsupported
  jmp        Leave


Return:
  DebugLog   StrReturn
  ; fall through

Leave:
  pop        bp
  pop        si
  pop        ds
  iret


%ifdef DEBUG
SerialPrint:
  ; Print the string at CS:SI. The UART is set up again on every call
  ; because nothing else owns it once the firmware is gone.
  pusha
  push       ds
  push       cs
  pop        ds
  mov        di, si
  mov        si, .setup
  mov        cx, (.setupEnd - .setup) / 2
.program:
  lodsw                   ; AL = register, AH = value
  mov        dx, 0x3f8
  add        dl, al
  mov        al, ah
  out        dx, al
  loop       .program
  mov        si, di
.next:
  mov        cx, 0xffff   ; a missing or busy UART must not block boot
  mov        dx, 0x3f8 + 5
.wait:
  in         al, dx
  test       al, 0x20     ; transmit holding register empty
  loopz      .wait
  jz         .done
  lodsb
  test       al, al
  jz         .done
  mov        dx, 0x3f8
  out        dx, al
  jmp        .next
.done:
  pop        ds
  popa
  ret

.setup:
  db 1, 0x00              ; no interrupts
  db 3, 0x80              ; divisor latch
  db 0, 0x01              ; 115200 baud
  db 1, 0x00
  db 3, 0x03              ; 8 bits, no parity, one stop bit
  db 2, 0xc7              ; enable and clear FIFOs, 14 byte threshold
  db 4, 0x0b              ; DTR, RTS and OUT2
.setupEnd:

StrEntry:          db 'InterruptHandlerEntry', 0x0a, 0
StrGetInfo:        db 'GetInfo', 0x0a, 0
StrGetModeInfo:    db 'GetModeInfo', 0x0a, 0
StrSetMode:        db 'SetMode', 0x0a, 0
StrGetMode:        db 'GetMode', 0x0a, 0
StrReadEdid:       db 'ReadEdid', 0x0a, 0
StrSetLegacyMode:  db 'SetLegacyMode', 0x0a, 0
StrSuccess:        db 'Success', 0x0a, 0
StrUnsupported:    db 'Unsupported', 0x0a, 0
StrReturn:         db 'Return', 0x0a, 0
StrDamagedRecord:  db 'DamagedRecord', 0x0a, 0
%endif

; The EFI application fills the EDID at the end of both release and debug
; images. It does not belong to a public VBE table.
EdidBlock:
times 128 db 0
