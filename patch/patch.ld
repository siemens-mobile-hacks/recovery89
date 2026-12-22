SECTIONS {
    .Hook_x85bc 0xA000101C : {
        KEEP(*(.text.Hook_x85bc))
    }

    .Hook_x75bc 0xA0000088 : {
        KEEP(*(.text.Hook_x75bc))
    }

    .Stub 0xA001A000 : {
        KEEP(*(.text.Stub))
    }
}

ASSERT(ADDR(.Stub) + SIZEOF(.Stub) <= 0xA003A000, "The emergency stub overlaps FFS_0")
