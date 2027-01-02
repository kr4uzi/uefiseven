; A UEFI application for X64 that int10h_cases.py puts in the place of another
; program: of UefiSeven, to see what UefiSeven would find, and of the Windows
; boot manager, so that UefiSeven has something to start.
;
; It tries to allocate page zero, says on COM1 whether that worked, and never
; returns.
;
;   nasm -f bin -o placeholder.efi placeholder.asm

BITS 64
DEFAULT REL
ORG 0

PAGE_SIZE  equ 0x1000
COM1       equ 0x3f8

; The file is laid out as in memory, so every label is also a relative address.
dos_header:
  db "MZ"
  times 0x3c-($-$$) db 0
  dd pe_header

pe_header:
  db "PE", 0, 0
  dw 0x8664, 1                  ; x64, one section
  dd 0, 0, 0
  dw section_table - optional_header, 0x0022
optional_header:
  dw 0x020b, 0                  ; PE32+
  dd PAGE_SIZE, 0, 0            ; size of the code, no data
  dd start, start               ; entry point, start of the code
  dq 0
  dd PAGE_SIZE, PAGE_SIZE       ; alignment in memory and in the file
  dd 0, 0, 0, 0
  dd end, PAGE_SIZE, 0          ; size of the image and of the headers
  dw 10, 0                      ; EFI application
  dq 0, 0, 0, 0
  dd 0, 16
  times 16 dq 0                 ; no data directories, so no relocations
section_table:
  db ".text", 0, 0, 0
  dd PAGE_SIZE, start, PAGE_SIZE, start
  dd 0, 0, 0
  dd 0x60000020                 ; code, can be read and executed
  times PAGE_SIZE-($-$$) db 0

; RDX is the EFI_SYSTEM_TABLE.
start:
  sub  rsp, 0x38
  mov  rax, [rdx + 0x60]        ; BootServices
  mov  ecx, 2                   ; AllocateAddress
  xor  edx, edx                 ; EfiReservedMemoryType
  mov  r8d, 1                   ; one page
  lea  r9, [rsp + 0x28]
  mov  qword [r9], 0            ; at address zero
  call [rax + 0x28]             ; AllocatePages
  lea  rsi, [page_free]
  test rax, rax
  jz   send
  lea  rsi, [page_held]
send:
  mov  dx, COM1 + 5
  in   al, dx
  test al, 0x20                 ; room for another byte
  jz   send
  lodsb
  test al, al
  jz   stop
  mov  dx, COM1
  out  dx, al
  jmp  send
stop:
  hlt
  jmp  stop

page_free: db 13, 10, "PLACEHOLDER: page zero is free", 13, 10, 0
page_held: db 13, 10, "PLACEHOLDER: page zero is held", 13, 10, 0

; UefiSeven starts only what contains the identifier of the Windows boot
; manager, {9dea862c-5cdd-4e70-acc1-f32b344d4795}, at a multiple of 8.
  align 8, db 0
  dd 0x9dea862c
  dw 0x5cdd, 0x4e70
  db 0xac, 0xc1, 0xf3, 0x2b, 0x34, 0x4d, 0x47, 0x95

  times 2*PAGE_SIZE-($-$$) db 0
end:
