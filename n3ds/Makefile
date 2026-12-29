# New 3DS shell for Black 2 and White 2.
# Uses devkitARM's compiler, libctru and 3dsx.specs.
# PBW2_LOCAL_SYSBASE=1 links devkitPro's libsysbase plus compat/syscall_shim.c
# PBW2_LINK_GAME=1 links compiled pokebw2 objects as Pbw2_GameMain (shell keeps main).

.DEFAULT_GOAL := all

ifeq ($(strip $(DEVKITPRO)),)
$(error Set DEVKITPRO, for example /opt/devkitpro)
endif
ifeq ($(strip $(DEVKITARM)),)
DEVKITARM := $(DEVKITPRO)/devkitARM
endif

ifneq ($(wildcard $(DEVKITARM)/bin/arm-none-eabi-gcc),)
CC := $(DEVKITARM)/bin/arm-none-eabi-gcc
else
CC := arm-none-eabi-gcc
endif

CTRULIB ?= $(DEVKITPRO)/libctru
ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
ARCH_OK := $(shell echo 'int x;' | $(CC) $(ARCH) -c -x c - -o /dev/null 2>/dev/null && echo yes)
ifneq ($(ARCH_OK),yes)
ARCH := -march=armv6k+fp -mtune=mpcore -mfloat-abi=hard -mtp=soft
endif

# Build number: the port's first commit on main (8a14530b3) was build 47,
# and each merge to main adds one, so it counts itself. Either value can be
# overridden on the command line; without git history the number is 0.
PBW2_BUILD_BASE_COMMIT := 8a14530b3890e6f7e5c747c8ffdf61a645b5d629
PBW2_BUILD_BASE_NUMBER := 47
PBW2_BUILD_COMMIT ?= $(or $(shell git rev-parse --short HEAD 2>/dev/null),unknown)
PBW2_BUILD_MERGES := $(shell git rev-list --count --first-parent $(PBW2_BUILD_BASE_COMMIT)..HEAD 2>/dev/null)
PBW2_BUILD_NUMBER ?= $(if $(PBW2_BUILD_MERGES),$(shell expr $(PBW2_BUILD_BASE_NUMBER) + $(PBW2_BUILD_MERGES)),0)
PBW2_BUILD_COMMIT := $(PBW2_BUILD_COMMIT)
PBW2_BUILD_NUMBER := $(PBW2_BUILD_NUMBER)
CFLAGS := -DPBW2_BUILD_COMMIT=\"$(PBW2_BUILD_COMMIT)\" -DPBW2_BUILD_NUMBER=$(PBW2_BUILD_NUMBER) -g -O2 -Wall -Wno-unused-function -mword-relocations -ffunction-sections -fdata-sections \
	$(ARCH) -D__3DS__ -DPBW2_N3DS \
	-I$(CURDIR)/../build/n3ds -I$(CURDIR)/include -I$(CURDIR)/source -I$(CURDIR)/nitro \
	-iquote$(CURDIR)/../include -I$(CURDIR)/../lib/nitro/include -I$(CURDIR)/../lib/twl/include \
	-I$(CTRULIB)/include $(PBW2_EXTRA_INC)
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections
# The b2 / w2 targets pass BUILD; a test target run on its own
# (make test-input) builds into build/test.
BUILD ?= build/test
ifeq ($(PBW2_LINK_GAME),1)
endif
LIBPATHS := -L$(CTRULIB)/lib
# PBW2_NO_SPEEDUP=1 skips osSetSpeedupEnable: emulator-only test builds.
# Azahar/Lotus abort on the guest's ConfigureNew3DSCPU request, so the
# shipped build keeps speedup on and this flag is only for emu testing.
ifeq ($(PBW2_NO_SPEEDUP),1)
CFLAGS += -DPBW2_NO_SPEEDUP=1
endif
ifeq ($(PBW2_LOCAL_SYSBASE),1)
CFLAGS += -I$(CURDIR)/compat
LIBPATHS += -L$(PBW2_SYSBASE)
LIBS := -Wl,--start-group -lctru -lsysbase -lc -lm -Wl,--end-group
SHIM := compat/syscall_shim.c
else
LIBS := -lctru -lm
SHIM :=
endif

SHELL_SRC := source/main.c source/log.c source/workers.c source/audio.c source/save_shim.c \
	source/settings.c source/config.c source/speedcheck.c source/save_backup.c source/fps_overlay.c source/present.c source/input.c source/io_thread.c source/game_present.c source/hang_watch.c \
	source/net_soc.c source/net_check.c \
	nitro/os_host.c nitro/rtc_host.c nitro/fs_host.c nitro/gx_host.c nitro/host.c \
	nitro/title_pic.c $(SHIM)

