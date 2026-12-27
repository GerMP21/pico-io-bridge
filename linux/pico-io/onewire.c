// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * 1-Wire of the Pico USB I/O Board, in GP11.
 *
 * It is off until somebody writes 1 in the file "onewire" of the GPIO device, because the pin is GPIO until then.
 * Linux searches the bus for devices every ten seconds, from the moment that it exists. Here it doesn't until
 * somebody asks for it, in the file "w1_master_search" of the bus, so nothing is sent without permission.
 */
#include <linux/completion.h>
#include <linux/kconfig.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/sysfs.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#if IS_REACHABLE(CONFIG_W1)
#include <linux/w1.h>

#define PICO_ONEWIRE_CMD(cmd)	DLN2_CMD(cmd, 0x01)
#define PICO_ONEWIRE_ENABLE	PICO_ONEWIRE_CMD(0x50)
#define PICO_ONEWIRE_RESET	PICO_ONEWIRE_CMD(0x51)
#define PICO_ONEWIRE_TRANSFER	PICO_ONEWIRE_CMD(0x52)
#define PICO_ONEWIRE_SEARCH	PICO_ONEWIRE_CMD(0x53)

#define PICO_ONEWIRE_MAX_BYTES	64

enum { ONEWIRE_PRESENT, ONEWIRE_NOBODY, ONEWIRE_LOW, ONEWIRE_NO_ANSWER };
#define FIRST_BRANCH		64
#define NO_BRANCH		0xff

struct pico_onewire {
	struct platform_device *pdev;
	struct w1_bus_master bus;
	/* For what follows */
	struct mutex lock;
	bool enabled;
	struct completion started;
	/* The search that Linux does by itself when it starts was ignored */
	bool can_search;
	char master[32];
};

/* Changes the bits for the ones that were read */
static int pico_onewire_transfer(struct pico_onewire *onewire, u8 *data, unsigned int bits)
{
	unsigned int bytes = DIV_ROUND_UP(bits, 8), len = bytes;
	struct {
		__le16 bits;
		u8 data[PICO_ONEWIRE_MAX_BYTES];
	} __packed tx = { .bits = cpu_to_le16(bits) };
	int ret;

	memcpy(tx.data, data, bytes);
	ret = dln2_transfer(onewire->pdev, PICO_ONEWIRE_TRANSFER, &tx, sizeof(tx.bits) + bytes, data, &len);
	if (!ret && len != bytes)
		ret = -EPROTO;
	return ret;
}

/*
 * Linux has no way to receive an error here. All ones is what is read when no device answers, and the
 * drivers of the devices check what they read.
 */
static u8 pico_onewire_read_block(void *data, u8 *buf, int len)
{
	int done, part;

	memset(buf, 0xff, len);
	for (done = 0; done < len; done += part) {
		part = min(len - done, PICO_ONEWIRE_MAX_BYTES);
		if (pico_onewire_transfer(data, buf + done, part * 8)) {
			memset(buf, 0xff, len);
			break;
		}
	}
	return len;
}

static void pico_onewire_write_block(void *data, const u8 *buf, int len)
{
	u8 part[PICO_ONEWIRE_MAX_BYTES];
	int done, size;

	for (done = 0; done < len; done += size) {
		size = min_t(int, len - done, sizeof(part));
		memcpy(part, buf + done, size);
		if (pico_onewire_transfer(data, part, size * 8))
			return;
	}
}

static u8 pico_onewire_read_byte(void *data)
{
	u8 byte;

	pico_onewire_read_block(data, &byte, 1);
	return byte;
}

static void pico_onewire_write_byte(void *data, u8 byte)
{
	pico_onewire_write_block(data, &byte, 1);
}

static u8 pico_onewire_touch_bit(void *data, u8 bit)
{
	bit &= 1;
	return pico_onewire_transfer(data, &bit, 1) ? 1 : bit & 1;
}

static void pico_onewire_check(struct pico_onewire *onewire, u8 status)
{
	if (status == ONEWIRE_LOW)
		dev_warn_ratelimited(&onewire->pdev->dev, "something holds the 1-Wire line low\n");
}

/* 0 if there is somebody */
static u8 pico_onewire_reset(void *data)
{
	struct pico_onewire *onewire = data;
	unsigned int len = 1;
	u8 status;

	if (dln2_transfer(onewire->pdev, PICO_ONEWIRE_RESET, NULL, 0, &status, &len) || len != 1)
		return 1;
	pico_onewire_check(onewire, status);
	return status != ONEWIRE_PRESENT;
}

