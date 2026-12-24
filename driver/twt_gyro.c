// SPDX-License-Identifier: GPL-2.0
/*
 * Gyro data spoofing.
 *
 * The input core entry points input_event() / input_inject_event() are
 * inline-hooked; when spoofing is enabled, ABS_X/ABS_Y/ABS_RX/ABS_RY events
 * of gyroscope/accelerometer devices are replaced with the configured values.
 * Both GYRO_INIT modes (0 = tracepoint, 1 = uprobe in the reference driver)
 * are served by this single interception point.
 */
#include "twt_internal.h"
#include <linux/input.h>

static struct {
	struct mutex lock;
	bool inited;
	int mode;
	bool enable;
	u32 x_bits;
	u32 y_bits;
	struct twt_hook ev_hook;
	struct twt_hook inject_hook;
} twt_gyro = {
	.lock = __MUTEX_INITIALIZER(twt_gyro.lock),
};

static bool twt_gyro_name_match(const char *name)
{
	static const char *const keys[] = {
		"gyro", "accel", "sensor", "gsensor", "imu"
	};
	size_t i, j;

	if (!name)
		return false;
	for (i = 0; i < ARRAY_SIZE(keys); i++) {
		const char *k = keys[i];
		size_t kl = strlen(k);

		for (j = 0; name[j]; j++) {
			size_t n;

			for (n = 0; n < kl; n++) {
				char a = name[j + n];
				char b = k[n];

				if (!a)
					break;
				if (a >= 'A' && a <= 'Z')
					a = (char)(a - 'A' + 'a');
				if (a != b)
					break;
			}
			if (n == kl)
				return true;
		}
	}
	return false;
}

static void twt_gyro_apply(struct input_dev *dev, unsigned int type,
			   unsigned int code, int *value)
{
	float fx, fy;

	if (!READ_ONCE(twt_gyro.enable))
		return;
	if (type != EV_ABS)
		return;
	if (!dev || !twt_gyro_name_match(dev->name))
		return;

	memcpy(&fx, &twt_gyro.x_bits, sizeof(fx));
	memcpy(&fy, &twt_gyro.y_bits, sizeof(fy));

	switch (code) {
	case ABS_X:
	case ABS_RX:
		*value = (int)fx;
		break;
	case ABS_Y:
	case ABS_RY:
		*value = (int)fy;
		break;
	default:
		break;
	}
}

static void twt_input_event_hook(struct input_dev *dev, unsigned int type,
				 unsigned int code, int value)
{
	twt_gyro_apply(dev, type, code, &value);
	twt_blr4(twt_gyro.ev_hook.tramp, (unsigned long)dev,
		 (unsigned long)type, (unsigned long)code,
		 (unsigned long)(long)value);
}

static void twt_input_inject_event_hook(struct input_handle *handle,
					unsigned int type, unsigned int code,
					int value)
{
	if (handle)
		twt_gyro_apply(handle->dev, type, code, &value);
	twt_blr4(twt_gyro.inject_hook.tramp, (unsigned long)handle,
		 (unsigned long)type, (unsigned long)code,
		 (unsigned long)(long)value);
}

static int twt_gyro_install_hooks(void)
{
	unsigned long ev = twt_sym_get(TWT_SYM_INPUT_EVENT);
	unsigned long inj = twt_sym_get(TWT_SYM_INPUT_INJECT_EVENT);
	int ret;

	if (!ev || !inj)
		return -ENOENT;

	if (!twt_gyro.ev_hook.installed) {
		ret = twt_hook_install(&twt_gyro.ev_hook, ev,
				       twt_input_event_hook);
		if (ret)
			return ret;
	}
	if (!twt_gyro.inject_hook.installed) {
		ret = twt_hook_install(&twt_gyro.inject_hook, inj,
				       twt_input_inject_event_hook);
		if (ret) {
			twt_hook_remove(&twt_gyro.ev_hook);
			return ret;
		}
	}
	return 0;
}

static long twt_gyro_init_ioctl(unsigned long arg)
{
	int method;
	int ret;

	if (get_user(method, (int __user *)arg))
		return -EFAULT;

	if (twt_gyro.inited) {
		if (put_user(twt_gyro.mode, (int __user *)arg))
			return -EFAULT;
		return -EALREADY;
	}
	if (method < 0 || method > 1)
		return -EINVAL;

	mutex_lock(&twt_gyro.lock);
	ret = twt_gyro_install_hooks();
	if (ret == 0) {
		twt_gyro.mode = method;
		twt_gyro.inited = true;
	}
	mutex_unlock(&twt_gyro.lock);
	return ret;
}

static long twt_gyro_config_ioctl(unsigned long arg)
{
	struct twt_gyro_config cfg;

	if (copy_from_user(&cfg, (void __user *)arg, sizeof(cfg)))
		return -EFAULT;

	WRITE_ONCE(twt_gyro.x_bits, cfg.x);
	WRITE_ONCE(twt_gyro.y_bits, cfg.y);
	smp_wmb();
	WRITE_ONCE(twt_gyro.enable, cfg.enable ? true : false);
	return 0;
}

long twt_gyro_ioctl(unsigned int nr, unsigned long arg)
{
	switch (nr) {
	case TWT_NR_GYRO_INIT:
		return twt_gyro_init_ioctl(arg);
	case TWT_NR_GYRO_CONFIG:
		return twt_gyro_config_ioctl(arg);
	default:
		return -ENOTTY;
	}
}

int twt_gyro_module_init(void)
{
	return 0;
}

void twt_gyro_module_exit(void)
{
	twt_gyro.enable = false;
	if (twt_gyro.inject_hook.installed)
		twt_hook_remove(&twt_gyro.inject_hook);
	if (twt_gyro.ev_hook.installed)
		twt_hook_remove(&twt_gyro.ev_hook);
}