# The ARM7 sound driver objects (nitro/snd7, setting audio_driver): the game
# links them below; test-snd7 runs them alone.
SND7_SRC := $(wildcard nitro/snd7/src/*.c) nitro/snd7/snd7_host.c nitro/snd7/snd7_bios.c
SND7_OBJS := $(patsubst nitro/snd7/%.c,$(BUILD)/snd7/%.o,$(SND7_SRC))
SND7_CFLAGS := -g -O2 -Wall -Wno-unused-function -Wno-unused-but-set-variable -Wno-maybe-uninitialized \
	-Wno-compare-distinct-pointer-types -mword-relocations -ffunction-sections -fdata-sections -fno-strict-aliasing \
	$(ARCH) -D__3DS__ -I$(CURDIR)/nitro/snd7/include -include snd7_rename.h

$(BUILD)/snd7/%.o: nitro/snd7/%.c $(wildcard nitro/snd7/include/*.h nitro/snd7/include/nitro/*.h nitro/snd7/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(SND7_CFLAGS) -c $< -o $@
# See HW_MAIN_MEM in nitro/snd7/include/snd7_host_types.h.
$(BUILD)/snd7/src/SND_command.o: SND7_CFLAGS += -DSND7_HW_MAIN_MEM=0x00100000


ifeq ($(PBW2_LINK_GAME),1)
GAME_SYM := $(shell echo $(GAME) | tr A-Z a-z)
LIB_GAME_G2D := \
	g2d_Load.o g2d_NCG_load.o g2d_NCL_load.o g2d_NSC_load.o g2d_NAN_load.o g2d_NCE_load.o g2d_NMC_load.o \
	g2d_Animation.o g2d_CellAnimation.o g2d_CellTransferManager.o g2d_Image.o g2d_MultiCellAnimation.o \
	g2d_Node.o g2d_OAM.o g2d_OamSoftwareSpriteDraw.o g2d_Renderer.o g2d_RendererCore.o g2d_SRTControl.o \
	g2d_PaletteTable.o g2di_Mtx32.o g2di_VRamLocation.o
LIB_GAME_GFD := \
	gfd_VramTransferManager.o gfd_FramePlttVramMan.o gfd_FrameTexVramMan.o gfd_LinkedListPlttVramMan.o \
	gfd_LinkedListTexVramMan.o gfd_PlttVramMan.o gfd_TexVramMan.o gfdi_LinkedListVramMan_Common.o
LIB_GAME_G3D := \
	res_struct_accessor.o res_struct_accessor_anm.o kernel.o mem.o anm.o glbstate.o util.o \
	nsbca.o nsbma.o nsbta.o nsbtp.o nsbva.o sbc.o cgtool.o basic.o maya.o si3d.o 3dsmax.o xsi.o
LIB_GAME_SPL := spl_anim.o spl_behavior.o spl_draw.o spl_emit.o spl_emitter.o spl_list.o spl_manager.o spl_random.o
LIB_GAME_OBJS := \
	../build/n3ds/$(GAME_SYM)/obj/lib/nitro/src/snd/snd_util.o \
	../build/n3ds/$(GAME_SYM)/obj/lib/nitro/src/gx/gx_load2d.o \
	$(foreach size,22 33 43 44,../build/n3ds/$(GAME_SYM)/obj/lib/nitro/src/fx/fx_mtx$(size).o) \
	$(foreach o,$(LIB_GAME_G2D),../build/n3ds/$(GAME_SYM)/obj/lib/nnsys/src/g2d/$(o)) \
	$(foreach o,$(LIB_GAME_GFD),../build/n3ds/$(GAME_SYM)/obj/lib/nnsys/src/gfd/$(o)) \
	$(foreach o,$(LIB_GAME_G3D),../build/n3ds/$(GAME_SYM)/obj/lib/nnsys/src/g3d/$(o)) \
	$(foreach o,$(LIB_GAME_SPL),../build/n3ds/$(GAME_SYM)/obj/lib/spl/src/$(o))
CFLAGS += -DPBW2_LINK_GAME=1 -iquote$(BUILD) -iquote$(CURDIR)/../build/include/generated
NOTE_LISTS := $(addprefix ../generated/,$(addsuffix .txt,species zones abilities natures moves items))
$(BUILD)/note_labels.h: ../scripts/n3ds_note_labels.py ../tools/data/gen_constants.py $(NOTE_LISTS)
	python3 -X utf8 $< $@
$(BUILD)/$(TARGET).elf: $(BUILD)/note_labels.h source/field_notes.h source/battle_notes.h
CFLAGS += $(shell for d in $(CURDIR)/../lib/*/include; do echo -I$$d; done)
SHELL_SRC += source/net_cps.c source/game_thread.c source/follower.c source/follower_behaviour.c source/celebrate.c source/play_qol.c source/battle60.c source/hunt.c source/companion.c source/field_wild.c nitro/mi_host.c nitro/ic_dc_host.c \
	nitro/os_more_host.c nitro/os_thread_host.c nitro/os_message_host.c nitro/rom_header_host.c nitro/pm_host.c nitro/pxi_host.c \
	nitro/pxi_service.c nitro/cp_div_host.c nitro/nvram_host.c nitro/dtcm_host.c nitro/link_syms.c nitro/overlay_host.c nitro/scene.c \
	nitro/overlay_ids.c nitro/overlay_id_decode_gen.c nitro/nitro_stubs.c nitro/nns_title_stubs.c nitro/title_link_syms.c nitro/dsprot_host.c \
	nitro/g3_gx_stub.c nitro/fx_host.c nitro/link_stubs.c nitro/proc_stubs.c nitro/net_stubs.c \
	nitro/snd_silent.c nitro/strm_pcm.c nitro/snd_arc.c nitro/wave_out.c nitro/seq_player.c nitro/mic_stub.c nitro/mb_stub.c nitro/wm_stub.c nitro/twl_stub.c nitro/pad_host.c nitro/vram_host.c nitro/vram_dma.c nitro/affine_track.c nitro/ds2d_compose.c nitro/gpu_compose.c nitro/net_bottom.c \
	nitro/g3_intercept.c nitro/g3_gecom_host.c nitro/g3_raster.c nitro/g3_replay.c nitro/game_text.c nitro/wide_layout.c nitro/gc_atlas.c
