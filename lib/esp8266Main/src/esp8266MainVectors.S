#ifdef ARDUINO_ARCH_ESP8266

// The exception vectors of the SDK's libmain (vector.o, debug-, kernel-, double-, user- and
// nmi-vector.o). The linker script places each .*Vector.text section at its fixed offset from VECBASE,
// so a vector starts its section and reaches its handler with call0: a literal in front would move it.

// Assembled as written, so the code is the SDK's byte for byte.
        .begin  no-transform

// Entry from the boot ROM: VECBASE to the start of IRAM, then the SDK's start-up.
        .section .UserEnter.text, "ax"
        .align  4
.LvectorBase:
        .word   0x40100000
        .global call_user_start
        .type   call_user_start, @function
call_user_start:
        l32r    a2, .LvectorBase
        wsr.vecbase a2
        call0   call_user_start_local

// A debug exception waits at level 2, a kernel or double exception stops at a break.
        .section .DebugExceptionVector.text, "ax"
        .align  4
        .global _DebugExceptionVector
_DebugExceptionVector:
.Ldebug:
        waiti   2
        j       .Ldebug

        .section .KernelExceptionVector.text, "ax"
        .align  4
        .global _KernelExceptionVector
_KernelExceptionVector:
.Lkernel:
        break   1, 0
        j       .Lkernel

        .section .DoubleExceptionVector.text, "ax"
        .align  4
        .global _DoubleExceptionVector
_DoubleExceptionVector:
.Ldouble:
        break   1, 4
        j       .Ldouble

// A user exception goes to the handler the ROM's table holds for its cause, with a2..a4 saved in a
// 256-byte frame below the interrupted stack.
        .section .UserExceptionVector.text, "ax"
        .align  4
        .global _UserExceptionVector
_UserExceptionVector:
        wsr.excsave1 a0
        call0   _UserExceptionVector_1

        .section .text, "ax"
        .align  4
.LhandlerTable:
        .word   0x3fffc000
        .global _UserExceptionVector_1
_UserExceptionVector_1:
        rsr.excsave1 a0
        addmi   a1, a1, -256
        s32i.n  a2, a1, 20
        s32i.n  a3, a1, 24
        l32r    a3, .LhandlerTable
        rsr.exccause a2
        addx4   a3, a2, a3
        l32i.n  a3, a3, 0
        s32i.n  a4, a1, 28
        jx      a3

// The NMI saves the interrupted state in a frame of its own, runs NMI_Handler on the stack below
// it at PS level 3, writes 15 to 0x3ff00000 and returns from level 3.
// EXCSAVE3 is left holding the value of _Pri_3_HandlerAddress.
        .section .NMIExceptionVector.text, "ax"
        .align  4
        .global _NMIExceptionVector
_NMIExceptionVector:
        wsr.excsave3 a0
        call0   _NMILevelVector

        .section .bss
        .align  16
.LnmiArea:
        .space  0x1c0

// Defined here, as in the SDK, so the archive's object is not pulled in for it; the linker script's
// assignment sets its address.
        .data
        .align  4
        .global _Pri_3_HandlerAddress
_Pri_3_HandlerAddress:
        .word   0

        .section .text, "ax"
        .align  4
.LnmiFrame:
        .word   .LnmiArea + 0x80
.LnmiHandlerAddress:
        .word   _Pri_3_HandlerAddress
.LnmiStack:
        .word   .LnmiArea + 0x80
.LnmiHandler:
        .word   NMI_Handler
        .global _NMILevelVector
_NMILevelVector:
        l32r    a0, .LnmiFrame
        s32i.n  a2, a0, 40
        l32r    a2, .LnmiHandlerAddress
        s32i.n  a1, a0, 36
        l32i.n  a2, a2, 0
        s32i.n  a3, a0, 44
        xsr.excsave3 a2
        s32i.n  a4, a0, 48
        s32i.n  a2, a0, 32
        rsr.epc1 a3
        rsr.exccause a4
        s32i.n  a3, a0, 12
        s32i.n  a4, a0, 16
        rsr.excvaddr a3
        s32i.n  a3, a0, 20
        rsr.excsave1 a4
        s32i.n  a4, a0, 24
        s32i.n  a5, a0, 52
        s32i.n  a6, a0, 56
        s32i.n  a7, a0, 60
        s32i    a8, a0, 64
        s32i    a9, a0, 68
        s32i    a10, a0, 72
        s32i    a11, a0, 76
        s32i    a12, a0, 80
        s32i    a13, a0, 84
        s32i    a14, a0, 88
        s32i    a15, a0, 92
        l32r    a1, .LnmiStack
        movi.n  a0, 0
        movi.n  a2, 35
        wsr.ps  a2
        rsync
        rsr.sar a14
        s32i.n  a14, a1, 0
        l32r    a13, .LnmiHandler
        callx0  a13
        l32i.n  a15, a1, 0
        wsr.sar a15
        movi.n  a2, 51
        wsr.ps  a2
        rsync
        l32i.n  a4, a1, 48
        l32i.n  a5, a1, 52
        l32i.n  a6, a1, 56
        l32i.n  a7, a1, 60
        l32i    a8, a1, 64
        l32i    a9, a1, 68
        l32i    a10, a1, 72
        l32i    a11, a1, 76
        l32i    a12, a1, 80
        l32i    a13, a1, 84
        l32i    a14, a1, 88
        l32i    a15, a1, 92
        l32i.n  a2, a1, 12
        l32i.n  a3, a1, 16
        wsr.epc1 a2
        wsr.exccause a3
        l32i.n  a2, a1, 20
        wsr.excvaddr a2
        l32i.n  a3, a1, 24
        wsr.excsave1 a3
        l32i.n  a0, a1, 32
        rsr.sar a3
        movi    a2, 0x3ff
        slli    a2, a2, 20
        wsr.sar a3
        movi.n  a3, 15
        s32i.n  a3, a2, 0
        l32i.n  a2, a1, 40
        l32i.n  a3, a1, 44
        l32i.n  a1, a1, 36
        rfi     3

        .end    no-transform

#endif
