LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE    := backfire
LOCAL_SRC_FILES := backfire.cpp
LOCAL_CPPFLAGS  := -O2 -Wall
LOCAL_LDFLAGS   := -Wl,-z,nodelete -Wl,-z,max-page-size=16384
LOCAL_LDLIBS    := -llog -lOpenSLES
include $(BUILD_SHARED_LIBRARY)
