#
# Copyright (C) 2019-2026 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

LOCAL_PATH := device/samsung/universal7570-common

# Include path
TARGET_SPECIFIC_HEADER_PATH := $(LOCAL_PATH)/include

# AUDIO hal
BOARD_USE_ALP_AUDIO := false
BOARD_USE_SEIREN_AUDIO := false
BOARD_USE_COMMON_AUDIOHAL := true
BOARD_USE_SIPC_RIL := true
BOARD_USE_OFFLOAD_AUDIO := false
BOARD_USE_OFFLOAD_EFFECT := false
BOARD_USE_VNDSECRIL := true
BOARD_USE_SOUNDTRIGGER_HAL_EXYNOS := false

# Build flags
BUILD_BROKEN_DUP_RULES := true
BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES := true
BUILD_BROKEN_USES_BUILD_COPY_HEADERS := true

# Network Routing
TARGET_IGNORES_FTP_PPTP_CONNTRACK_FAILURE := true

# Firmware
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true
AB_OTA_UPDATER := false

# Platform
BOARD_VENDOR := samsung
TARGET_BOOTLOADER_BOARD_NAME := universal7570
TARGET_BOARD_PLATFORM := exynos5
TARGET_SOC := exynos7570
TARGET_SOC_BASE := exynos7870
TARGET_LINUX_KERNEL_VERSION := 3.18
BOARD_USES_EXYNOS_GRALLOC_VERSION := 3
BOARD_USES_EXYNOS5_COMMON_GRALLOC := true
BOARD_USES_ALIGN_RESTRICTION := true
BOARD_USES_SCALER_M2M1SHOT := true
BOARD_USES_DECON_64BIT_ADDRESS := true
BOARD_HDMI_INCAPABLE := true
BOARD_USES_VPP := true
BOARD_HWC_VERSION := libhwc1
ifneq ($(TARGET_DISABLE_ARM32_MONOLITH_FEATURES),true)
include hardware/samsung_slsi-linaro/config/BoardConfigCommon.mk
else
BOARD_USES_DT := true
TARGET_RECOVERY_UI_BRIGHTNESS_FILE := /sys/class/backlight/panel/brightness
TARGET_RECOVERY_UI_MAX_BRIGHTNESS_FILE := /sys/class/backlight/panel/max_brightness
endif

# Architecture (arm64-only)
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_ABI2 :=
TARGET_CPU_VARIANT := cortex-a53
TARGET_CPU_VARIANT_RUNTIME := cortex-a53

# Binder
TARGET_BOARD_SUFFIX := _64

# Bootimage
BOARD_CUSTOM_BOOTIMG := true
BOARD_CUSTOM_BOOTIMG_MK := device/samsung/universal7570-common/mkbootimg.mk
BOARD_MKBOOTIMG_ARGS := --kernel_offset 0x00008000 --ramdisk_offset 0x01000000 --tags_offset 0x00000100
BOARD_KERNEL_BASE := 0x10000000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_KERNEL_IMAGE_NAME := Image
BOARD_KERNEL_SEPARATED_DT := true
TARGET_CUSTOM_DTBTOOL := dtbhtoolExynos

# Kernel GCC 4.9 toolchain (3.18.140)
KERNEL_GCC_49 := $(abspath prebuilts/gcc/linux-x86/aarch64/aarch64-linux-android-4.9/bin/aarch64-linux-android-)
KERNEL_CROSS_COMPILE := CROSS_COMPILE=$(KERNEL_GCC_49)
KERNEL_CC := CC="$(KERNEL_GCC_49)gcc" LD="$(KERNEL_GCC_49)ld"

TARGET_KERNEL_ADDITIONAL_FLAGS := \
    HOSTCC=clang \
    HOSTCXX=clang++ \
    HOSTCFLAGS="--sysroot=$(abspath prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8/sysroot) --gcc-toolchain=$(abspath prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8) -I$(abspath prebuilts/kernel-build-tools/linux-x86/include) -fuse-ld=lld --rtlib=compiler-rt -Wno-unused-command-line-argument"

TARGET_KERNEL_ARCH := arm64
TARGET_KERNEL_HEADER_ARCH := arm64
TARGET_KERNEL_CLANG_COMPILE := false
TARGET_KERNEL_SOURCE := kernel/samsung/exynos7570

# USB gadget controller exposed by the Exynos 7570 DT.
$(call soong_config_set,samsungUsbGadgetVars,gadget_name,13600000.dwc3)

# HIDL / VINTF
DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE += \
    $(LOCAL_PATH)/configs/framework_compatibility_matrix.xml \
    hardware/samsung/vintf/samsung_framework_compatibility_matrix.xml
