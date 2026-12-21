    .syntax unified
    .arm

    .section .text.HookBC85,"ax",%progbits
    bl EmergencyStub

    .section .text.HookBC75,"ax",%progbits
    bl EmergencyStub

    .section .text.Stub,"ax",%progbits
    .global EmergencyStub
EmergencyStub:
    .incbin EMERGENCY_STUB
