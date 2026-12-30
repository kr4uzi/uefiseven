;------------------------------------------------------------------------------
; @file
; Provide the firmware's linear mode to the Windows 7 VGA driver.
; Selected VGA adapters can also switch to planar mode for stop screens.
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

; Uncomment the following to enable serial console output on COM1
;%define DEBUG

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

; Private byte shared with SelectVgaBackend. Zero leaves the ports alone.
%define VGA_DISPI     1
%define VGA_STANDARD  2
%define VGA_CL5446    3
%define VGA_PLANAR    0x80   ; terminal switch on adapters without VBE restore


VbeInfo:
TIMES 256 nop             ; this will be filled in by the efi shim


VbeModeInfo:
TIMES 256 nop             ; this will be filled in by the efi shim


InterruptHandlerEntry:
  ; Main entry point for the interrupt handler
  ; http://wiki.osdev.org/BIOS#Common_functions

  DebugLog   StrInterruptHandlerEntry

  ; The EFI handoff withdraws VBE if the final GOP surface is unusable.
  cmp        ah, 0x4f
  jne        .dispatch
  test       byte [cs:VbeModeInfo], 1
  jz         Unsupported
.dispatch:
  cmp        ax, 0x4f00
  je         GetInfo

  cmp        ax, 0x4f01
  je         GetModeInfo

  cmp        ax, 0x4f02
  je         SetMode

  cmp        ax, 0x4f03
  je         GetMode

  cmp        ax, 0x4f10
  je         GetPmCapabilities

  cmp        ax, 0x4f15
  je         ReadEdid

  cmp        ah, 0x00
  je         SetModeLegacy

  DebugLog   StrUnknownFunction

  ; An unknown VBE call must fail. Other BIOS video services have
  ; no common error convention, so leave the caller's registers alone.
  cmp        ah, 0x4f
  je         Unsupported
  iret


GetInfo:
  ; Function 00: Return Controller Information
  ; Inputs:
  ;   AX    = 0x4f00
  ;   ES:DI = pointer to VESA_BIOS_EXTENSIONS_INFORMATION_BLOCK buffer
  ; Outputs:
  ;   AX    = return status
  push       es           ; store registers on stack
  push       di
  push       ds
  push       si
  push       cx

  DebugLog   StrEnterGetInfo

  push       cs
  pop        ds           ; load the code segment address to DS
  mov        si, VbeInfo  ; load offset of VbeInfo from program start to SI
  mov        cx, 256      ; we want to copy 256 bytes
  cld                     ; clear direction flag
  rep movsb               ; move 256 bytes of VbeInfo at DS:SI to buffer at ES:DI
  pop        cx           ; restore registers from stack
  pop        si
  pop        ds
  pop        di
  pop        es
  jmp        Success      ; ax=0x4f


GetModeInfo:
  ; Function 01: Return Mode Information
  ; Inputs:
  ;   AX    = 0x4f01
  ;   CX    = mode number
  ;   ES:DI = pointer to VESA_BIOS_EXTENSIONS_MODE_INFORMATION_BLOCK buffer
  ; Outputs:
  ;   AX    = return status
  DebugLog   StrEnterGetModeInfo

  ; Validate before saving registers. Both exits use the original IRET frame.
  cmp        cx, 0x00f1
  je         GetKnownModeInfo1
  cmp        cx, 0x40f1   ; callers may include the linear framebuffer bit
  je         GetKnownModeInfo1
  DebugLog   StrUnknownMode
  jmp        Unsupported

GetKnownModeInfo1:
  push       es
  push       di
  push       ds
  push       si
  push       cx
  push       cs
  pop        ds           ; load the code segment address to DS
  mov        si, VbeModeInfo ; load offset of VbeModeInfo from program start to SI
  mov        cx, 256      ; we want to copy 256 bytes
  cld                     ; clear direction flag
  rep movsb               ; move 256 bytes of VbeModeInfo at DS:SI to buffer at ES:DI
  pop        cx           ; restore registers from stack
  pop        si
  pop        ds
  pop        di
  pop        es
  jmp        Success      ; ax=0x4f


SetMode:
  ; Function 02: Set Mode
  ; Inputs:
  ;   AX    = 0x4f02
  ;   BX    = desired mode to set
  ;   ES:DI = pointer to VESA_BIOS_EXTENSIONS_CRTC_INFORMATION_BLOCK structure
  ; Outputs:
  ;   AX    = return status
  DebugLog   StrEnterSetMode

  ; Only the mode already configured by the EFI application is available.
  cmp        bx, 0x40f1
  jne        Unsupported
  ; Only DISPI can restore the linear mode from a planar stop screen.
  test       byte [cs:VgaBackend], VGA_PLANAR
  jnz        Unsupported
  cmp        byte [cs:VgaBackend], VGA_DISPI
  jne        Success
  call       QemuLinearMode
  jnz        Success
  ; DISPI retains the firmware geometry while VGA is active.
  push       dx
  mov        dx, 0x1cf
  mov        ax, 0x41      ; enable DISPI and the linear framebuffer
  out        dx, ax
  pop        dx
  jmp        Success


