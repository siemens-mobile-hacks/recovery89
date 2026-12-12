    .syntax unified
    .arm

    .section .text.Hook,"ax",%progbits
    bl EmergencyStub

    .section .text.Stub,"ax",%progbits
    .global EmergencyStub
EmergencyStub:
    .incbin EMERGENCY_STUB