DEVICE_MATRIX_FILE := $(LOCAL_PATH)/configs/compatibility_matrix.xml
PRODUCT_ENFORCE_VINTF_MANIFEST_OVERRIDE := true

# Filesystem & Partitions (system-as-root with /system/vendor, no separate /vendor partition)
BOARD_HAS_LARGE_FILESYSTEM := true
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true
TARGET_FS_CONFIG_GEN := $(LOCAL_PATH)/config.fs

BOARD_BOOTIMAGE_PARTITION_SIZE ?= 33554432
BOARD_RECOVERYIMAGE_PARTITION_SIZE ?= 39845888
BOARD_CACHEIMAGE_PARTITION_SIZE ?= 209715200
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_FLASH_BLOCK_SIZE := 4096
BOARD_ROOT_EXTRA_FOLDERS := efs cpefs metadata

# Vendor lives inside /system/vendor (stock Exynos 7570 PIT has no /vendor partition)
TARGET_COPY_OUT_VENDOR := system/vendor

# APEX
DEXPREOPT_GENERATE_APEX_IMAGE := true

# Audio
USE_XML_AUDIO_POLICY_CONF := 1
$(call soong_config_set_bool,android_hardware_audio,run_64bit,true)
TARGET_AUDIOHAL_VARIANT := samsung-exynos7870
BOARD_USE_SPKAMP := true
BOARD_USE_VNDSECRIL := true
TARGET_SECRIL_VARIANT := samsung-exynos7870

# Backlight
BACKLIGHT_PATH := "/sys/class/backlight/panel/brightness"

# Camera & OMX
BOARD_USE_SAMSUNG_CAMERAFORMAT_NV21 := true
TARGET_USES_MEDIA_EXTENSIONS := true
USE_DEVICE_SPECIFIC_CAMERA := true
BOARD_USE_DMA_BUF := true
BOARD_USE_NON_CACHED_GRAPHICBUFFER := true
BOARD_USE_GSC_RGB_ENCODER := true
BOARD_USE_CSC_HW := false
BOARD_USE_S3D_SUPPORT := false
BOARD_USE_DEINTERLACING_SUPPORT := true
BOARD_USE_HEVCENC_SUPPORT := true
BOARD_USE_HEVC_HWIP := false
BOARD_USE_VP9DEC_SUPPORT := false
BOARD_USE_VP9ENC_SUPPORT := false
BOARD_USE_WFDENC_SUPPORT := false
BOARD_USE_CUSTOM_COMPONENT_SUPPORT := true
BOARD_USE_VIDEO_EXT_FOR_WFD_HDCP := true
BOARD_USE_SINGLE_PLANE_IN_DRM := true
BOARD_USE_WA_ION_BUF_REF := true

# DRM
TARGET_ENABLE_MEDIADRM_64 := true

# LIBHWJPEG
ifneq ($(TARGET_DISABLE_ARM32_MONOLITH_FEATURES),true)
TARGET_USES_EXYNOS7870_LIBHWJPEG := true
endif

# Libhwui
HWUI_COMPILE_FOR_PERF := true

# Offline charge
BOARD_CHARGING_MODE_BOOTING_LPM := "/sys/class/power_supply/battery/batt_lp_charging"
BOARD_CHARGER_SHOW_PERCENTAGE := true
CHARGING_ENABLED_PATH := "/sys/class/power_supply/battery/batt_lp_charging"

# Recovery
BOARD_HAS_DOWNLOAD_MODE := true
TARGET_RECOVERY_FSTAB := $(LOCAL_PATH)/rootdir/etc/fstab.recovery

# RIL
BOARD_MODEM_TYPE := tss310
BOARD_PROVIDES_LIBRIL := true
ENABLE_VENDOR_RIL_SERVICE := true
TARGET_USES_VND_SECRIL := true

# Security patch level
VENDOR_SECURITY_PATCH := 2021-04-01

# Seccomp
BOARD_SECCOMP_POLICY := $(LOCAL_PATH)/seccomp

# SELinux
include device/lineage/sepolicy/libperfmgr/sepolicy.mk
include device/samsung/universal7570-common/sepolicy_slsi_exynos7570/sepolicy.mk
BOARD_SEPOLICY_DIRS += $(LOCAL_PATH)/sepolicy/vendor

# Treble (vendor files packaged in /system/vendor)
BOARD_PROPERTY_OVERRIDES_SPLIT_ENABLED := true
PRODUCT_FULL_TREBLE_OVERRIDE := true
BOARD_VNDK_VERSION := current

# Wifi
BOARD_HAVE_SAMSUNG_WIFI := true
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true
