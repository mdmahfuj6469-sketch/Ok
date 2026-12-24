// SPDX-License-Identifier: GPL-2.0
/*
 * paradise_touch.c - touchscreen event injection.
 *
 * The module registers a tiny input handler at load time. The input core
 * walks its device list and calls our ->connect() for every input device
 * whose capabilities match our id table; the first multi-touch panel we
 * see is remembered. Injection then goes straight through input_event(),
 * exactly like the panel driver itself would report a finger.
 *
 * No hook, no uinput node, no /dev/input re-open: the display stack sees
 * ordinary evdev events on the real touchscreen device.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/input.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>

#include "paradise_drv.h"

#define PDR_TOUCH_SLOTS		10
#define PDR_TOUCH_AREA		0x10000

struct pdr_touch_state {
	struct mutex		lock;
	bool			inited;
	s32			screen_x;
	s32			screen_y;
	u32			backend;
	struct input_dev	*dev;
	struct input_handle	handle;
	bool			have_handle;
	bool			down[PDR_TOUCH_SLOTS];
	s32			last_x[PDR_TOUCH_SLOTS];
	s32			last_y[PDR_TOUCH_SLOTS];
	u16			tracking[PDR_TOUCH_SLOTS];
	u16			next_tracking;
};

static struct pdr_touch_state pdr_touch;

/* ------------------------------------------------------------------ */
/* input handler                                                       */
/* ------------------------------------------------------------------ */
static void pdr_touch_handle_event(struct input_handle *handle,
				   unsigned int type, unsigned int code, int value)
{
	/* we only need the device pointer, never consume or alter events */
}

static int pdr_touch_connect(struct input_handler *handler,
			     struct input_dev *dev,
			     const struct input_device_id *id)
{
	if (!test_bit(ABS_MT_POSITION_X, dev->absbit) ||
	    !test_bit(ABS_MT_POSITION_Y, dev->absbit))
		return -ENODEV;

	mutex_lock(&pdr_touch.lock);
	if (pdr_touch.dev) {
		mutex_unlock(&pdr_touch.lock);
		return -ENODEV;
	}

	pdr_touch.handle.dev = dev;
	pdr_touch.handle.handler = handler;
	pdr_touch.handle.name = "paradise-touch";
	if (input_register_handle(&pdr_touch.handle)) {
		mutex_unlock(&pdr_touch.lock);
		return -ENODEV;
	}
	pdr_touch.have_handle = true;
	pdr_touch.dev = dev;
	mutex_unlock(&pdr_touch.lock);

	return 0;
}

static void pdr_touch_disconnect(struct input_handle *handle)
{
	mutex_lock(&pdr_touch.lock);
	input_unregister_handle(handle);
	if (pdr_touch.dev == handle->dev)
		pdr_touch.dev = NULL;
	pdr_touch.have_handle = false;
	mutex_unlock(&pdr_touch.lock);
}

static const struct input_device_id pdr_touch_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT |
			 INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = { BIT_MASK(ABS_MT_POSITION_X) },
	},
	{ },
};

static struct input_handler pdr_touch_handler = {
	.event		= pdr_touch_handle_event,
	.connect	= pdr_touch_connect,
	.disconnect	= pdr_touch_disconnect,
	.name		= "paradise-touch",
	.id_table	= pdr_touch_ids,
	.minor		= -1,
};

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */
static u16 pdr_next_track(struct pdr_touch_state *st)
{
	st->next_tracking++;
	if (!st->next_tracking)
		st->next_tracking = 1;
	return st->next_tracking;
}

static u32 pdr_axis_max(struct input_dev *dev, unsigned int axis)
{
	u32 max = input_abs_get_max(dev, axis);

	if (!max)
		max = PDR_TOUCH_AREA;
	return max;
}

