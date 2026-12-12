;------------------------------------------------------------------------------
; SPDX-License-Identifier: GPL-2.0-or-later
; SPDX-FileCopyrightText: 2026 Antonio Vazquez Blanco
;
; Trampoline that calls host-uploaded machine code on behalf of the Exec group.
;
;   VOID EFIAPI ZenExecRun (IN OUT EXEC_CONTEXT *Ctx);
;
; MS x64 ABI (EFIAPI): Ctx arrives in RCX. The uploaded code is entered with a
; pointer to its EXEC_CONTEXT in RAX (the uploaded-code convention) and may clobber
; any register, so every register is saved here and restored on a clean return.
; The code's return value (RAX) is written to Ctx->Ret and the elapsed TSC across
; the call to Ctx->Rdtsc.
;
; These byte offsets must match the EXEC_CONTEXT layout in Exec.h (static-asserted
; in Exec.c):
;   0   CodeAddr    (in)
;   64  Ret         (out)
;   72  Rdtsc       (out)
;
; If the code faults, the sandbox's handler long-jumps out of this frame; the
; restores below are skipped, and SetJump/LongJump restores the caller's
; callee-saved registers and stack instead.
;------------------------------------------------------------------------------

    DEFAULT REL
    SECTION .text

global ASM_PFX(ZenExecRun)
ASM_PFX(ZenExecRun):
    push    rbx
    push    rbp
    push    rsi
    push    rdi
    push    r12
    push    r13
    push    r14
    push    r15                 ; 8 pushes; RSP % 16 == 8 at this point

    push    rcx                 ; [rsp] = Ctx ; RSP % 16 == 0
    rdtsc                       ; EDX:EAX = start TSC
    shl     rdx, 32
    or      rax, rdx
    push    rax                 ; [rsp] = start TSC ; RSP % 16 == 8

    sub     rsp, 0x28           ; 32B shadow space + 8B align ; RSP % 16 == 0

    mov     rcx, [rsp + 0x30]   ; reload Ctx (0x28 + the 8B start-TSC slot)
    mov     r11, [rcx]          ; r11 = Ctx->CodeAddr
    mov     rax, rcx            ; context pointer -> RAX for the uploaded code

    ; If Ctx->Flags (offset 80) has EXEC_FLAG_STEP (0x1), set RFLAGS.TF so the code is
    ; single-stepped. popfq must be immediately followed by the CALL: the #DB that TF
    ; arms is deferred to after the instruction following popfq, so it first fires at
    ; the code's entry (the call target) rather than inside this trampoline.
    test    byte [rcx + 80], 0x1
    jz      .nostep
    pushfq
    or      dword [rsp], 0x100  ; set RFLAGS.TF (bit 8)
    popfq
.nostep:
    call    r11                 ; run it; return value comes back in RAX

    mov     r9, rax             ; stash the return value (no call before we store it)

    add     rsp, 0x28
    pop     r10                 ; r10 = start TSC
    pop     rcx                 ; rcx = Ctx

    rdtsc                       ; EDX:EAX = end TSC
    shl     rdx, 32
    or      rax, rdx            ; rax = end TSC
    sub     rax, r10            ; rax = elapsed ticks
    mov     [rcx + 72], rax     ; Ctx->Rdtsc = elapsed
    mov     [rcx + 64], r9      ; Ctx->Ret   = return value

    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rdi
    pop     rsi
    pop     rbp
    pop     rbx
    ret
