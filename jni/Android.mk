LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := ExGangZones64
# mod/logger.cpp defines the global `Logger* logger` (and Logger::Info/Error/SetTag).
# Without it the link fails with unresolved symbols, so no .so is produced at all.
LOCAL_SRC_FILES := main.cpp include/mod/logger.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH)/include
LOCAL_LDLIBS := -llog -ldl
include $(BUILD_SHARED_LIBRARY)
