[bits 32]

global i686_TaskSwitch
global i686_EnterUserMode
global i686_EnterUserModeWithEsp
global i686_ResumeUserMode

; void i686_TaskSwitch(void (*entry)(void*), void* arg, uint32_t stackTop)
;
; Start a ring-0 task on its own kernel stack with a proper cdecl call frame
; (return address + argument) so the C entry receives its argument.
i686_TaskSwitch:
    mov eax, [esp + 4]       ; entry
    mov ecx, [esp + 8]       ; arg
    mov edx, [esp + 12]      ; stack top

    mov esp, edx
    push ecx                ; argument
    push dword 0            ; fake return address
    jmp eax

; void i686_EnterUserMode(void (*entry)(void*), void* arg, uint32_t userStack)
;
; Enter ring 3. A far jump cannot switch to the ring-3 stack (the CPU would
; raise #TS/#GP), so build an iret frame with the user SS:ESP explicitly. The
; user stack is pre-loaded with a call frame so the C entry gets its argument.
i686_EnterUserMode:
    mov eax, [esp + 4]       ; entry
    mov ecx, [esp + 8]       ; arg
    mov edx, [esp + 12]      ; user stack top

    sub edx, 8
    mov dword [edx], 0      ; fake return address
    mov [edx + 4], ecx      ; argument

    mov bx, 0x2B            ; user data selector (RPL 3)
    mov ds, bx
    mov es, bx
    mov fs, bx
    mov gs, bx

    push dword 0x2B        ; SS  (user data)
    push edx               ; ESP (user stack)
    pushfd                 ; EFLAGS
    or dword [esp], 0x200  ; make sure interrupts are enabled
    push dword 0x23        ; CS  (user code)
    push eax               ; EIP (entry point)
    iret

; void i686_EnterUserModeWithEsp(void (*entry)(void*), uint32_t userEsp, uint32_t eflags)
;
; Enter ring 3 at entry with an already-prepared user stack.
i686_EnterUserModeWithEsp:
    mov eax, [esp + 4]       ; entry
    mov ecx, [esp + 8]       ; user esp
    mov edx, [esp + 12]      ; eflags

    mov bx, 0x2B
    mov ds, bx
    mov es, bx
    mov fs, bx
    mov gs, bx

    push dword 0x2B          ; SS
    push ecx                 ; ESP
    push edx                 ; EFLAGS
    push dword 0x23          ; CS
    push eax                 ; EIP
    iret

; void i686_ResumeUserMode(uint32_t eip, uint32_t esp, uint32_t eflags)
;
; Return to a previously preempted ring-3 task without going through an
; interrupt frame (only used when dispatching from ring 0).
i686_ResumeUserMode:
    mov eax, [esp + 4]       ; eip
    mov ecx, [esp + 8]       ; esp
    mov edx, [esp + 12]      ; eflags

    mov bx, 0x2B
    mov ds, bx
    mov es, bx
    mov fs, bx
    mov gs, bx

    push dword 0x2B
    push ecx
    push edx
    push dword 0x23
    push eax
    iret
