# Low memory optimization
# PRODUCT_PROPERTY_OVERRIDES += \
#    ro.config.low_ram=true

# Audio
PRODUCT_PROPERTY_OVERRIDES += \
    af.fast_track_multiplier=1 \
    audio_hal.force_voice_config=wide

#(OSS audio hal only) use it when faceing call
# echo with your device to avoid quit mics on other devices
# TODO: move that thing to device speciffic props
#PRODUCT_PROPERTY_OVERRIDES += \
#    audio_hal.disable_two_mic=true

# Bluetooth
PRODUCT_PROPERTY_OVERRIDES += \
    ro.bt.bdaddr_path=/efs/bluetooth/bt_addr

# Charger
PRODUCT_PRODUCT_PROPERTIES += \
    ro.charger.enable_suspend=true

# Dalvik/Art
PRODUCT_PROPERTY_OVERRIDES += \
    dalvik.vm.dex2oat-filter=speed \
    dalvik.vm.image-dex2oat-filter=speed \
    ro.sys.fw.dex2oat_thread_count=8 \
    dalvik.vm.boot-dex2oat-threads=8 \
    dalvik.vm.dex2oat-threads=8 \
    dalvik.vm.heapstartsize=8m \
    dalvik.vm.heapgrowthlimit=192m \
    dalvik.vm.heapsize=512m \
    dalvik.vm.heaptargetutilization=0.75 \
    dalvik.vm.heapminfree=512k \
    dalvik.vm.heapmaxfree=8m

# Do not update the recovery image
PRODUCT_PROPERTY_OVERRIDES += \
    persist.bluetooth.a2dp_offload.disabled=true

# FIFO UI scheduling
PRODUCT_PROPERTY_OVERRIDES += \
    sys.use_fifo_ui=1

# Graphics (64-bit Mesa/Panfrost defaults; legacy Mali props disabled when using OSS arm64-only stack)
ifeq ($(TARGET_DEVICE_HAS_PREBUILT_GRAPHICS),true)
PRODUCT_PROPERTY_OVERRIDES += \
    ro.hardware.egl=mali \
    ro.opengles.version=196610 \
    debug.hwc.skip_dma_types=0,2 \
    debug.renderengine.backend=gles
else
PRODUCT_PROPERTY_OVERRIDES += \
    debug.renderengine.backend=gles
endif
    
# HWUI
PRODUCT_PROPERTY_OVERRIDES += \
    debug.hwui.skia_atrace_enabled=false \
    debug.hwui.use_buffer_age=false

# SurfaceFlinger
PRODUCT_PROPERTY_OVERRIDES += \
    ro.surface_flinger.max_frame_buffer_acquired_buffers=3

# Radio
PRODUCT_PROPERTY_OVERRIDES += \
    persist.radio.sib16_support=0 \
    ro.ril.hsxpa=1 \
    ro.ril.gprsclass=10 \
    ro.ril.telephony.mqanelements=6 \
    ro.telephony.default_network=9 \
    ro.telephony.get_imsi_from_sim=true \
    ro.ril.force_eri_from_xml=true \
    persist.radio.add_power_save=1 \
    persist.radio.apm_sim_not_pwdn=1 \
    ro.smps.enable=true \
    telephony.lteOnCdmaDevice=0 \

#Treble
ifneq ($(TARGET_DISABLE_ARM32_MONOLITH_FEATURES),true)
PRODUCT_PROPERTY_OVERRIDES += \
    persist.media.treble_omx=true
endif

# sdcardfs
PRODUCT_PROPERTY_OVERRIDES += \
    ro.sys.sdcardfs=true

# LiveDisplay
PRODUCT_PROPERTY_OVERRIDES += \
    persist.sys.sf.color_mode=0

# OMX
ifneq ($(TARGET_DISABLE_ARM32_MONOLITH_FEATURES),true)
PRODUCT_PROPERTY_OVERRIDES += \
    debug.stagefright.ccodec=1 \
    media.stagefright.legacyencoder=true
else
PRODUCT_PROPERTY_OVERRIDES += \
    debug.stagefright.ccodec=4
endif

# mediacodec cameraserver race workaround
PRODUCT_PROPERTY_OVERRIDES += \
    debug.fdsan=warn_once

# Bpf
# This property is consumed by platform/APEX code.  Keep it in system's
# build.prop: vendor_init is not allowed to publish the ro.kernel.* namespace
# under SELinux enforcing, which otherwise leaves the BPF bypass disabled.
PRODUCT_SYSTEM_PROPERTIES += \
    ro.kernel.ebpf.supported=false

# Wifi
PRODUCT_PROPERTY_OVERRIDES += \
    wifi.interface=wlan0 \
    wifi.direct.interface=p2p-dev-wlan0 \
    net.tethering.noprovisioning=true

# Fingerprint
# The proprietary service emits three DEBUG lines every second while idle.
# Keep INFO/WARN/ERROR diagnostics without continuously feeding logd.
PRODUCT_PRODUCT_PROPERTIES += \
    log.tag.bauth_FPBAuthService=I

# Blur (disabled for Mali-T830 MP1)
PRODUCT_PROPERTY_OVERRIDES += \
   ro.surface_flinger.supports_background_blur=0 \
   persist.sys.sf.disable_blurs=1 \
   ro.sf.blurs_are_expensive=1

# [a6lte / Linux 3.18] eBPF bypass handled in NetBpfLoad/uprobestats/netd/BpfNetMaps

# v15_bt
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.a2dp.source.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.avrcp.target.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.bas.client.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.gatt.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.hfp.ag.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.hid.device.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.hid.host.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.map.server.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.opp.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.pan.nap.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.pan.panu.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.pbap.server.enabled=true
PRODUCT_VENDOR_PROPERTIES += bluetooth.profile.sap.server.enabled=true

# v21_perf: SurfaceFlinger latency & non-PSI LMKD (Linux 3.18)
PRODUCT_PROPERTY_OVERRIDES += \
    debug.sf.use_phase_offsets_as_durations=1 \
    debug.sf.late.sf.duration=13500000 \
    debug.sf.late.app.duration=16600000 \
    debug.sf.early.sf.duration=15600000 \
    debug.sf.early.app.duration=16600000 \
    debug.sf.earlyGl.sf.duration=15600000 \
    debug.sf.earlyGl.app.duration=16600000 \
    ro.lmk.use_psi=false \
    ro.lmk.use_minfree_levels=true \
    ro.lmk.kill_heaviest_task=true \
    ro.lmk.kill_timeout_ms=100

# v23_perf: Zygote USAP pool for faster cold app launch
PRODUCT_PROPERTY_OVERRIDES += \
    dalvik.vm.usap_pool_enabled=true

# v25_perf: Fixed 60Hz panel optimizations
PRODUCT_PROPERTY_OVERRIDES += \
    ro.surface_flinger.enable_frame_rate_override=false \
    ro.surface_flinger.use_content_detection_for_refresh_rate=false
