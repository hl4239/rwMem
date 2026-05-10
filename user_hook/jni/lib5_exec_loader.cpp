#include <android/log.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TAG "rwmemLib5Exec"
#define KERNEL_HOOK_NAME "libKernelGg.so"
#define PRIMARY_LIB5_NAME "lib5.primary.so"

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

extern char **environ;

static bool get_executable_dir(const char *argv0, char *out, size_t out_size)
{
	char path[PATH_MAX] = {};
	ssize_t len = readlink("/proc/self/exe", path, sizeof(path) - 1);

	if (len > 0 && static_cast<size_t>(len) < sizeof(path)) {
		path[len] = '\0';
	} else if (argv0 && strchr(argv0, '/')) {
		snprintf(path, sizeof(path), "%s", argv0);
	} else {
		LOGE("cannot resolve executable path: errno=%d", errno);
		return false;
	}

	char *slash = strrchr(path, '/');
	if (!slash) {
		LOGE("executable path has no directory: %s", path);
		return false;
	}
	*slash = '\0';

	if (strnlen(path, out_size) >= out_size) {
		LOGE("executable directory is too long");
		return false;
	}

	snprintf(out, out_size, "%s", path);
	return out[0] != '\0';
}

static bool build_path(char *out, size_t out_size, const char *dir,
		       const char *name)
{
	int written = snprintf(out, out_size, "%s/%s", dir, name);
	return written > 0 && written < static_cast<int>(out_size);
}

static bool append_ld_preload(const char *hook_path)
{
	const char *old_preload = getenv("LD_PRELOAD");
	char value[PATH_MAX * 2] = {};
	int written;

	if (old_preload && old_preload[0]) {
		written = snprintf(value, sizeof(value), "%s:%s", hook_path,
				   old_preload);
	} else {
		written = snprintf(value, sizeof(value), "%s", hook_path);
	}

	if (written <= 0 || written >= static_cast<int>(sizeof(value))) {
		LOGE("LD_PRELOAD value too long");
		return false;
	}

	if (setenv("LD_PRELOAD", value, 1) != 0) {
		LOGE("setenv LD_PRELOAD failed: errno=%d", errno);
		return false;
	}

	LOGI("LD_PRELOAD=%s", value);
	return true;
}

int main(int argc, char **argv)
{
	char dir[PATH_MAX] = {};
	char hook_path[PATH_MAX] = {};
	char primary_path[PATH_MAX] = {};

	LOGI("exec proxy lib5.so started pid=%d argc=%d", getpid(), argc);

	if (!get_executable_dir(argc > 0 ? argv[0] : nullptr, dir,
				sizeof(dir))) {
		return 127;
	}
	LOGI("exec proxy directory: %s", dir);

	if (!build_path(hook_path, sizeof(hook_path), dir, KERNEL_HOOK_NAME) ||
	    !build_path(primary_path, sizeof(primary_path), dir,
			PRIMARY_LIB5_NAME)) {
		LOGE("failed to build library paths");
		return 127;
	}

	if (access(hook_path, R_OK) != 0) {
		LOGE("missing hook library: %s errno=%d", hook_path, errno);
		return 127;
	}
	if (access(primary_path, X_OK) != 0) {
		LOGE("primary lib5 is not executable: %s errno=%d",
		     primary_path, errno);
		return 127;
	}

	if (!append_ld_preload(hook_path)) {
		return 127;
	}

	LOGI("exec primary lib5: %s", primary_path);
	execve(primary_path, argv, environ);

	LOGE("execve %s failed: errno=%d", primary_path, errno);
	return 127;
}
