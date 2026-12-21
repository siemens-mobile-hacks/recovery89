SECTIONS {
    .HookBC85 0xA000101C : {
        KEEP(*(.text.HookBC85))
    }

    .HookBC75 0xA0000088 : {
        KEEP(*(.text.HookBC75))
    }

    .Stub 0xA001A000 : {
        KEEP(*(.text.Stub))
    }
}

ASSERT(ADDR(.Stub) + SIZEOF(.Stub) <= 0xA003A000, "The emergency stub overlaps FFS_0")
