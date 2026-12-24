// SPDX-License-Identifier: GPL-2.0
/*
 * Touch enumeration + touch injection.
 *
 * Devices are discovered through the input class and events are injected
 * through input_event() using the multi-touch protocol B (with a fallback
 * for single-touch devices).
 */
#include "twt_internal.h"
#include <linux/input.h>

static struct {
	struct mutex lock;
	bool inited;
	int mode;
	struct input_dev *dev;
	int max_x;
	int max_y;
	int scr_w;
	int scr_h;
	u32 active_slots;
	int tracking_id;
	bool mt_b;
} twt_touch = {
	.lock = __MUTEX_INITIALIZER(twt_touch.lock),
};

static bool twt_name_contains_ci(const char *name, const char *needle)
{
	size_t nl, i, j;

	if (!name || !needle)
		return false;
	nl = strlen(needle);
	for (i = 0; name[i]; i++) {
		for (j = 0; j < nl; j++) {
			char a = name[i + j];
			char b = needle[j];

			if (!a)
				break;
			if (a >= 'A' && a <= 'Z')
				a = (char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z')
				b = (char)(b - 'A' + 'a');
			if (a != b)
				break;
		}
		if (j == nl)
			return true;
	}
	return false;
}

static bool twt_is_touch_dev(struct input_dev *dev)
{
	const char *name = dev->name ? dev->name : "";

	if (!test_bit(EV_ABS, dev->evbit))
		return false;
	if (test_bit(ABS_MT_POSITION_X, dev->absbit) &&
	    test_bit(ABS_MT_POSITION_Y, dev->absbit))
		return true;
	if (twt_name_contains_ci(name, "touch") ||
	    twt_name_contains_ci(name, "tpd") ||
	    twt_name_contains_ci(name, "focaltech") ||
	    twt_name_contains_ci(name, "goodix") ||
	    twt_name_contains_ci(name, "synaptics") ||
	    twt_name_contains_ci(name, "novatek") ||
	    twt_name_contains_ci(name, "nt36") ||
	    twt_name_contains_ci(name, "fts"))
		return true;
	return false;
}

static void twt_fill_dev_info(struct input_dev *dev, int index,
			      struct twt_touch_device_info *info)
{
	memset(info, 0, sizeof(*info));
	if (dev->name)
		strlcpy(info->name, dev->name, sizeof(info->name));
	info->index = index;
	info->bus = dev->id.bustype;
	info->vendor = dev->id.vendor;
	info->product = dev->id.product;
	info->version = dev->id.version;
	info->max_x = input_abs_get_max(dev, ABS_MT_POSITION_X);
	info->max_y = input_abs_get_max(dev, ABS_MT_POSITION_Y);
	if (!info->max_x)
		info->max_x = input_abs_get_max(dev, ABS_X);
	if (!info->max_y)
		info->max_y = input_abs_get_max(dev, ABS_Y);
}

static struct input_dev *twt_find_touch_by_index(int index, int *count_out)
{
	struct class_dev_iter iter;
	struct device *d;
	struct input_dev *found = NULL;
	int idx = 0;

	class_dev_iter_init(&iter, &input_class, NULL, NULL);
	while ((d = class_dev_iter_next(&iter))) {
		struct input_dev *dev = to_input_dev(d);

		if (!twt_is_touch_dev(dev))
			continue;
		if (idx == index) {
			found = dev;
			get_device(&dev->dev);
			idx++;
			break;
		}
		idx++;
	}
	class_dev_iter_exit(&iter);
	if (count_out)
		*count_out = idx;
	return found;
}

static long twt_touch_list(unsigned long arg)
{
	struct twt_touch_device_list *list;
	struct class_dev_iter iter;
	struct device *d;
	int count = 0;
	long ret = 0;

	list = kzalloc(sizeof(*list), GFP_KERNEL);
	if (!list)
		return -ENOMEM;

	class_dev_iter_init(&iter, &input_class, NULL, NULL);
	while ((d = class_dev_iter_next(&iter))) {
		struct input_dev *dev = to_input_dev(d);

		if (!twt_is_touch_dev(dev))
			continue;
		if (count >= MAX_TOUCH_DEVICES)
			continue;
		twt_fill_dev_info(dev, count, &list->devices[count]);
		count++;
	}
	class_dev_iter_exit(&iter);

	list->count = count;
	if (copy_to_user((void __user *)arg, list, sizeof(*list)))
		ret = -EFAULT;
	kfree(list);
	return ret;
}

static void twt_read_screen_size(void)
{
	struct file *f;
	char buf[64];
	loff_t pos = 0;
	ssize_t n;
	int w = 0, h = 0, i = 0;

	f = filp_open("/sys/class/graphics/fb0/virtual_size", O_RDONLY, 0);
	if (IS_ERR(f))
		return;
	n = kernel_read(f, buf, sizeof(buf) - 1, &pos);
	filp_close(f, NULL);
	if (n <= 0)
		return;
	buf[n] = '\0';

	while (i < n && buf[i] >= '0' && buf[i] <= '9')
		w = w * 10 + (buf[i++] - '0');
	while (i < n && (buf[i] < '0' || buf[i] > '9'))
		i++;
	while (i < n && buf[i] >= '0' && buf[i] <= '9')
		h = h * 10 + (buf[i++] - '0');

	if (w > 0 && h > 0) {
		twt_touch.scr_w = w;
		twt_touch.scr_h = h;
	}
}

static long twt_touch_init(unsigned long arg)
{
	struct twt_touch_event teb;
	struct input_dev *dev;

	if (copy_from_user(&teb, (void __user *)arg, sizeof(teb)))
		return -EFAULT;

	if (twt_touch.inited) {
		teb.slot = twt_touch.mode;
		copy_to_user((void __user *)arg, &teb, sizeof(teb));
		return -EALREADY;
	}
	if (teb.slot < 0 || teb.slot > 1)
		return -EINVAL;

	dev = twt_find_touch_by_index(teb.x, NULL);
	if (!dev)
		return -ENODEV;

	mutex_lock(&twt_touch.lock);
	twt_touch.dev = dev;
	twt_touch.mode = teb.slot;
	twt_touch.max_x = input_abs_get_max(dev, ABS_MT_POSITION_X);
	twt_touch.max_y = input_abs_get_max(dev, ABS_MT_POSITION_Y);
	if (!twt_touch.max_x)
		twt_touch.max_x = input_abs_get_max(dev, ABS_X);
	if (!twt_touch.max_y)
		twt_touch.max_y = input_abs_get_max(dev, ABS_Y);
	twt_touch.mt_b = test_bit(ABS_MT_SLOT, dev->absbit) &&
			 test_bit(ABS_MT_TRACKING_ID, dev->absbit);
	twt_touch.active_slots = 0;
	twt_touch.tracking_id = 0;
	twt_touch.inited = true;
	twt_read_screen_size();
	mutex_unlock(&twt_touch.lock);

	return 0;
}

static int twt_touch_scale_x(int x)
{
	if (twt_touch.scr_w > 0 && twt_touch.max_x > 0)
		x = (int)(((long long)x * twt_touch.max_x) / twt_touch.scr_w);
	if (twt_touch.max_x > 0) {
		if (x < 0)
			x = 0;
		if (x > twt_touch.max_x)
			x = twt_touch.max_x;
	}
	return x;
}

static int twt_touch_scale_y(int y)
{
	if (twt_touch.scr_h > 0 && twt_touch.max_y > 0)
		y = (int)(((long long)y * twt_touch.max_y) / twt_touch.scr_h);
	if (twt_touch.max_y > 0) {
		if (y < 0)
			y = 0;
		if (y > twt_touch.max_y)
			y = twt_touch.max_y;
	}
	return y;
}

static long twt_touch_down(unsigned long arg)
{
	struct twt_touch_event teb;
	struct input_dev *dev;
	int ax, ay;

	if (copy_from_user(&teb, (void __user *)arg, sizeof(teb)))
		return -EFAULT;
	if (!twt_touch.inited || !twt_touch.dev)
		return -EINVAL;
	if (teb.slot < 0 || teb.slot >= 16)
		return -EINVAL;

	mutex_lock(&twt_touch.lock);
	dev = twt_touch.dev;
	ax = twt_touch_scale_x(teb.x);
	ay = twt_touch_scale_y(teb.y);

	if (twt_touch.mt_b) {
		input_event(dev, EV_ABS, ABS_MT_SLOT, teb.slot);
		input_event(dev, EV_ABS, ABS_MT_TRACKING_ID,
			    ++twt_touch.tracking_id);
		input_event(dev, EV_ABS, ABS_MT_POSITION_X, ax);
		input_event(dev, EV_ABS, ABS_MT_POSITION_Y, ay);
	} else {
		input_event(dev, EV_ABS, ABS_X, ax);
		input_event(dev, EV_ABS, ABS_Y, ay);
	}
	if (test_bit(BTN_TOUCH, dev->keybit))
		input_event(dev, EV_KEY, BTN_TOUCH, 1);
	input_event(dev, EV_SYN, SYN_REPORT, 0);
	twt_touch.active_slots |= (1u << teb.slot);
	mutex_unlock(&twt_touch.lock);
	return 0;
}

static long twt_touch_up(unsigned long arg)
{
	struct twt_touch_event teb;
	struct input_dev *dev;

	if (copy_from_user(&teb, (void __user *)arg, sizeof(teb)))
		return -EFAULT;
	if (!twt_touch.inited || !twt_touch.dev)
		return -EINVAL;
	if (teb.slot < 0 || teb.slot >= 16)
		return -EINVAL;

	mutex_lock(&twt_touch.lock);
	dev = twt_touch.dev;
	if (twt_touch.mt_b) {
		input_event(dev, EV_ABS, ABS_MT_SLOT, teb.slot);
		input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, -1);
	}
	twt_touch.active_slots &= ~(1u << teb.slot);
	if (test_bit(BTN_TOUCH, dev->keybit))
		input_event(dev, EV_KEY, BTN_TOUCH,
			    twt_touch.active_slots ? 1 : 0);
	input_event(dev, EV_SYN, SYN_REPORT, 0);
	mutex_unlock(&twt_touch.lock);
	return 0;
}

long twt_touch_ioctl(unsigned int nr, unsigned long arg)
{
	switch (nr) {
	case TWT_NR_TOUCH_LIST_DEVICES:
		return twt_touch_list(arg);
	case TWT_NR_TOUCH_INIT:
		return twt_touch_init(arg);
	case TWT_NR_TOUCH_DOWN:
		return twt_touch_down(arg);
	case TWT_NR_TOUCH_UP:
		return twt_touch_up(arg);
	default:
		return -ENOTTY;
	}
}

int twt_touch_module_init(void)
{
	return 0;
}

void twt_touch_module_exit(void)
{
	if (twt_touch.dev) {
		put_device(&twt_touch.dev->dev);
		twt_touch.dev = NULL;
	}
}
