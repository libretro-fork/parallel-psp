add_library(kirk STATIC
	amctrl.c
	amctrl.h
	ec.c
	kirk_engine.c
	kirk_engine.h
)
target_link_libraries(kirk libretro-common)