/* logical (short side, long side) -> raw panel coordinates */
static void pdr_map_xy(struct pdr_touch_state *st, s32 x, s32 y,
		       u32 *raw_x, u32 *raw_y)
{
	struct input_dev *dev = st->dev;
	s32 short_side = min(st->screen_x, st->screen_y);
	s32 long_side = max(st->screen_x, st->screen_y);
	u32 max_x = pdr_axis_max(dev, ABS_MT_POSITION_X);
	u32 max_y = pdr_axis_max(dev, ABS_MT_POSITION_Y);
	u64 rx, ry;

	if (short_side < 2)
		short_side = 2;
	if (long_side < 2)
		long_side = 2;

	if (x < 0)
		x = 0;
	if (y < 0)
		y = 0;
	if (x > short_side - 1)
		x = short_side - 1;
	if (y > long_side - 1)
		y = long_side - 1;

	if (max_x > max_y) {
		/* panel reports native landscape: X is the long axis */
		rx = (u64)y * max_x / (u64)long_side;
		ry = (u64)x * max_y / (u64)short_side;
	} else {
		rx = (u64)x * max_x / (u64)short_side;
		ry = (u64)y * max_y / (u64)long_side;
	}

	*raw_x = (u32)rx;
	*raw_y = (u32)ry;
}

static void pdr_emit_down(struct input_dev *dev, int slot, u16 tracking,
			  u32 x, u32 y)
{
	input_event(dev, EV_ABS, ABS_MT_SLOT, slot);
	input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, tracking);
	input_event(dev, EV_ABS, ABS_MT_POSITION_X, x);
	input_event(dev, EV_ABS, ABS_MT_POSITION_Y, y);
	if (test_bit(ABS_MT_PRESSURE, dev->absbit))
		input_event(dev, EV_ABS, ABS_MT_PRESSURE, 100);
	if (test_bit(ABS_MT_TOUCH_MAJOR, dev->absbit))
		input_event(dev, EV_ABS, ABS_MT_TOUCH_MAJOR, 8);
	if (test_bit(BTN_TOUCH, dev->keybit))
		input_event(dev, EV_KEY, BTN_TOUCH, 1);
	if (test_bit(ABS_X, dev->absbit))
		input_event(dev, EV_ABS, ABS_X, x);
	if (test_bit(ABS_Y, dev->absbit))
		input_event(dev, EV_ABS, ABS_Y, y);
	input_event(dev, EV_SYN, SYN_REPORT, 0);
}

static void pdr_emit_move(struct input_dev *dev, int slot, u32 x, u32 y)
{
	input_event(dev, EV_ABS, ABS_MT_SLOT, slot);
	input_event(dev, EV_ABS, ABS_MT_POSITION_X, x);
	input_event(dev, EV_ABS, ABS_MT_POSITION_Y, y);
	if (test_bit(ABS_X, dev->absbit))
		input_event(dev, EV_ABS, ABS_X, x);
	if (test_bit(ABS_Y, dev->absbit))
		input_event(dev, EV_ABS, ABS_Y, y);
	input_event(dev, EV_SYN, SYN_REPORT, 0);
}

static void pdr_emit_up(struct input_dev *dev, int slot)
{
	input_event(dev, EV_ABS, ABS_MT_SLOT, slot);
	input_event(dev, EV_ABS, ABS_MT_TRACKING_ID, -1);
	if (test_bit(BTN_TOUCH, dev->keybit))
		input_event(dev, EV_KEY, BTN_TOUCH, 0);
	input_event(dev, EV_SYN, SYN_REPORT, 0);
}

/* ------------------------------------------------------------------ */
/* exported entry points                                               */
/* ------------------------------------------------------------------ */
int pdr_touch_init(s32 sx, s32 sy, u32 backend)
{
	if (sx <= 1 || sy <= 1)
		return -EINVAL;
	if (backend > 2)
		return -EINVAL;

	mutex_lock(&pdr_touch.lock);

	if (pdr_touch.inited && backend != pdr_touch.backend) {
		int i;

		for (i = 0; i < PDR_TOUCH_SLOTS; i++) {
			if (pdr_touch.down[i] && pdr_touch.dev)
				pdr_emit_up(pdr_touch.dev, i);
			pdr_touch.down[i] = false;
		}
	}

	pdr_touch.screen_x = sx;
	pdr_touch.screen_y = sy;
	pdr_touch.backend = backend;
	pdr_touch.inited = true;

	mutex_unlock(&pdr_touch.lock);
	return pdr_touch.dev ? 0 : -ENODEV;
}

