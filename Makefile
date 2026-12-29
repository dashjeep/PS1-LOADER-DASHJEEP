EE_BIN = PS1_RETRO_DASHJEEP.elf

IRX_GEN_DIR = irx_gen
IRX_OBJS = \
	$(IRX_GEN_DIR)/sio2man_irx.o \
	$(IRX_GEN_DIR)/padman_irx.o \
	$(IRX_GEN_DIR)/iomanX_irx.o \
	$(IRX_GEN_DIR)/bdm_irx.o \
	$(IRX_GEN_DIR)/bdmfs_fatfs_irx.o \
	$(IRX_GEN_DIR)/mx4sio_bd_irx.o

EE_OBJS = \
	src/main.o \
	src/cue_bin.o \
	src/ps1_bios.o \
	src/ps1_gpu.o \
	src/ps1_cdrom.o \
	src/ps1_pad.o \
	src/ps1_bus.o \
	src/ps1_cpu.o \
	$(IRX_OBJS)

GSKIT ?= $(PS2DEV)/gsKit
BIN2C ?= $(shell which bin2c 2>/dev/null || echo $(PS2SDK)/bin/bin2c)

SIO2MAN_IRX := $(firstword $(wildcard $(PS2SDK)/iop/irx/sio2man.irx $(PS2SDK)/iop/irx/freesio2.irx))
PADMAN_IRX  := $(firstword $(wildcard $(PS2SDK)/iop/irx/padman.irx $(PS2SDK)/iop/irx/freepad.irx))

EE_CFLAGS += -O3
EE_INCS += -Iinclude -I$(GSKIT)/include -I$(PS2SDK)/ports/include
EE_LDFLAGS += -L$(GSKIT)/lib -L$(PS2SDK)/ports/lib
EE_LIBS += -lgskit_toolkit -lgskit -ldmakit -lpad -lpatches -lm -lc

all: $(EE_BIN)

$(IRX_GEN_DIR)/sio2man_irx.c: $(SIO2MAN_IRX)
	@mkdir -p $(IRX_GEN_DIR)
	$(BIN2C) $< $@ sio2man_irx

$(IRX_GEN_DIR)/padman_irx.c: $(PADMAN_IRX)
	@mkdir -p $(IRX_GEN_DIR)
	$(BIN2C) $< $@ padman_irx

$(IRX_GEN_DIR)/iomanX_irx.c: $(PS2SDK)/iop/irx/iomanX.irx
	@mkdir -p $(IRX_GEN_DIR)
	$(BIN2C) $< $@ iomanX_irx

$(IRX_GEN_DIR)/bdm_irx.c: $(PS2SDK)/iop/irx/bdm.irx
	@mkdir -p $(IRX_GEN_DIR)
	$(BIN2C) $< $@ bdm_irx

$(IRX_GEN_DIR)/bdmfs_fatfs_irx.c: $(PS2SDK)/iop/irx/bdmfs_fatfs.irx
	@mkdir -p $(IRX_GEN_DIR)
	$(BIN2C) $< $@ bdmfs_fatfs_irx

$(IRX_GEN_DIR)/mx4sio_bd_irx.c: $(PS2SDK)/iop/irx/mx4sio_bd.irx
	@mkdir -p $(IRX_GEN_DIR)
	$(BIN2C) $< $@ mx4sio_bd_irx

clean:
	rm -f $(EE_BIN) $(EE_OBJS)
	rm -rf $(IRX_GEN_DIR)

include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal
