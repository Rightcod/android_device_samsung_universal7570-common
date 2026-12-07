#
# This policy configuration will be used by samsung products
#

SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += \
    device/samsung/universal7570-common/sepolicy_slsi_exynos7570/common/public

SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += \
    device/samsung/universal7570-common/sepolicy_slsi_exynos7570/common/private

BOARD_VENDOR_SEPOLICY_DIRS += \
    device/samsung/universal7570-common/sepolicy_slsi_exynos7570/common/vendor

BOARD_VENDOR_SEPOLICY_DIRS += \
    device/samsung/universal7570-common/sepolicy_slsi_exynos7570/tee/mobicore/legacy

BOARD_VENDOR_SEPOLICY_DIRS += \
    device/samsung/universal7570-common/sepolicy_slsi_exynos7570/tee/mobicore/common
