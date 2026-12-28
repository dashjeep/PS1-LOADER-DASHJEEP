EE_BIN = PS1_RETRO_DASHJEEP.elf
EE_OBJS = src/main.o src/cue_bin.o

GSKIT ?= $(PS2DEV)/gsKit

EE_INCS += -Iinclude -I$(GSKIT)/include -I$(PS2SDK)/ports/include
EE_LDFLAGS += -L$(GSKIT)/lib -L$(PS2SDK)/ports/lib
EE_LIBS += -lgskit_toolkit -lgskit -ldmakit -lpad -lpatches -lm -lc

all: $(EE_BIN)

clean:
	rm -f $(EE_BIN) $(EE_OBJS)

include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal
