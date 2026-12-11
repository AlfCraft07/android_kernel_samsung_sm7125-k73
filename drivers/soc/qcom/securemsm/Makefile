ccflags-y += -I$(srctree)/drivers/soc/qcom/securemsm \
             -I$(srctree)/drivers/soc/qcom/securemsm/linux

obj-$(CONFIG_QSEECOM) += qseecom_mod.o
qseecom_mod-y := qseecom/qseecom.o
qseecom_mod-$(CONFIG_COMPAT) += qseecom/qseecom_32bit_impl.o

obj-$(CONFIG_QCOM_SMCINVOKE) += smcinvoke/smcinvoke.o
obj-$(CONFIG_QTI_TZ_LOG)     += tz_log/tz_log.o