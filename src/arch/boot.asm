; =============================================================================
; FSK (FreeStanding Kernel) - Multiboot1 + x86_64 Long Mode Bootstrap
; =============================================================================
extern __bss_start
extern __bss_end
extern kmain

; -----------------------------------------------------------------------------
; Multiboot v1 Header (must reside within the first 8 KiB of the kernel image)
; -----------------------------------------------------------------------------
section .multiboot
align 4
MB_MAGIC    equ 0x1BADB002
MB_FLAGS    equ 0x00000003          ; Page-align modules + supply memory map
MB_CHECKSUM equ -(MB_MAGIC + MB_FLAGS)

    dd MB_MAGIC
    dd MB_FLAGS
    dd MB_CHECKSUM

; -----------------------------------------------------------------------------
; Bootstrap Page Tables & Kernel Boot Stack (zeroed before paging is enabled)
; -----------------------------------------------------------------------------
section .bss
align 4096
boot_pml4: resb 4096
boot_pdpt: resb 4096
boot_pd:   resb 4096

align 16
boot_stack_bottom:
    resb 32768                      ; 32 KiB initial kernel boot stack
boot_stack_top:

; -----------------------------------------------------------------------------
; Temporary 64-bit GDT for transition from 32-bit Protected Mode -> Long Mode
; -----------------------------------------------------------------------------
section .rodata
align 8
gdt64_boot:
    dq 0x0000000000000000           ; 0x00: Null descriptor
    dq 0x00AF9A000000FFFF           ; 0x08: 64-bit Kernel Code (L=1, P=1, DPL=0)
    dq 0x00AF92000000FFFF           ; 0x10: 64-bit Kernel Data (P=1, DPL=0, RW)
gdt64_boot_end:

gdt64_boot_ptr:
    dw gdt64_boot_end - gdt64_boot - 1
    dq gdt64_boot

; -----------------------------------------------------------------------------
; 32-bit Protected Mode Entry Point (entered by QEMU / Multiboot1 bootloader)
; EAX = 0x2BADB002, EBX = physical pointer to multiboot_info_t
; -----------------------------------------------------------------------------
section .text
bits 32
global _start
_start:
    cli
    cld

    ; Preserve Multiboot registers across .bss zeroing and rdmsr
    mov ebp, eax                    ; ebp = multiboot magic (untouched by stosb/rdmsr)
    mov esi, ebx                    ; esi = multiboot_info_t* (untouched by stosb/rdmsr)

    ; Zero the entire .bss section (including boot page tables & stack)
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb

    ; Build 4-level identity page tables mapping first 1 GiB (512 x 2 MiB pages)
    mov eax, boot_pdpt
    or  eax, 0x03                   ; Present | Writable
    mov [boot_pml4], eax

    mov eax, boot_pd
    or  eax, 0x03                   ; Present | Writable
    mov [boot_pdpt], eax

    xor ecx, ecx
.map_pd:
    mov eax, ecx
    shl eax, 21                     ; ecx * 2 MiB
    or  eax, 0x83                   ; Present | Writable | Huge (2 MiB)
    mov [boot_pd + ecx * 8], eax
    mov dword [boot_pd + ecx * 8 + 4], 0
    inc ecx
    cmp ecx, 512
    jne .map_pd

    ; Enable PAE (CR4.PAE = bit 5)
    mov eax, cr4
    or  eax, (1 << 5)
    mov cr4, eax

    ; Load PML4 physical address into CR3
    mov eax, boot_pml4
    mov cr3, eax

    ; Enable Long Mode in IA32_EFER (MSR 0xC0000080, LME = bit 8)
    mov ecx, 0xC0000080
    rdmsr
    or  eax, (1 << 8)
    wrmsr

    ; Enable Paging + Protection (CR0.PG | CR0.PE | CR0.WP)
    mov eax, cr0
    or  eax, (1 << 31) | (1 << 16) | (1 << 0)
    mov cr0, eax

    ; Load temporary 64-bit GDT and far-jump into 64-bit Long Mode
    lgdt [gdt64_boot_ptr]
    jmp 0x08:long_mode_start

; -----------------------------------------------------------------------------
; 64-bit Long Mode Entry
; -----------------------------------------------------------------------------
bits 64
long_mode_start:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Set up 16-byte aligned 64-bit boot stack
    mov rsp, boot_stack_top

    ; Enable x87 FPU + SSE (CR0.EM=0, CR0.MP=1; CR4.OSFXSR|OSXMMEXCPT=1)
    mov rax, cr0
    and rax, ~(1 << 2)              ; Clear EM
    or  rax,  (1 << 1)              ; Set MP
    mov cr0, rax

    mov rax, cr4
    or  rax, (1 << 9) | (1 << 10)   ; Set OSFXSR & OSXMMEXCPT
    mov cr4, rax

    fninit

    ; Pass Multiboot arguments to kmain(uint64_t magic, const multiboot_info_t *mbi)
    mov edi, ebp                    ; zero-extends 32-bit magic into rdi
    mov esi, esi                    ; zero-extends 32-bit mbi pointer into rsi
    xor rbp, rbp
    call kmain

.halt_forever:
    cli
    hlt
    jmp .halt_forever
