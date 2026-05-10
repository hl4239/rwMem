LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)

LOCAL_MODULE := KernelGg
LOCAL_SRC_FILES := lib5native_hook.cpp
LOCAL_C_INCLUDES := $(LOCAL_PATH)/../../rwMem/include
LOCAL_LDLIBS := -llog -ldl

LOCAL_CPPFLAGS += -O3 -DNDEBUG -fvisibility=hidden -fdata-sections -ffunction-sections
LOCAL_CPPFLAGS += -std=c++17 -fno-exceptions -fno-rtti
LOCAL_CPPFLAGS += -flto
LOCAL_LDFLAGS += -flto -Wl,--gc-sections -Wl,--exclude-libs,ALL
LOCAL_LDFLAGS += -Wl,--strip-all

include $(BUILD_SHARED_LIBRARY)

include $(CLEAR_VARS)

LOCAL_MODULE := lib5_proxy
LOCAL_MODULE_FILENAME := lib5
LOCAL_SRC_FILES := lib5_exec_loader.cpp
LOCAL_LDLIBS := -llog

LOCAL_CPPFLAGS += -O2 -DNDEBUG -fvisibility=hidden -fdata-sections -ffunction-sections
LOCAL_CPPFLAGS += -std=c++17 -fno-exceptions -fno-rtti
LOCAL_LDFLAGS += -Wl,--gc-sections -Wl,--exclude-libs,ALL
LOCAL_LDFLAGS += -Wl,--strip-all

include $(BUILD_EXECUTABLE)
