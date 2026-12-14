idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS ".")

fatfs_create_rawflash_image(storage ../flash_audio FLASH_IN_PROJECT)
