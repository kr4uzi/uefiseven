;------------------------------------------------------------------------------
; @file
; Provide the firmware's linear mode to the Windows 7 VGA driver.
; On request it can also program standard VGA mode 12h for stop screens.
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

; Values of VgaState, shared with UefiSeven.c. The EFI application stores
; VGA_AVAILABLE only after checking that legacy VGA ports are routed and
; that this image is in writable RAM.
%define VGA_OFF        0     ; never touch VGA ports
%define VGA_AVAILABLE  1     ; mode 12h may be programmed
%define VGA_PLANAR     2     ; mode 12h is active, linear mode is gone


VbeInfo:
TIMES 256 nop             ; this will be filled in by the efi shim


VbeModeInfo:
TIMES 256 nop             ; this will be filled in by the efi shim


InterruptHandlerEntry:
  ; http://wiki.osdev.org/BIOS#Common_functions
  DebugLog   StrEntry

  cmp        ah, 0x00
  je         SetLegacyMode
  ; Other BIOS video services have no common error convention, so leave
  ; the caller's registers alone.
  cmp        ah, 0x4f
  jne        Return

  ; The EFI handoff withdraws VBE if the final GOP surface is unusable.
  test       byte [cs:VbeModeInfo], 1
  jz         Unsupported
  cmp        al, 0x00
  je         GetInfo
  cmp        al, 0x01
  je         GetModeInfo
  cmp        al, 0x02
  je         SetMode
  cmp        al, 0x03
  je         GetMode
  cmp        al, 0x15
  je         ReadEdid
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

  push       si
  mov        si, VbeInfo
  mov        ax, 256
  jmp        CopyOut


GetModeInfo:
  ; Function 01: Return Mode Information
  ; Inputs:
  ;   CX    = mode number
  ;   ES:DI = pointer to VESA_BIOS_EXTENSIONS_MODE_INFORMATION_BLOCK buffer
  DebugLog   StrGetModeInfo

  ; Validate before saving registers. Both exits use the original IRET frame.
  cmp        cx, 0x00f1
  je         .known
  cmp        cx, 0x40f1   ; callers may include the linear framebuffer bit
  jne        Unsupported
.known:
  push       si
  mov        si, VbeModeInfo
  mov        ax, 256
  ; fall through

CopyOut:
  ; Copy AX bytes from CS:SI to the caller's ES:DI and return the status.
  ; The caller's SI is on the stack. A block that does not fit is not written.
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
  cld
  rep cs movsb            ; leaves CF clear
  pop        di
.done:
  pop        dx
  pop        cx
  pop        si
  jc         Unsupported
  jmp        Success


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
  cmp        byte [cs:VgaState], VGA_PLANAR
  je         Unsupported
  jmp        Success


GetMode:
  ; Function 03: Return Current Mode
  ; Outputs:
  ;   BX    = current mode
  DebugLog   StrGetMode

  mov        bx, 0x40f1
  cmp        byte [cs:VgaState], VGA_PLANAR
  jne        Success
  mov        bx, 0x12
  jmp        Success


ReadEdid:
  ; VBE/DDC 4F15h. Only the selected GOP's cached base block is available.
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
  push       si
  mov        si, EdidBlock
  mov        cx, 128
  xor        al, al
.checksum:
  add        al, [cs:si]
  inc        si
  loop       .checksum    ; restores CX to zero
  pop        si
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
  push       si
  mov        si, EdidBlock
  mov        ax, 128
  jmp        CopyOut


SetLegacyMode:
  ; Inputs:
  ;   AL    = video mode
  ; Outputs:
  ;   AL    = video mode flag (20h for mode > 7, 30h for 0-5,7 and 3Fh for 6)
  ; Notes:
  ;   Windows asks for mode 12h (640x480, four planes) to draw a stop
  ;   screen and for text mode 03h, which is acknowledged without changes.
  ;   Any other mode returns with AX as passed.
  DebugLog   StrSetLegacyMode

  cmp        al, 0x03
  je         .text
  cmp        al, 0x12
  jne        Return
  mov        al, 0x20
  cmp        byte [cs:VgaState], VGA_OFF
  je         Return

  pusha
  push       ds
  push       cs
  pop        ds
  cld
  mov        byte [VgaState], VGA_PLANAR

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

  pop        ds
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
  iret


Unsupported:
  mov        ax, 0x014f
  DebugLog   StrUnsupported
  iret


Return:
  DebugLog   StrReturn
  iret


%ifdef DEBUG
SerialPrint:
  ; Print the string at CS:SI. The UART is set up again on every call
  ; because nothing else owns it once the firmware is gone.
  pusha
  push       ds
  push       cs
  pop        ds
  cld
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
%endif

; The EFI application fills the private VGA state and EDID at the end of
; both release and debug images. Neither belongs to a public VBE table.
VgaState:
db VGA_OFF
EdidBlock:
times 128 db 0