GetMode:
  ; Function 03: Return Current Mode
  ; Inputs:
  ;   AX    = 0x4f03
  ; Outputs:
  ;   AX    = return status
  ;   BX    = current mode
  DebugLog   StrEnterGetMode

  mov        bx, 0x40f1
  test       byte [cs:VgaBackend], VGA_PLANAR
  jnz        .planar
  cmp        byte [cs:VgaBackend], VGA_DISPI
  jne        Success
  call       QemuLinearMode
  jnz        Success
.planar:
  mov        bx, 0x12
  jmp        Success

; ZF is set while the QEMU linear display is disabled.
; Keep DISPI_ENABLE selected for an immediately following mode restore.
QemuLinearMode:
  push       dx
  mov        dx, 0x1ce
  mov        ax, 4
  out        dx, ax
  inc        dx
  in         ax, dx
  test       al, 1
  pop        dx
  ret


GetPmCapabilities:
  ; Function 10: Get Power Management Capabilities
  ; Inputs:
  ;   AX    = 0x4f10
  ;   BL    = 0
  ;   ES:DI = null pointer
  ; Outputs:
  ;   AL    = 0x4f if function is supported
  ;   AH    = 0 if successful, else failed
  DebugLog   StrGetPmCapabilities

  jmp        Unsupported  ; ax=0x014f


ReadEdid:
  ; VBE/DDC 4F15h. Only the selected GOP's cached base block is available.
  DebugLog   StrReadEdid
  test       cx, cx       ; controller zero
  jnz        Unsupported
  cmp        bl, 1        ; report capabilities or read EDID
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
  mov        ax, di
  add        ax, 127      ; final byte must fit the segment
  jc         Unsupported
  shr        ax, 4
  push       dx
  mov        dx, es
  add        ax, dx       ; and must not wrap the real mode address space
  pop        dx
  jc         Unsupported

  push       di
  push       ds
  push       si
  push       cs
  pop        ds
  mov        si, EdidBlock
  mov        cx, 128
  cld
  rep movsb
  pop        si
  pop        ds
  pop        di
  jmp        Success


SetModeLegacy:
  ; Inputs:
  ;   AH    = 0x00
  ;   AL    = video mode
  ; Outputs:
  ;   AL    = video mode flag (20h for mode > 7, 30h for 0-5,7 and 3Fh for 6)
  ; Notes:
  ;   Only a selected adapter can change hardware modes.
  DebugLog   StrEnterSetModeLegacy

  cmp        al, 0x03     ; 80x25 chars @ 720x400x16
  je         SetKnownModeLegacy1
  cmp        al, 0x12     ; 640x480, four VGA planes
  je         SetKnownModeLegacy2
  DebugLog   StrUnknownMode
  iret                    ; unsupported legacy mode, no changes
SetKnownModeLegacy1:
  mov        al, 0x30     ; return success value
  jmp        SetModeLegacyDone
SetKnownModeLegacy2:
  mov        al, 0x20
  cmp        byte [cs:VgaBackend], 0
  je         SetModeLegacyDone
  pusha
  push       ds
  push       cs
  pop        ds
  cld
  mov        al, [VgaBackend]
  cmp        al, VGA_DISPI
  je         .dispi
  and        al, ~VGA_PLANAR
  cmp        al, VGA_CL5446
  je         .cirrus
  cmp        al, VGA_STANDARD
  je         .terminal
  jmp        .done

.dispi:
  ; QEMU forces chained, packed pixels until DISPI is disabled.
  mov        dx, 0x1ce
  mov        ax, 4
  out        dx, ax
  inc        dx
  xor        ax, ax
  out        dx, ax
  jmp        .program

.cirrus:
  ; CL-GD5446 extended sequencer register 7 selects packed SVGA.
  mov        dx, 0x3c4
  mov        ax, 0x1206    ; unlock extended sequencer registers
  out        dx, ax
  mov        ax, 0x0007
  out        dx, ax
  ; A wide GOP mode leaves an extra pitch bit in CR1B. Clear the
  ; extended scanline and display start bits for the VGA planes.
  mov        dx, 0x3d4
  mov        ax, 0x001b
  out        dx, ax
  mov        al, 0x1d
  out        dx, ax
.terminal:
  ; Only enabled in writable reserved RAM. Never store into video ROM.
  or         byte [VgaBackend], VGA_PLANAR
.program:
  call       ProgramMode12
.done:
  pop        ds
  popa
  jmp        SetModeLegacyDone

