# Run from build/desktop with mingw32-make.
CC := gcc
SIM := ../../simulator
APP := ../../main
CFLAGS := -std=gnu11 -O1 -I$(SIM) -Ilvgl \
          -DLV_CONF_SKIP -DLV_COLOR_DEPTH=16 -DLV_DPI_DEF=130 \
          -DLV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB
dirs := . core display draw draw/convert draw/sw draw/sw/blend font font/fmt_txt indev layouts layouts/* misc misc/* \
        misc/cache/* osal stdlib stdlib/* themes themes/* tick widgets/* \
        libs/bin_decoder libs/rle
src := $(sort $(foreach d,$(dirs),$(wildcard lvgl/src/$(d)/*.c)))
obj := $(src:.c=.o)
ui := $(SIM)/desktop.c $(APP)/app_ui.c $(APP)/hjh_splash.c $(wildcard $(APP)/fonts/lv_font_zh*.c)

LCD349.exe: $(ui) $(APP)/app_ui.h $(APP)/user_config.h $(SIM)/desktop.h liblvgl.a $(SIM)/Makefile
	$(CC) $(CFLAGS) -I$(APP) -DLCD349_DESKTOP -Wall -static -mwindows $(ui) liblvgl.a -lgdi32 -o $@

ui216 := $(SIM)/desktop.c $(SIM)/amoled216/offline.c $(APP216)/app_ui.c $(APP216)/hjh_splash.c $(wildcard $(APP216)/lv_font_zh*.c)
LCD216.exe: $(ui216) $(APP216)/app_ui.h $(APP216)/user_config.h $(APP216)/wifi_mgr.h $(APP216)/modbus_slave.h \
            $(SIM)/desktop.h $(SIM)/amoled216/esp_err.h liblvgl.a $(SIM)/Makefile
	$(CC) $(CFLAGS) -I$(APP216) -I$(SIM)/amoled216 -DLCD216_DESKTOP -Wall -static -mwindows $(ui216) liblvgl.a -lgdi32 -o $@

liblvgl.a: $(obj)
	$(file >objects.txt,$^)
	ar rcs $@ @objects.txt

$(obj): $(SIM)/Makefile
