    .syntax unified
    .arm

    .section .text.Hook_x85bc,"ax",%progbits
    bl EmergencyStub

    .section .text.Hook_x75bc,"ax",%progbits
    bl EmergencyStub

    .section .text.Stub,"ax",%progbits
    .global EmergencyStub
EmergencyStub:
    .incbin EMERGENCY_STUB