; BOOTVID draws at A000:0000 in four planes, 80 bytes per scanline.
; No adapter-specific ports or extended registers in this routine.
ProgramMode12:
  ; Standard 640x480 timings and planar memory layout.
  mov        dx, 0x3c2
  mov        al, 0xe3
  out        dx, al
  mov        si, .seq
  mov        dx, 0x3c4
  mov        cx, 5
  call       .indexed
  mov        dx, 0x3d4
  mov        ax, 0x0e11    ; unlock protected CRTC registers
  out        dx, ax
  mov        cx, 25
  call       .indexed
  mov        dx, 0x3ce
  mov        cx, 9
  call       .indexed
  ; Reset the attribute flip-flop. BOOTVID supplies the palette.
  mov        dx, 0x3da
  in         al, dx
  mov        dx, 0x3c0
  mov        cx, 5
  mov        bl, 0x10
.ac:
  mov        al, bl
  out        dx, al
  lodsb
  out        dx, al
  inc        bl
  loop       .ac
  mov        al, 0x20
  out        dx, al
  ret

.indexed:
  xor        bx, bx
.next:
  lodsb
  mov        ah, al
  mov        al, bl
  out        dx, ax
  inc        bl
  loop       .next
  ret

.seq:
  db 0x03, 0x01, 0x0f, 0x00, 0x06
  ; CRTC 00h..18h
  db 0x5f, 0x4f, 0x50, 0x82, 0x54, 0x80, 0x0b, 0x3e
  db 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
  db 0xea, 0x8c, 0xdf, 0x28, 0x00, 0xe7, 0x04, 0xe3, 0xff
  ; Graphics controller 00h..08h, then attribute controller 10h..14h
  db 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0f, 0xff
  db 0x01, 0x00, 0x0f, 0x00, 0x00

SetModeLegacyDone:
  DebugLog   StrExitSuccess
  iret


Success:
  DebugLog   StrExitSuccess
  mov        ax, 0x004f
  iret


Unsupported:
  DebugLog   StrExitUnsupported
  mov        ax, 0x014f
  iret


%ifdef DEBUG
SerialPrint:
  pusha
  push       ds ; save original
  push       cs
  pop        ds

  mov dx, 03F8h + 01h        ;Disable all interrupts
  mov al, 0000_0000b
  out dx,al

  mov dx, 03F8h + 03h        ;Enable DLAB
  mov al, 1000_0000b
  out dx,al

  mov dx, 03F8h + 00h        ;Set divisor to 1 (lo byte) 115200 baud
  mov al, 0000_0001b
  out dx,al

  mov dx, 03F8h + 01h        ;(hi byte)
  mov al, 0000_0000b
  out dx,al

  mov dx, 03F8h + 03h        ; 8 bits, no parity, one stop bit
  mov al, 0000_0011b
  out dx,al

  mov dx, 03F8h + 02h        ; Enable FIFO, clear them, with 14-byte threshold
  mov al, 1100_0111b
  out dx,al

  mov dx, 03F8h + 04h        ; IRQs enabled, RTS/DSR set
  mov al, 0000_1011b
  out dx,al

  mov dx, 03F8h + 03h         ;Line Control Register: 0x3F8 + 0x3
  in al, dx
  and al, 0111_1111b   ;Set DLAB=0
  out dx,al

  cld
SerialPrintLoop:
  mov cx, 0xffff            ; a missing or busy UART must not block boot
SerialWait:
  mov dx, 03F8h + 05h       ;Line Status Register: 0x3F8 + 0x5
  in al, dx
  test al, 0010_0000b  ;Use bit 5 to see if THR is empty
  loopz SerialWait
  jz SerialPrintDone
  lodsb
  cmp        al, 0
  je         SerialPrintDone
  mov        dx, 03F8h ; COM1
  out        dx, al
  jmp        SerialPrintLoop
SerialPrintDone:
  pop        ds ; restore original
  popa
  ret


StrExitSuccess:
  db 'Exit', 0x0a, 0

StrExitUnsupported:
  db 'Unsupported', 0x0a, 0

StrUnknownFunction:
  db 'Unknown Function', 0x0a, 0

StrEnterGetInfo:
  db 'GetInfo', 0x0a, 0

StrEnterGetModeInfo:
  db 'GetModeInfo', 0x0a, 0

StrEnterGetMode:
  db 'GetMode', 0x0a, 0

StrEnterSetMode:
  db 'SetMode', 0x0a, 0

StrEnterSetModeLegacy:
  db 'SetModeLegacy', 0x0a, 0

StrUnknownMode:
  db 'Unknown Mode', 0x0a, 0

StrGetPmCapabilities:
  db 'GetPmCapabilities', 0x0a, 0

StrReadEdid:
  db 'ReadEdid', 0x0a, 0

StrInterruptHandlerEntry:
  db 'InterruptHandlerEntry', 0x0a, 0
%endif

; The EFI producer fills the private VGA selector and EDID at the end
; of both release and debug images. Neither belongs to a public VBE table.
VgaBackend:
db 0
EdidBlock:
times 128 db 0
