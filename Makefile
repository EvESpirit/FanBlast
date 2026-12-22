PS5_HOST ?= 192.168.1.100
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

TARGET := FanBlast.elf

CFLAGS  := -O2 -march=znver2 -std=gnu17 -fPIC -fPIE \
           -ffunction-sections -fdata-sections \
           -Wall -Wextra -Werror
LDFLAGS := -Wl,--gc-sections -lkernel_sys

.PHONY: all clean deploy

all: $(TARGET)

fan_icc.o: fan_icc.c fan_icc.h
	$(CC) $(CFLAGS) -c -o $@ $<

main.o: main.c fan_icc.h
	$(CC) $(CFLAGS) -c -o $@ $<

$(TARGET): main.o fan_icc.o
	$(CC) -o $@ $^ $(LDFLAGS)
	$(STRIP) $@

clean:
	rm -f $(TARGET) *.o

deploy: $(TARGET)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(TARGET)