GAME_RSP := $(CURDIR)/../build/n3ds/$(shell echo $(GAME) | tr A-Z a-z)/game_objects.rsp
# DS interrupt masking cannot protect a queue shared by libctru workers.
GAME_WRAPPED := OS_SendMessage OS_JamMessage OS_ReadMessage OS_ReceiveMessage \
	OS_LockMutex OS_TryLockMutex OS_UnlockMutex OSi_UnlockAllMutex
GAME_LDFLAGS := @$(GAME_RSP) $(foreach f,$(GAME_WRAPPED),-Wl,--wrap=$(f))
# Setting audio_driver = ORIGINAL (nitro/snd_driver7.c). The NitroSDK ARM7
# sound driver from pret/pokediamond's decompilation (nitro/snd7/src, see
# THIRD_PARTY.md) builds with its own headers and an Snd7_ prefix on every
# global name. The decomp's own NitroSystem player objects link a second
# time as OrigNNS_* (objcopy, nitro/snd7/orignns.syms) beside seq_player.c,
# and ld --wrap sends the game's NNS calls to whichever the setting picks.
ORIGNNS_OBJS := $(foreach o,snd_player snd_arc_player snd_fader snd_seqdata snd_arc_loader snd_waveout snd_resource_mgr,$(BUILD)/orignns/$(o).o)
SND_DRIVER_OBJS := $(SND7_OBJS) $(ORIGNNS_OBJS) ../build/n3ds/$(GAME_SYM)/obj/lib/nitro/src/snd/snd_interface.o
SND_DRIVER_WRAPPED := NNS_SndInit NNS_SndMain NNS_SndUpdateDriverInfo SeqPlayer_ReadTracks SeqPlayer_ReleaseArchiveFile \
	NNS_SndArcPlayerSetup NNS_SndArcPlayerStartSeq NNS_SndArcPlayerStartSeqEx NNS_SndHandleInit NNS_SndHandleReleaseSeq \
	NNS_SndPlayerCountPlayingSeqByPlayerNo NNS_SndPlayerCountPlayingSeqBySeqNo NNS_SndPlayerGetTick \
	NNS_SndPlayerMoveVolume NNS_SndPlayerPause NNS_SndPlayerReadDriverTrackInfo NNS_SndPlayerSetAllocatableChannel \
	NNS_SndPlayerSetChannelPriority NNS_SndPlayerSetInitialVolume NNS_SndPlayerSetPlayableSeqCount \
	NNS_SndPlayerSetPlayerVolume NNS_SndPlayerSetTempoRatio NNS_SndPlayerSetTrackModDepth NNS_SndPlayerSetTrackModSpeed \
	NNS_SndPlayerSetTrackMute NNS_SndPlayerSetTrackMuteEx NNS_SndPlayerSetTrackPan NNS_SndPlayerSetTrackPitch \
	NNS_SndPlayerSetTrackVolume NNS_SndPlayerSetVolume NNS_SndPlayerStopSeq \
	NNS_SndArcLoadGroup NNS_SndArcLoadSeq NNS_SndArcLoadSeqEx NNS_SndArcLoadWaveArc \
	NNS_SndWaveOutAllocChannel NNS_SndWaveOutFreeChannel NNS_SndWaveOutStart NNS_SndWaveOutStop \
	NNS_SndWaveOutIsPlaying NNS_SndWaveOutSetVolume NNS_SndWaveOutSetSpeed NNS_SndWaveOutWaitForChannelStop
