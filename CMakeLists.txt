cmake_minimum_required(VERSION 3.15)

set(CMAKE_TOOLCHAIN_FILE bsp/lib/toolchain.cmake)

project(recovery89 VERSION 1.4.1 LANGUAGES C ASM)

set(EMERGENCY_BOARD siemens-el71)
set(SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

set(SIEFFS "${PMB887X_LIB_PATH}/../third_party/sieffs")
add_executable(recovery
	recovery/chaos.c
	recovery/usb-link.c
	recovery/msc.c
	recovery/flash-disk.c
	${PMB887X_LIB_PATH}/usb-cdc-acm.c
	recovery/ffs-disk.c
	recovery/ffs-volume.c
	${SIEFFS}/src/name_tables.c
	${SIEFFS}/src/sieffs_api.c
	${SIEFFS}/src/sieffs_name.c
	${SIEFFS}/src/sieffs_object.c
	${SIEFFS}/src/sieffs_sgold.c
	${SIEFFS}/src/sieffs_store.c
	recovery/backlight.c
	recovery/board.c
	recovery/bt-hci.c
	recovery/bt-l2cap.c
	recovery/bt-rfcomm.c
	recovery/bt-sdp.c
	recovery/bt-uart.c
	recovery/cache.c
	recovery/dif.c
	recovery/diskio.c
	recovery/flashing.c
	recovery/font.c
	recovery/fullflash.c
	recovery/heap.c
	recovery/launcher-image.S
	recovery/lcd.c
	recovery/main.c
	recovery/multiboot.c
	recovery/obex-files.c
	recovery/obex-link.c
	recovery/obex-server.c
	recovery/panels/dcs.c
	recovery/panels/jbt6k71.c
	recovery/panels/l2f50333t.c
	recovery/panels/l5f30007t.c
	recovery/panels/pd161971a.c
	recovery/pasic.c
	recovery/patching.c
	recovery/regions.c
	recovery/rtc.c
	recovery/sd-dma.c
	recovery/serial-link.c
	recovery/sprite.c
	recovery/storage.c
	recovery/ui.c
	recovery/vkp.c
	src/boot.c
	src/bsp-image.c
	src/elf.c
	src/keypad.c
	src/reset.c
	src/sd.c
	src/sdram.c
	src/watchdog.c
	${PMB887X_LIB_PATH}/../third_party/fatfs/source/ff.c
	${PMB887X_LIB_PATH}/../third_party/fatfs/source/ffunicode.c
	${PMB887X_LIB_PATH}/common/flash/flash-amd.c
	${PMB887X_LIB_PATH}/common/flash/flash-intel.c
	${PMB887X_LIB_PATH}/common/flash/flash.c
	${PMB887X_LIB_PATH}/common/md5/md5.c
	${PMB887X_LIB_PATH}/dmac.c
)
target_compile_definitions(recovery PRIVATE USB_CDC_CONSOLE_ENDPOINTS)
target_include_directories(recovery PRIVATE
	"${SIEFFS}/include" "${SHARED_DIR}" "${PMB887X_LIB_PATH}/../third_party/fatfs/source"
)
target_compile_options(recovery PRIVATE -Os -Wall -Wextra -Werror
	"SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/recovery/ffconf.h")
set_source_files_properties(
	${PMB887X_LIB_PATH}/../third_party/fatfs/source/ff.c
	${PMB887X_LIB_PATH}/../third_party/fatfs/source/ffunicode.c
	PROPERTIES COMPILE_OPTIONS "-Wno-error"
)
target_link_options(recovery PRIVATE -pie -Wl,-z,notext -Wl,--no-dynamic-linker)
target_bsp_setup(recovery BOARD ${EMERGENCY_BOARD} LDSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/recovery/recovery.ld")
target_link_libraries(recovery PRIVATE pmb887x)
set_property(TARGET recovery APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/recovery/recovery.ld")
add_dependencies(recovery launcher)
set_source_files_properties(recovery/launcher-image.S PROPERTIES
	COMPILE_DEFINITIONS "LAUNCHER_BIN=\"${CMAKE_CURRENT_BINARY_DIR}/launcher.bin\""
	OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/launcher.elf")

set_source_files_properties(
	src/boot.c
	src/bsp-image.c
	src/elf.c
	src/fat.c
	src/ffs.c
	src/keypad.c
	src/sd-pio.c
	src/sd.c
	src/sdram.c
	launcher/main.c
	stub/flash-windows.c
	stub/loader.c
	stub/stub.c
	PROPERTIES COMPILE_OPTIONS -mthumb
)

add_library(small-sieffs OBJECT
	${SIEFFS}/src/name_tables.c
	${SIEFFS}/src/sieffs_api.c
	${SIEFFS}/src/sieffs_name.c
	${SIEFFS}/src/sieffs_object.c
	${SIEFFS}/src/sieffs_sgold.c
	${SIEFFS}/src/sieffs_store.c
)
target_include_directories(small-sieffs PRIVATE "${SIEFFS}/include")
target_compile_options(small-sieffs PRIVATE -Os -mthumb)

add_executable(emergency-stub
	src/boot.c
	src/elf.c
	src/sd-pio.c
	src/sd.c
	src/watchdog.c
	src/fat.c
	src/ffs.c
	src/sdram.c
	stub/entry.S
	stub/flash-windows.c
	${PMB887X_LIB_PATH}/common/flash/flash-amd.c
	${PMB887X_LIB_PATH}/common/flash/flash-intel.c
	${PMB887X_LIB_PATH}/common/flash/flash.c
	stub/loader.c
	stub/stub.c
	$<TARGET_OBJECTS:small-sieffs>
)
target_include_directories(emergency-stub PRIVATE "${SHARED_DIR}" "${SIEFFS}/include")
target_compile_options(emergency-stub PRIVATE -Os -Wall -Wextra -Werror)
target_bsp_setup(emergency-stub BOARD ${EMERGENCY_BOARD} LDSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/stub/stub.ld")
target_link_libraries(emergency-stub PRIVATE pmb887x)
set_property(TARGET emergency-stub APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/stub/stub.ld")

add_executable(launcher
	launcher/entry.S
	launcher/main.c
	src/bsp-image.c
	src/elf.c
	src/fat.c
	src/ffs.c
	src/reset.c
	src/sd-pio.c
	src/sd.c
	src/sdram.c
	src/watchdog.c
	$<TARGET_OBJECTS:small-sieffs>
)
target_include_directories(launcher PRIVATE "${SHARED_DIR}" "${SIEFFS}/include")
target_compile_options(launcher PRIVATE -Os -Wall -Wextra -Werror)
target_bsp_setup(launcher BOARD ${EMERGENCY_BOARD} LDSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/launcher/launcher.ld")
target_link_libraries(launcher PRIVATE pmb887x)
set_property(TARGET launcher APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/launcher/launcher.ld")

add_executable(emergency-serial
	src/boot.c
	src/elf.c
	src/watchdog.c
	stub/serial-recovery.S
	stub/serial.c
)
target_include_directories(emergency-serial PRIVATE "${SHARED_DIR}")
target_compile_options(emergency-serial PRIVATE -Os -Wall -Wextra -Werror)
target_bsp_setup(emergency-serial BOARD ${EMERGENCY_BOARD} BOOT extram)
target_link_libraries(emergency-serial PRIVATE pmb887x)
add_dependencies(emergency-serial recovery)
set_source_files_properties(stub/serial-recovery.S PROPERTIES
	COMPILE_DEFINITIONS "RECOVERY_ELF=\"${CMAKE_CURRENT_BINARY_DIR}/recovery.elf\""
	OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/recovery.elf")

find_program(ELF2VKP elf2vkp REQUIRED)
add_executable(emergency_menu patch/patch.S)
set_property(TARGET emergency_menu PROPERTY SUFFIX ".elf")
add_dependencies(emergency_menu emergency-stub)
set_source_files_properties(patch/patch.S PROPERTIES
	COMPILE_DEFINITIONS "EMERGENCY_STUB=\"${CMAKE_CURRENT_BINARY_DIR}/emergency-stub.bin\""
	OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/emergency-stub.elf")
target_link_options(emergency_menu PRIVATE -nostdlib "-T${CMAKE_CURRENT_SOURCE_DIR}/patch/patch.ld")
set_property(TARGET emergency_menu APPEND PROPERTY LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/patch/patch.ld")

set(BOOTCORE_PATCHES)
foreach(BOOTCORE x85bc x75bc)
	add_library(reference-${BOOTCORE} OBJECT patch/reference-${BOOTCORE}.S)
	add_custom_command(
		OUTPUT emergency_menu_${BOOTCORE}.vkp
		BYPRODUCTS reference-${BOOTCORE}.bin emergency-${BOOTCORE}.hex
		COMMAND ${ARM_OBJCOPY} -O binary $<TARGET_OBJECTS:reference-${BOOTCORE}> reference-${BOOTCORE}.bin
		COMMAND ${ARM_OBJCOPY} -O ihex --only-section=.Hook_${BOOTCORE} --only-section=.Stub
			$<TARGET_FILE:emergency_menu> emergency-${BOOTCORE}.hex
		COMMAND ${ELF2VKP} --chunk-size 64
			--header-from-file "${CMAKE_CURRENT_SOURCE_DIR}/patch/header-${BOOTCORE}.txt"
			-f reference-${BOOTCORE}.bin -i emergency-${BOOTCORE}.hex -o emergency_menu_${BOOTCORE}.vkp
		DEPENDS emergency_menu reference-${BOOTCORE} $<TARGET_OBJECTS:reference-${BOOTCORE}>
			patch/header-${BOOTCORE}.txt
		VERBATIM
	)
	list(APPEND BOOTCORE_PATCHES emergency_menu_${BOOTCORE}.vkp)
endforeach()
add_custom_target(vkp ALL DEPENDS ${BOOTCORE_PATCHES})
