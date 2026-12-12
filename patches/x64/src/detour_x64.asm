; detour_x64.asm — x64 inline hook detour for lua_gettop
;
; MSVC x64 不支持内联汇编，hook detour 必须用 MASM 单独汇编（ml64.exe）。
; 职责：保存所有 volatile 寄存器 → 在 Lua 主线程调用 OnGetTop(L) →
;       恢复 → jmp 回 trampoline（原始 14 字节 + 回跳）。
;
; 栈约定：入口 rsp%16==8（被 call 进入）。
;   push 7 个 GPR (56B) → rsp%16==0；sub 0x80 → rsp%16==0 → call 对齐正确。

option casemap:none

EXTERN OnGetTop:PROC
EXTERN g_pTrampoline:QWORD

PUBLIC Detour_GetTop

.code

Detour_GetTop PROC
    ; ---- 保存 volatile GPR ----
    push rax
    push rcx
    push rdx
    push r8
    push r9
    push r10
    push r11

    ; ---- 开栈帧：xmm0-5 保存区 + 32 字节 shadow ----
    sub  rsp, 80h
    movdqu xmmword ptr [rsp+20h], xmm0
    movdqu xmmword ptr [rsp+30h], xmm1
    movdqu xmmword ptr [rsp+40h], xmm2
    movdqu xmmword ptr [rsp+50h], xmm3
    movdqu xmmword ptr [rsp+60h], xmm4
    movdqu xmmword ptr [rsp+70h], xmm5

    ; rcx = L（lua_gettop 第一参数，push 期间未改动）→ OnGetTop(L)
    call OnGetTop

    ; ---- 恢复 xmm ----
    movdqu xmm0, xmmword ptr [rsp+20h]
    movdqu xmm1, xmmword ptr [rsp+30h]
    movdqu xmm2, xmmword ptr [rsp+40h]
    movdqu xmm3, xmmword ptr [rsp+50h]
    movdqu xmm4, xmmword ptr [rsp+60h]
    movdqu xmm5, xmmword ptr [rsp+70h]
    add  rsp, 80h

    ; ---- 恢复 volatile GPR（逆序）----
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdx
    pop rcx
    pop rax

    ; ---- 跳回 trampoline（原始 14 字节 + 回跳 hookTarget+14）----
    jmp QWORD PTR [g_pTrampoline]
Detour_GetTop ENDP

END