SND_DRIVER_WRAP := $(foreach f,$(SND_DRIVER_WRAPPED),-Wl,--wrap=$(f))
SHELL_SRC += nitro/snd_driver7.c

$(BUILD)/orignns/%.o: ../build/n3ds/$(GAME_SYM)/obj/lib/nnsys/src/snd/%.o nitro/snd7/orignns.syms
	@mkdir -p $(dir $@)
	$(DEVKITARM)/bin/arm-none-eabi-objcopy --redefine-syms=nitro/snd7/orignns.syms $< $@
ifneq ($(PBW2_GPU_GEOMETRY),0)
CFLAGS += -DPBW2_GPU_GEOMETRY
SHELL_SRC += nitro/g3_pica.c nitro/fps60.c
GPU_SHADER := $(BUILD)/g3_pass.o $(BUILD)/g3_mid.o
LIBS := -lcitro3d $(LIBS)
.PHONY: test-g3
test-g3: $(BUILD)/g3_fidelity.3dsx

G3_TEST_SRC := tests/g3_fidelity.c nitro/g3_pica.c nitro/g3_intercept.c nitro/g3_raster.c nitro/g3_replay.c nitro/ds2d_compose.c nitro/gpu_compose.c nitro/fps60.c \
	nitro/vram_host.c nitro/vram_dma.c nitro/affine_track.c nitro/cp_div_host.c nitro/fx_host.c nitro/game_text.c \
	nitro/wide_layout.c nitro/scene.c nitro/gc_atlas.c source/workers.c
G3_TEST_MTX := $(foreach size,43 44,../build/n3ds/$(GAME_SYM)/obj/lib/nitro/src/fx/fx_mtx$(size).o)
$(BUILD)/g3_fidelity.elf: $(G3_TEST_SRC) $(G3_TEST_MTX) $(GPU_SHADER)
	$(CC) $(CFLAGS) $(GAMEFLAGS) -DPBW2_G3_SELFCHECK $^ $(LDFLAGS) -Wl,--wrap=PbW2_PicaFinish,--wrap=C3D_TexInitWithParams $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/g3_fidelity.3dsx: $(BUILD)/g3_fidelity.elf
	3dsxtool $< $@

# The same suite with every raster command deferred (g3_thread=1): it
# must print the same results as test-g3.
.PHONY: test-g3-defer
test-g3-defer: $(BUILD)/g3_fidelity_defer.3dsx
$(BUILD)/g3_fidelity_defer.elf: $(G3_TEST_SRC) $(G3_TEST_MTX) $(GPU_SHADER)
	$(CC) $(CFLAGS) $(GAMEFLAGS) -DPBW2_G3_SELFCHECK -DPBW2_G3_DEFER_DEFAULT=1 $^ $(LDFLAGS) -Wl,--wrap=PbW2_PicaFinish,--wrap=C3D_TexInitWithParams $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/g3_fidelity_defer.3dsx: $(BUILD)/g3_fidelity_defer.elf
	3dsxtool $< $@

# And with the worker thread (g3_thread=2).
.PHONY: test-g3-thread
test-g3-thread: $(BUILD)/g3_fidelity_thread.3dsx
$(BUILD)/g3_fidelity_thread.elf: $(G3_TEST_SRC) $(G3_TEST_MTX) $(GPU_SHADER)
	$(CC) $(CFLAGS) $(GAMEFLAGS) -DPBW2_G3_SELFCHECK -DPBW2_G3_DEFER_DEFAULT=2 $^ $(LDFLAGS) -Wl,--wrap=PbW2_PicaFinish,--wrap=C3D_TexInitWithParams $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/g3_fidelity_thread.3dsx: $(BUILD)/g3_fidelity_thread.elf
	3dsxtool $< $@

