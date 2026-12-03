#
# Copyright (C) 2019-2026 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

LOCAL_PATH := $(call my-dir)

ifneq ($(filter j3y17lte j4lte j2corelte on5xelte xcover4lte, $(TARGET_DEVICE)),)

include $(call all-makefiles-under,$(LOCAL_PATH))
include $(CLEAR_VARS)

endif
