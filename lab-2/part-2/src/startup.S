; Minimal bare-metal startup for MSP430FR4133 (Clang + LLD)
; - Initializes stack pointer (__stack = 0x2800)
; - Halts Watchdog Timer immediately so startup never WDT-resets
; - Copies .data from FRAM to RAM
; - Zero-initializes .bss in RAM
; - Preserves Data FRAM (.infoA / 0x1800-0x19FF) and .persistent untouched across resets
; - Calls main()

    .section .text._start, "ax", @progbits
    .global _start
    .type _start, @function
_start:
    ; Initialize stack pointer to top of RAM (0x2800)
    mov     #__stack, r1

    ; Stop Watchdog Timer (WDTCTL = WDTPW | WDTHOLD = 0x5A80 at 0x01CC)
    mov     #0x5A80, &0x01CC

    ; Copy .data from FRAM (__romdatastart) to RAM (__datastart)
    mov     #__romdatastart, r12
    mov     #__datastart, r13
    mov     #__dataend, r14
.Lcopy_data_loop:
    cmp     r14, r13
    jhs     .Lcopy_data_done
    mov     @r12+, r15
    mov     r15, 0(r13)
    add     #2, r13
    jmp     .Lcopy_data_loop
.Lcopy_data_done:

    ; Zero .bss (__bssstart .. __bssend)
    mov     #__bssstart, r12
    mov     #__bssend, r13
.Lzero_bss_loop:
    cmp     r13, r12
    jhs     .Lzero_bss_done
    clr     0(r12)
    add     #2, r12
    jmp     .Lzero_bss_loop
.Lzero_bss_done:

    ; Enter C main()
    call    #main

    ; Fallback infinite loop if main ever returns
.Lhalt:
    jmp     .Lhalt

    .size _start, . - _start

; ============================================================================
; Minimal TI MSP430 EABI runtime helpers (no external libgcc needed)
; ============================================================================

; uint32_t __mspabi_slll(uint32_t val [r12:r13], int count [r14])
    .section .text.__mspabi_slll, "ax", @progbits
    .global __mspabi_slll
    .type __mspabi_slll, @function
__mspabi_slll:
    tst     r14
    jz      .Lslll_done
.Lslll_loop:
    add     r12, r12
    addc    r13, r13
    dec     r14
    jnz     .Lslll_loop
.Lslll_done:
    ret
    .size __mspabi_slll, . - __mspabi_slll

; uint32_t __mspabi_srll(uint32_t val [r12:r13], int count [r14])
    .section .text.__mspabi_srll, "ax", @progbits
    .global __mspabi_srll
    .type __mspabi_srll, @function
__mspabi_srll:
    tst     r14
    jz      .Lsrll_done
.Lsrll_loop:
    clrc
    rrc     r13
    rrc     r12
    dec     r14
    jnz     .Lsrll_loop
.Lsrll_done:
    ret
    .size __mspabi_srll, . - __mspabi_srll

; uint16_t __mspabi_mpyi(uint16_t a [r12], uint16_t b [r13])
    .section .text.__mspabi_mpyi, "ax", @progbits
    .global __mspabi_mpyi
    .type __mspabi_mpyi, @function
__mspabi_mpyi:
    clr     r15
.Lmpyi_loop:
    tst     r13
    jz      .Lmpyi_done
    bit     #1, r13
    jz      .Lmpyi_skip
    add     r12, r15
.Lmpyi_skip:
    add     r12, r12
    clrc
    rrc     r13
    jmp     .Lmpyi_loop
.Lmpyi_done:
    mov     r15, r12
    ret
    .size __mspabi_mpyi, . - __mspabi_mpyi

; Reset vector at 0xFFFE
    .section .resetvec, "a", @progbits
    .word   _start