.PHONY: test-follower
test-follower: $(BUILD)/follower_native.3dsx

$(BUILD)/follower_native.elf: tests/follower_native.c source/follower.c
	$(CC) $(CFLAGS) $(GAMEFLAGS) $< $(LDFLAGS) $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/follower_native.3dsx: $(BUILD)/follower_native.elf
	3dsxtool $< $@

# Visible wild Pokemon: contact, Repel, story partner, roamer/N flags and
# the setting-off path. Uses the game's own map_attr.c tile predicates.
.PHONY: test-field-wild
test-field-wild: $(BUILD)/field_wild.3dsx

FIELD_WILD_ATTR := ../build/n3ds/$(GAME_SYM)/obj/src/field/map/map_attr.o
$(BUILD)/field_wild.elf: tests/field_wild.c source/field_wild.c $(FIELD_WILD_ATTR)
	$(CC) $(CFLAGS) $(GAMEFLAGS) $< $(FIELD_WILD_ATTR) $(LDFLAGS) $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/field_wild.3dsx: $(BUILD)/field_wild.elf
	3dsxtool $< $@
endif
else
SHELL_SRC += ../lib/nitro/src/rtc/rtc_convert.c
GAME_LDFLAGS :=
endif

.PHONY: all b2 w2 headers game-objects link-rsp check clean
.PHONY: home-menu-art
BT ?= bannertool
home-menu-art:
	@case "$(GAME)" in \
		BLACK2) game="Black 2"; directory=black2 ;; \
		WHITE2) game="White 2"; directory=white2 ;; \
		*) echo "Set GAME=BLACK2 or GAME=WHITE2" >&2; exit 1 ;; \
	esac; \
	python3 ../scripts/n3ds_home_menu_art.py "$(ROM)" "build/home-menu/$$directory" --game "$$game" --bannertool "$(BT)"

.PHONY: test-input
test-input: $(BUILD)/input_capture.3dsx