int pdr_touch_point(u32 op, s32 slot, s32 x, s32 y)
{
	struct input_dev *dev;
	u32 raw_x = 0, raw_y = 0;
	int ret = 0;

	if (slot < 0 || slot >= PDR_TOUCH_SLOTS)
		return -EINVAL;

	mutex_lock(&pdr_touch.lock);
	dev = pdr_touch.dev;
	if (!dev || !pdr_touch.inited) {
		mutex_unlock(&pdr_touch.lock);
		return -ENODEV;
	}

	switch (op) {
	case 0: /* down */
		if (!pdr_touch.down[slot]) {
			pdr_map_xy(&pdr_touch, x, y, &raw_x, &raw_y);
			pdr_touch.tracking[slot] = pdr_next_track(&pdr_touch);
			pdr_touch.down[slot] = true;
			pdr_touch.last_x[slot] = x;
			pdr_touch.last_y[slot] = y;
			pdr_emit_down(dev, slot, pdr_touch.tracking[slot],
				      raw_x, raw_y);
		}
		break;
	case 1: /* move */
		if (!pdr_touch.down[slot]) {
			ret = -ENOENT;
			break;
		}
		pdr_map_xy(&pdr_touch, x, y, &raw_x, &raw_y);
		pdr_touch.last_x[slot] = x;
		pdr_touch.last_y[slot] = y;
		pdr_emit_move(dev, slot, raw_x, raw_y);
		break;
	case 2: /* up */
		if (!pdr_touch.down[slot]) {
			ret = -ENOENT;
			break;
		}
		pdr_touch.down[slot] = false;
		pdr_emit_up(dev, slot);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	mutex_unlock(&pdr_touch.lock);
	return ret;
}

int pdr_touch_raw(u32 command, u32 x, u32 y, u32 mask)
{
	struct input_dev *dev;
	u32 slots = mask & 0x3ff;
	int i, sent = 0;

	if (command < 2 || command > 4)
		return -EINVAL;
	if (!slots)
		slots = (1u << 9);	/* mask 0 selects slot 9 */

	mutex_lock(&pdr_touch.lock);
	dev = pdr_touch.dev;
	if (!dev) {
		mutex_unlock(&pdr_touch.lock);
		return -ENODEV;
	}

	for (i = 0; i < PDR_TOUCH_SLOTS; i++) {
		if (!(slots & (1u << i)))
			continue;

		if (command == 2) {
			pdr_touch.tracking[i] = pdr_next_track(&pdr_touch);
			pdr_touch.down[i] = true;
			pdr_emit_down(dev, i, pdr_touch.tracking[i], x, y);
		} else if (command == 3) {
			pdr_touch.down[i] = true;
			pdr_emit_move(dev, i, x, y);
		} else {
			pdr_touch.down[i] = false;
			pdr_emit_up(dev, i);
		}
		sent++;
	}

	mutex_unlock(&pdr_touch.lock);
	return sent ? 0 : -EINVAL;
}

int pdr_touch_probe(void)
{
	int ret;

	mutex_init(&pdr_touch.lock);
	ret = input_register_handler(&pdr_touch_handler);
	if (ret)
		return ret;
	return pdr_touch.dev ? 0 : -ENODEV;
}

void pdr_touch_exit(void)
{
	mutex_lock(&pdr_touch.lock);
	if (pdr_touch.have_handle) {
		input_unregister_handler(&pdr_touch_handler);
		pdr_touch.have_handle = false;
		pdr_touch.dev = NULL;
	}
	mutex_unlock(&pdr_touch.lock);
}
