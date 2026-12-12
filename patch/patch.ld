SECTIONS {
    .Hook 0xA000101C : {
        KEEP(*(.text.Hook))
    }

    .Stub 0xA001A000 : {
        KEEP(*(.text.Stub))
    }
}

ASSERT(ADDR(.Stub) + SIZEOF(.Stub) <= 0xA003A000, "The emergency stub overlaps FFS_0")
