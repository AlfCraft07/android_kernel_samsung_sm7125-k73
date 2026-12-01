# SPDX-License-Identifier: GPL-2.0-only
# Unified in-tree Kbuild for CAF audio-kernel (audio-kernel-legacy.lnx.6.12.r1-rel)
# + Samsung/TI TAS256x SmartAmp for SM-P613 (atoll / sm7125).

AUDIO_ROOT := $(srctree)/sound/soc/qcom/audio-kernel

ccflags-y += \
	-I$(AUDIO_ROOT)/include \
	-I$(AUDIO_ROOT)/include/uapi \
	-I$(AUDIO_ROOT)/asoc \
	-I$(AUDIO_ROOT)/asoc/codecs \
	-I$(AUDIO_ROOT)/asoc/codecs/tas256x \
	-I$(srctree)/drivers/pinctrl \
	-I$(srctree)/drivers/base/regmap \
	-include $(AUDIO_ROOT)/config/p613_autoconf.h \
	-D__linux__ \
	-Wno-unused-variable \
	-Wno-unused-function \
	-Wno-missing-prototypes \
	-Wno-format \
	-Wno-enum-conversion \
	-Wno-sometimes-uninitialized \
	-Wno-uninitialized

# Build order dictates built-in initcall order:
# 1. IPC (APRv2 over rpmsg)
obj-y += \
	ipc/apr.o \
	ipc/apr_v2.o \
	ipc/apr_tal_rpmsg.o

# 2. DSP (QDSP6v2, AFE, ADM, ASM, Voice, ION/DMA-BUF, PDR/SSR/Notifier, ADSP loader, Native Codecs)
obj-y += \
	dsp/audio_pdr.o \
	dsp/audio_notifier.o \
	dsp/audio_ssr.o \
	dsp/msm-audio-event-notify.o \
	dsp/audio_calibration.o \
	dsp/audio_cal_utils.o \
	dsp/q6adm.o \
	dsp/q6afe.o \
	dsp/q6asm.o \
	dsp/q6audio-v2.o \
	dsp/q6voice.o \
	dsp/q6core.o \
	dsp/q6common.o \
	dsp/rtac.o \
	dsp/q6lsm.o \
	dsp/adsp_err.o \
	dsp/msm_audio_ion.o \
	dsp/avtimer.o \
	dsp/digital-cdc-rsc-mgr.o \
	dsp/q6_init.o \
	dsp/adsp-loader.o \
	dsp/codecs/q6audio_v2.o \
	dsp/codecs/q6audio_v2_aio.o \
	dsp/codecs/audio_utils_aio.o \
	dsp/codecs/audio_utils.o \
	dsp/codecs/audio_native.o \
	dsp/codecs/aac_in.o \
	dsp/codecs/amrnb_in.o \
	dsp/codecs/amrwb_in.o \
	dsp/codecs/audio_aac.o \
	dsp/codecs/audio_alac.o \
	dsp/codecs/audio_amrnb.o \
	dsp/codecs/audio_amrwb.o \
	dsp/codecs/audio_amrwbplus.o \
	dsp/codecs/audio_ape.o \
	dsp/codecs/audio_evrc.o \
	dsp/codecs/audio_g711alaw.o \
	dsp/codecs/audio_g711mlaw.o \
	dsp/codecs/audio_hwacc_effects.o \
	dsp/codecs/audio_mp3.o \
	dsp/codecs/audio_multi_aac.o \
	dsp/codecs/audio_qcelp.o \
	dsp/codecs/audio_wma.o \
	dsp/codecs/audio_wmapro.o \
	dsp/codecs/evrc_in.o \
	dsp/codecs/g711alaw_in.o \
	dsp/codecs/g711mlaw_in.o \
	dsp/codecs/qcelp_in.o