/* The board looks for one device each time. Without this, each bit would need three messages. */
static void pico_onewire_search(void *data, struct w1_master *master, u8 type, w1_slave_found_callback found)
{
	struct pico_onewire *onewire = data;
	struct {
		u8 command;
		u8 branch;
		__le64 number;
	} __packed tx = { .command = type, .branch = FIRST_BRANCH };
	struct {
		u8 status;
		u8 branch;
		__le64 number;
	} __packed rx;
	int count, ret;

	if (!READ_ONCE(onewire->can_search)) {
		strscpy(onewire->master, master->name, sizeof(onewire->master));
		master->search_count = 0;
		complete(&onewire->started);
		return;
	}

	for (count = 0; count < master->max_slave_count; count++) {
		unsigned int len = sizeof(rx);

		mutex_lock(&master->bus_mutex);
		ret = dln2_transfer(onewire->pdev, PICO_ONEWIRE_SEARCH, &tx, sizeof(tx), &rx, &len);
		mutex_unlock(&master->bus_mutex);
		if (ret || len != sizeof(rx))
			return;
		pico_onewire_check(onewire, rx.status);
		if (rx.status != ONEWIRE_PRESENT)
			return;
		found(master, le64_to_cpu(rx.number));
		if (rx.branch == NO_BRANCH || test_bit(W1_ABORT_SEARCH, &master->flags))
			return;
		tx.branch = rx.branch;
		tx.number = rx.number;
	}
}

static int pico_onewire_set(struct pico_onewire *onewire, bool enable)
{
	u8 on = enable;
	int ret;

	lockdep_assert_held(&onewire->lock);
	if (enable == onewire->enabled)
		return 0;

	if (!enable) {
		w1_remove_master_device(&onewire->bus);
		onewire->enabled = false;
		onewire->master[0] = 0;
		return dln2_transfer_tx(onewire->pdev, PICO_ONEWIRE_ENABLE, &on, sizeof(on));
	}

	ret = dln2_transfer_tx(onewire->pdev, PICO_ONEWIRE_ENABLE, &on, sizeof(on));
	/* The board only refuses it if the pin is in use as GPIO */
	if (ret)
		return ret == -EREMOTEIO ? -EBUSY : ret;

	onewire->can_search = false;
	reinit_completion(&onewire->started);
	onewire->bus = (struct w1_bus_master) {
		.data = onewire,
		.touch_bit = pico_onewire_touch_bit,
		.read_byte = pico_onewire_read_byte,
		.write_byte = pico_onewire_write_byte,
		.read_block = pico_onewire_read_block,
		.write_block = pico_onewire_write_block,
		.reset_bus = pico_onewire_reset,
		.search = pico_onewire_search,
	};
	ret = w1_add_master_device(&onewire->bus);
	if (ret) {
		on = 0;
		dln2_transfer_tx(onewire->pdev, PICO_ONEWIRE_ENABLE, &on, sizeof(on));
		return ret;
	}
	/* It never starts if the computer was told not to search, with the parameter search_count of w1 */
	wait_for_completion_timeout(&onewire->started, HZ);
	WRITE_ONCE(onewire->can_search, true);
	onewire->enabled = true;
	return 0;
}

static ssize_t onewire_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pico_onewire *onewire = pico_gpio_onewire(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(onewire->enabled));
}

static ssize_t onewire_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	struct pico_onewire *onewire = pico_gpio_onewire(dev);
	bool enable;
	int ret = kstrtobool(buf, &enable);

	if (ret)
		return ret;
	mutex_lock(&onewire->lock);
	ret = pico_onewire_set(onewire, enable);
	mutex_unlock(&onewire->lock);
	return ret ?: count;
}
static DEVICE_ATTR_RW(onewire);

/* The bus isn't below the board in sysfs, so this says which one it is */
static ssize_t onewire_master_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pico_onewire *onewire = pico_gpio_onewire(dev);
	ssize_t len;

	mutex_lock(&onewire->lock);
	len = sysfs_emit(buf, "%s\n", onewire->master);
	mutex_unlock(&onewire->lock);
	return len;
}
static DEVICE_ATTR_RO(onewire_master);

static struct attribute *pico_onewire_attrs[] = {
	&dev_attr_onewire.attr,
	&dev_attr_onewire_master.attr,
	NULL
};

static umode_t pico_onewire_is_visible(struct kobject *kobj, struct attribute *attr, int n)
{
	return pico_gpio_onewire(kobj_to_dev(kobj)) ? attr->mode : 0;
}

static const struct attribute_group pico_onewire_group = {
	.attrs = pico_onewire_attrs,
	.is_visible = pico_onewire_is_visible,
};

/* Its files have already left */
static void pico_onewire_stop(void *data)
{
	struct pico_onewire *onewire = data;

	mutex_lock(&onewire->lock);
	pico_onewire_set(onewire, false);
	mutex_unlock(&onewire->lock);
}

/* NULL if the board has a firmware without it */
struct pico_onewire *pico_onewire_create(struct platform_device *pdev)
{
	struct pico_onewire *onewire;
	int ret;

	if (pico_version(&pdev->dev) < 0x0015)
		return NULL;
	onewire = devm_kzalloc(&pdev->dev, sizeof(*onewire), GFP_KERNEL);
	if (!onewire)
		return ERR_PTR(-ENOMEM);
	onewire->pdev = pdev;
	mutex_init(&onewire->lock);
	init_completion(&onewire->started);
	ret = devm_add_action_or_reset(&pdev->dev, pico_onewire_stop, onewire);
	return ret ? ERR_PTR(ret) : onewire;
}

#else
struct pico_onewire *pico_onewire_create(struct platform_device *pdev)
{
	return NULL;
}
static const struct attribute_group pico_onewire_group = { };
#endif

const struct attribute_group *pico_gpio_groups[] = { &pico_onewire_group, NULL };
