/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * CAF Audio (audio-kernel-legacy.lnx.6.12.r1-rel) + TI TAS2562 SmartAmp
 * configuration for Samsung Galaxy Tab S6 Lite 2022 (SM-P613 / atoll / sm7125).
 */
#ifndef _P613_AUDIO_AUTOCONF_H
#define _P613_AUDIO_AUTOCONF_H

#define CONFIG_PINCTRL_LPI 1
#define CONFIG_AUDIO_EXT_CLK 1
#define CONFIG_SND_SOC_WCD9XXX_V2 1
#define CONFIG_SND_SOC_WCD_MBHC 1
#define CONFIG_WCD9XXX_CODEC_CORE_V2 1
#define CONFIG_MSM_CDC_PINCTRL 1
#define CONFIG_MSM_QDSP6V2_CODECS 1
#define CONFIG_MSM_QDSP6_APRV2_RPMSG 1
#define CONFIG_SND_SOC_MSM_QDSP6V2_INTF 1
#define CONFIG_MSM_ADSP_LOADER 1
#define CONFIG_REGMAP_SWR 1
#define CONFIG_MSM_QDSP6_SSR 1
#define CONFIG_MSM_QDSP6_PDR 1
#define CONFIG_MSM_QDSP6_NOTIFIER 1
#define CONFIG_SND_SOC_MSM_HOSTLESS_PCM 1
#define CONFIG_SOUNDWIRE 1
#define CONFIG_SOUNDWIRE_MSTR_CTRL 1
#define CONFIG_SND_SOC_WCD_MBHC_ADC 1
#define CONFIG_SND_SOC_QDSP6V2 1
#define CONFIG_QTI_PP 1
#define CONFIG_SND_HWDEP_ROUTING 1
#define CONFIG_SND_SOC_MSM_STUB 1
#define CONFIG_MSM_AVTIMER 1
#define CONFIG_SND_SOC_BOLERO 1
#define CONFIG_VA_MACRO 1
#define CONFIG_RX_MACRO 1
#define CONFIG_TX_MACRO 1
#define CONFIG_SND_SOC_WCD_IRQ 1
#define CONFIG_SND_SOC_WCD938X 1
#define CONFIG_SND_SOC_WCD938X_SLAVE 1
#define CONFIG_SND_SOC_KONA 1
#define CONFIG_SND_EVENT 1
#define CONFIG_DIGITAL_CDC_RSC_MGR 1
/* Keep TDM/MI2S routing controls enabled (mmul2_mixer_controls QUIN_MI2S_TX) */
#define CONFIG_AUXPCM_DISABLE 1

/* TI TAS2562 SmartAmp (dual stereo on QUIN_MI2S_RX / VI-feedback on QUIN_MI2S_TX) */
#define CONFIG_SND_SOC_TAS256x 1
#define CONFIG_TAS256X_REGMAP 1
#define CONFIG_TAS256X_CODEC 1
#define CONFIG_TAS256X_MISC 1
#define CONFIG_TAS25XX_ALGO 1
#define CONFIG_TAS25XX_CALIB_VAL_BIG 1
#define CONFIG_PLATFORM_QCOM 1

/* Linux 7.0+ ASoC helper renames (only expanded at call sites in audio-kernel) */
#define snd_soc_component_get_dapm(c)		snd_soc_component_to_dapm(c)
#define snd_soc_component_get_bias_level(c)	snd_soc_dapm_get_bias_level(snd_soc_component_to_dapm(c))
#define snd_soc_kcontrol_component(k)		((struct snd_soc_component *)snd_kcontrol_chip(k))
#define snd_soc_dapm_kcontrol_widget(k)		snd_soc_dapm_kcontrol_to_widget(k)
#define SND_SOC_DAIFMT_CBS_CFS			SND_SOC_DAIFMT_CBC_CFC
#define SND_SOC_DAIFMT_CBM_CFM			SND_SOC_DAIFMT_CBP_CFP
#define SND_SOC_DAIFMT_CBS_CFM			SND_SOC_DAIFMT_CBC_CFP
#define SND_SOC_DAIFMT_CBM_CFS			SND_SOC_DAIFMT_CBP_CFC

#endif /* _P613_AUDIO_AUTOCONF_H */
