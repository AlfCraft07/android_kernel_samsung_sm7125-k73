ccflags-y += -I$(srctree)/drivers/soc/qcom/securemsm \
             -I$(srctree)/drivers/soc/qcom/securemsm/linux \
             -I$(srctree)/drivers/soc/qcom/securemsm/include/uapi \
             -I$(srctree)/drivers/soc/qcom/securemsm/include/uapi/linux

obj-$(CONFIG_QSEECOM) += qseecom_mod.o
qseecom_mod-y := qseecom/qseecom.o
qseecom_mod-$(CONFIG_COMPAT) += qseecom/qseecom_32bit_impl.o

obj-$(CONFIG_QTI_TZ_LOG) += tz_log/tz_log.o
