;------------------------------------------------------------------------------
; SPDX-License-Identifier: GPL-2.0-or-later
; SPDX-FileCopyrightText: 2026 Antonio Vazquez Blanco
;
; Single-step self-test helper for the Fault group.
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