INPUT_TEST_SRC := tests/input_capture.c source/input.c source/settings.c source/config.c
INPUT_TEST_WRAP := -Wl,--wrap=hidScanInput,--wrap=hidKeysDown,--wrap=hidKeysHeld,--wrap=hidKeysUp,--wrap=hidCircleRead
$(BUILD)/input_capture.elf: $(INPUT_TEST_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -UPBW2_LINK_GAME -UPBW2_GPU_GEOMETRY $^ $(LDFLAGS) $(INPUT_TEST_WRAP) $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/input_capture.3dsx: $(BUILD)/input_capture.elf
	3dsxtool $< $@

.PHONY: test-present
test-present: $(BUILD)/present_blit.3dsx

$(BUILD)/present_blit.elf: tests/present_blit.c source/present.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DPBW2_LINK_GAME -I$(CURDIR)/../lib/nnsys/include $^ $(LDFLAGS) $(LIBPATHS) $(LIBS) \
		-Wl,--wrap=gfxGetFramebuffer,--wrap=gfxFlushBuffers,--wrap=GSPGPU_FlushDataCache -o $@

$(BUILD)/present_blit.3dsx: $(BUILD)/present_blit.elf
	3dsxtool $< $@

.PHONY: test-rtc
test-rtc: $(BUILD)/rtc_cache.3dsx

RTC_TEST_SRC := tests/rtc_cache.c nitro/rtc_host.c nitro/mi_host.c
RTC_TEST_OBJS := ../build/n3ds/black2/obj/lib/nitro/src/rtc/rtc_convert.o \
	../build/n3ds/black2/obj/src/gfl/rtc_cache.o
$(BUILD)/rtc_cache.elf: $(RTC_TEST_SRC) $(RTC_TEST_OBJS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $^ $(LDFLAGS) -Wl,--wrap=osGetTime $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/rtc_cache.3dsx: $(BUILD)/rtc_cache.elf
	3dsxtool $< $@

.PHONY: test-wave
test-wave: $(BUILD)/wave_out.3dsx

WAVE_TEST_SRC := tests/wave_out.c nitro/wave_out.c
WAVE_TEST_WRAP := -Wl,--wrap=ndspChnWaveBufAdd,--wrap=ndspChnWaveBufClear,--wrap=ndspChnSetFormat \
	-Wl,--wrap=ndspChnSetInterp,--wrap=ndspChnSetRate,--wrap=ndspChnSetMix,--wrap=ndspChnGetSamplePos,--wrap=DSP_FlushDataCache
$(BUILD)/wave_out.elf: $(WAVE_TEST_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DPBW2_LINK_GAME -I$(CURDIR)/../lib/nnsys/include $^ $(LDFLAGS) $(WAVE_TEST_WRAP) $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/wave_out.3dsx: $(BUILD)/wave_out.elf
	3dsxtool $< $@

.PHONY: test-seq-voices
test-seq-voices: $(BUILD)/seq_voices.3dsx

$(BUILD)/seq_voices.elf: tests/seq_voices.c nitro/seq_player.c ../lib/nitro/src/snd/snd_util.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -DPBW2_LINK_GAME -I$(CURDIR)/../lib/nnsys/include $< ../lib/nitro/src/snd/snd_util.c $(LDFLAGS) $(LIBPATHS) $(LIBS) -o $@

$(BUILD)/seq_voices.3dsx: $(BUILD)/seq_voices.elf
	3dsxtool $< $@

.PHONY: test-snd7
test-snd7: $(BUILD)/snd7_driver.3dsx

$(BUILD)/snd7/tests/snd7_driver.o: tests/snd7_driver.c nitro/snd7/snd7_host.h
	@mkdir -p $(dir $@)
	$(CC) $(SND7_CFLAGS) -I$(CURDIR)/nitro/snd7 -c $< -o $@

$(BUILD)/snd7_driver.elf: $(BUILD)/snd7/tests/snd7_driver.o $(SND7_OBJS) ../lib/nitro/src/snd/snd_util.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c ../lib/nitro/src/snd/snd_util.c -o $(BUILD)/snd7/tests/arm9_snd_util.o
	$(CC) $(filter %.o,$^) $(BUILD)/snd7/tests/arm9_snd_util.o $(LDFLAGS) $(LIBPATHS) $(LIBS) -lm -o $@

$(BUILD)/snd7_driver.3dsx: $(BUILD)/snd7_driver.elf
	3dsxtool $< $@

all: check headers game-objects b2 w2

check:
	python3 $(CURDIR)/../scripts/check_delinks.py

headers:
	python3 $(CURDIR)/../scripts/n3ds_headers.py

game-objects: headers
	python3 $(CURDIR)/../scripts/n3ds_overlay_id_decode.py
	python3 $(CURDIR)/../scripts/n3ds_game_objects.py

link-rsp: game-objects
	python3 $(CURDIR)/../scripts/n3ds_link_closure.py

b2: game-objects
	$(MAKE) --no-print-directory one GAME=BLACK2 TARGET=black2_3ds BUILD=build/b2

w2: game-objects
	$(MAKE) --no-print-directory one GAME=WHITE2 TARGET=white2_3ds BUILD=build/w2

ifeq ($(GAME),BLACK2)
GAMEFLAGS := -DPBW2_BLACK2 -DBLACK2
else ifeq ($(GAME),WHITE2)
GAMEFLAGS := -DPBW2_WHITE2 -DWHITE2
endif

one: $(BUILD)/$(TARGET).3dsx

$(BUILD)/$(TARGET).3dsx: $(BUILD)/$(TARGET).elf
	3dsxtool $< $@
	python3 $(CURDIR)/../scripts/n3ds_check_3dsx_reloc.py $<
	@echo built $@

$(BUILD)/$(TARGET).elf: $(SHELL_SRC) $(GPU_SHADER) $(SND_DRIVER_OBJS) include/pbw2_port.h ../build/n3ds/pbw2_build_status.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(GAMEFLAGS) $(SHELL_SRC) $(GPU_SHADER) $(SND_DRIVER_OBJS) $(LDFLAGS) $(SND_DRIVER_WRAP) $(GAME_LDFLAGS) $(LIB_GAME_OBJS) $(LIBPATHS) $(LIBS) \
		-Wl,-Map,$(BUILD)/$(TARGET).map -o $@

$(BUILD)/g3_pass.o $(BUILD)/g3_mid.o: $(BUILD)/%.o: shaders/%.v.pica
	@mkdir -p $(BUILD)
	picasso -o $(BUILD)/$*.shbin $<
	cd $(BUILD) && arm-none-eabi-objcopy -I binary -O elf32-littlearm -B arm \
		--rename-section .data=.rodata,alloc,load,readonly,data,contents $*.shbin $*.o

clean:
	rm -rf build