# 3. SoC (snd_event, LPI pinctrl, SoundWire bus + master controller)
obj-y += \
	soc/snd_event.o \
	soc/pinctrl-lpi.o \
	soc/regmap-swr.o \
	soc/soundwire.o \
	soc/swr-mstr-ctrl.o

# 4. ASoC Codecs (WCD core, Bolero, WCD938x, Stub, HDMI RX, TI TAS256x SmartAmp)
obj-y += \
	asoc/codecs/wcd9xxx-core-init.o \
	asoc/codecs/msm-cdc-pinctrl.o \
	asoc/codecs/msm-cdc-supply.o \
	asoc/codecs/wcd-irq.o \
	asoc/codecs/wcd-clsh.o \
	asoc/codecs/wcdcal-hwdep.o \
	asoc/codecs/wcd9xxx-soc-init.o \
	asoc/codecs/audio-ext-clk-up.o \
	asoc/codecs/msm_stub.o \
	asoc/codecs/wcd-mbhc-v2.o \
	asoc/codecs/wcd-mbhc-adc.o \
	asoc/codecs/msm_hdmi_codec_rx.o \
	asoc/codecs/bolero/bolero-cdc.o \
	asoc/codecs/bolero/bolero-cdc-utils.o \
	asoc/codecs/bolero/bolero-cdc-regmap.o \
	asoc/codecs/bolero/bolero-cdc-tables.o \
	asoc/codecs/bolero/bolero-clk-rsc.o \
	asoc/codecs/bolero/va-macro.o \
	asoc/codecs/bolero/tx-macro.o \
	asoc/codecs/bolero/rx-macro.o \
	asoc/codecs/wcd938x/wcd938x.o \
	asoc/codecs/wcd938x/wcd938x-regmap.o \
	asoc/codecs/wcd938x/wcd938x-tables.o \
	asoc/codecs/wcd938x/wcd938x-mbhc.o \
	asoc/codecs/wcd938x/wcd938x-slave.o \
	asoc/codecs/tas256x/os_layer/src/tas256x-codec.o \
	asoc/codecs/tas256x/os_layer/src/tas256x-regmap.o \
	asoc/codecs/tas256x/physical_layer/src/tas256x.o \
	asoc/codecs/tas256x/logical_layer/src/tas256x-logic.o \
	asoc/codecs/tas256x/algo/src/tas25xx-algo-common.o \
	asoc/codecs/tas256x/algo/src/tas25xx-calib.o \
	asoc/codecs/tas256x/algo/src/tas25xx-algo-intf.o \
	asoc/codecs/tas256x/algo/platform/qcom/tas25xx-algo-qdsp-intf.o \
	asoc/codecs/tas256x/misc/tas256x-misc.o \
	asoc/codecs/tas256x/algo/src/tas25xx-calib-validation.o

# 5. ASoC Platform & Machine Driver (Kona/Atoll)
obj-y += \
	asoc/msm-audio-effects-q6-v2.o \
	asoc/msm-compress-q6-v2.o \
	asoc/msm-dai-fe.o \
	asoc/msm-dai-q6-hdmi-v2.o \
	asoc/msm-dai-q6-v2.o \
	asoc/msm-dai-stub-v2.o \
	asoc/msm-lsm-client.o \
	asoc/msm-pcm-afe-v2.o \
	asoc/msm-pcm-dtmf-v2.o \
	asoc/msm-pcm-hostless.o \
	asoc/msm-pcm-host-voice-v2.o \
	asoc/msm-pcm-loopback-v2.o \
	asoc/msm-pcm-q6-noirq.o \
	asoc/msm-pcm-q6-v2.o \
	asoc/msm-pcm-routing-v2.o \
	asoc/msm-pcm-routing-devdep.o \
	asoc/msm-pcm-voice-v2.o \
	asoc/msm-pcm-voip-v2.o \
	asoc/msm-qti-pp-config.o \
	asoc/platform_init.o \
	asoc/msm-common.o \
	asoc/kona.o
