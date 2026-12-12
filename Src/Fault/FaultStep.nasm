;------------------------------------------------------------------------------
; SPDX-License-Identifier: GPL-2.0-or-later
; SPDX-FileCopyrightText: 2026 Antonio Vazquez Blanco
;
; Assembly helpers for the Fault group: the single-step self-test, and the IRET
; that ends NMI blocking after the sandbox unwinds an NMI.
;
;   VOID EFIAPI FaultStepTrigger (VOID);
;
; Arms single-step (RFLAGS.TF) and then runs a sled of NOPs. With TF set, the CPU
; raises a #DB after each instruction; the fault handler (in step mode) counts the
; trap and resumes via iretq, leaving the saved TF set so the next instruction traps
; too. Once the handler's step limit is reached it clears the saved TF, so the rest
; of the sled and the RET run normally. The sled is longer than the limit so stepping
; always stops inside it (never into the caller).
;------------------------------------------------------------------------------

    DEFAULT REL
    SECTION .text

global ASM_PFX(FaultStepTrigger)
ASM_PFX(FaultStepTrigger):
    pushfq
    or      dword [rsp], 0x100      ; set RFLAGS.TF (bit 8)
    popfq
    nop                            ; first stepped instruction (traps after this)
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop                            ; 16 NOPs; the step limit is well below this
    ret

;------------------------------------------------------------------------------
;   VOID EFIAPI FaultIretToSelf (VOID);
;
; Execute an IRETQ that returns to the next instruction, changing nothing else.
; An NMI handler blocks further NMIs on its core until the next IRET; the sandbox
; leaves an NMI by LongJump, not IRET, so without this the core would ignore (and
; hold back) every later NMI, including the watchdog's next unwedge signal.
;------------------------------------------------------------------------------
global ASM_PFX(FaultIretToSelf)
ASM_PFX(FaultIretToSelf):
    mov     rax, rsp                ; RSP to resume with (pointing at our return address)
    xor     ecx, ecx
    mov     cx, ss
    push    rcx                     ; SS
    push    rax                     ; RSP
    pushfq                          ; RFLAGS (unchanged, IF included)
    mov     cx, cs
    push    rcx                     ; CS
    lea     rcx, [.resume]
    push    rcx                     ; RIP
    iretq
.resume:
    ret
