;------------------------------------------------------------------------------
; SPDX-License-Identifier: GPL-2.0-or-later
; SPDX-FileCopyrightText: 2026 Antonio Vazquez Blanco
;
; Routine gate for the Exec group: the entry point uploaded code calls to invoke a
; device routine by id. The code calls it (by the address in EXEC_CONTEXT.RoutineGate)
; with:
;
;   RAX = routine id
;   RCX = EXEC_CONTEXT*        (first handler argument)
;   RDX = arg1                 (second handler argument)
;   R8  = arg2                 (third handler argument)
;
; The id travels in RAX (outside the MS x64 argument registers), so the two argument
; registers map straight through. This stub only has to drop the id into the second
; parameter slot and forward to the C dispatcher:
;
;   VOID * EFIAPI ExecRoutineInvoke (EXEC_CONTEXT *Ctx, UINT64 Id, UINT64 Arg1, UINT64 Arg2)
;     MS x64: RCX = Ctx, RDX = Id, R8 = Arg1, R9 = Arg2
;
; The result (RAX) is returned to the caller. An unknown id returns 0.
;------------------------------------------------------------------------------

    DEFAULT REL
    SECTION .text

    extern ASM_PFX(ExecRoutineInvoke)

global ASM_PFX(ExecRoutineGate)
ASM_PFX(ExecRoutineGate):
    mov     r9, r8              ; arg2 -> 4th param
    mov     r8, rdx             ; arg1 -> 3rd param
    mov     rdx, rax            ; id   -> 2nd param
                                ; rcx already = Ctx (1st param)
    sub     rsp, 0x28           ; 32B shadow space + 8B align (RSP%16 -> 0 for the call)
    call    ASM_PFX(ExecRoutineInvoke)
    add     rsp, 0x28
    ret
