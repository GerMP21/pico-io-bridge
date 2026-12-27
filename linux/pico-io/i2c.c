// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * I2C bus of the Pico USB I/O Board.
 *
 * The driver i2c-dln2 has a fixed clock, and releases the bus between a write and a read, because it sends
 * them one by one. This one sends them together, in a command that only this board has, and lets the clock
 * be changed in the file bus_frequency of the adapter.
 *
 * The board has another bus, in GP6 and GP7, which are GPIO until somebody writes 1 in the file "second_bus" of the
 * platform device.
 */
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#define PICO_I2C_CMD(cmd)	DLN2_CMD(cmd, 0x03)
#define PICO_I2C_ENABLE		PICO_I2C_CMD(0x01)
#define PICO_I2C_DISABLE	PICO_I2C_CMD(0x02)
#define PICO_I2C_FREQUENCY	PICO_I2C_CMD(0x40)
#define PICO_I2C_TRANSFER	PICO_I2C_CMD(0x41)

#define PICO_I2C_READ		0x8000
#define PICO_I2C_MAX_LEN	256
/* Port, address, and the messages: 2 bytes for each one, and what is written */
#define PICO_I2C_MAX_COMMAND	265

#define PICO_I2C_DEFAULT_HZ	100000

struct pico_i2c {
	struct platform_device *pdev;
	u8 port;
	struct i2c_adapter adapter;
	u32 hz;
	/* The adapter only makes one transfer at a time */
	u8 command[PICO_I2C_MAX_COMMAND];
	u8 response[1 + PICO_I2C_MAX_LEN];
};

struct pico_i2c_buses {
	struct pico_i2c first, second;
	/* For the second one */
	struct mutex lock;
	bool has_second;
};

static int pico_i2c_status(u8 status)
{
	switch (status) {
	case 0:
		return 0;
	case 1: /* Nobody at that address */
		return -ENXIO;
	case 3: /* Something holds the bus */
		return -ETIMEDOUT;
	case 4: /* Another master won */
		return -EAGAIN;
	default:
		return -EIO;
	}
}

static int pico_i2c_xfer(struct i2c_adapter *adapter, struct i2c_msg *msgs, int num)
{
	struct pico_i2c *pico = i2c_get_adapdata(adapter);
	unsigned int size = 2, read = 0, len;
	u8 *data;
	int i, ret;

	pico->command[0] = pico->port;
	pico->command[1] = msgs[0].addr;
	for (i = 0; i < num; i++) {
		bool rd = msgs[i].flags & I2C_M_RD;

		/* One address, because the repeated start of the board can't change it */
		if ((msgs[i].flags & ~(I2C_M_RD | I2C_M_DMA_SAFE)) || msgs[i].addr != msgs[0].addr)
			return -EOPNOTSUPP;
		len = 2 + (rd ? 0 : msgs[i].len);
		read += rd ? msgs[i].len : 0;
		if (size + len > sizeof(pico->command) || read > PICO_I2C_MAX_LEN)
			return -EOPNOTSUPP;
		pico->command[size] = msgs[i].len;
		pico->command[size + 1] = (msgs[i].len | (rd ? PICO_I2C_READ : 0)) >> 8;
		if (!rd)
			memcpy(pico->command + size + 2, msgs[i].buf, msgs[i].len);
		size += len;
	}

	len = 1 + read;
	ret = dln2_transfer(pico->pdev, PICO_I2C_TRANSFER, pico->command, size, pico->response, &len);
	if (ret < 0)
		return ret;
	if (!len)
		return -EPROTO;
	ret = pico_i2c_status(pico->response[0]);
	if (ret)
		return ret;
	if (len != 1 + read)
		return -EPROTO;

	data = pico->response + 1;
	for (i = 0; i < num; i++) {
		if (msgs[i].flags & I2C_M_RD) {
			memcpy(msgs[i].buf, data, msgs[i].len);
			data += msgs[i].len;
		}
	}
	return num;
}

static u32 pico_i2c_functionality(struct i2c_adapter *adapter)
{
	return I2C_FUNC_I2C | (I2C_FUNC_SMBUS_EMUL & ~I2C_FUNC_SMBUS_QUICK);
}

static const struct i2c_algorithm pico_i2c_algorithm = {
	.master_xfer = pico_i2c_xfer,
	.functionality = pico_i2c_functionality,
};

static const struct i2c_adapter_quirks pico_i2c_quirks = {
	.flags = I2C_AQ_NO_ZERO_LEN,
	.max_read_len = PICO_I2C_MAX_LEN,
	.max_write_len = PICO_I2C_MAX_LEN,
};

/* With the bus locked, or before it exists */
static int pico_i2c_set_frequency(struct pico_i2c *pico, u32 hz)
{
	struct {
		u8 port;
		__le32 hz;
	} __packed tx = { .port = pico->port, .hz = cpu_to_le32(hz) };
	__le32 real;
	unsigned int len = sizeof(real);
	int ret = dln2_transfer(pico->pdev, PICO_I2C_FREQUENCY, &tx, sizeof(tx), &real, &len);

	if (ret < 0)
		return ret;
	if (len != sizeof(real))
		return -EPROTO;
	pico->hz = le32_to_cpu(real);
	return 0;
}

static ssize_t bus_frequency_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pico_i2c *pico = i2c_get_adapdata(to_i2c_adapter(dev));

	return sysfs_emit(buf, "%u\n", READ_ONCE(pico->hz));
}

static ssize_t bus_frequency_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct i2c_adapter *adapter = to_i2c_adapter(dev);
	u32 hz;
	int ret = kstrtou32(buf, 0, &hz);

	if (ret)
		return ret;
	if (hz < 50000 || hz > 1000000)
		return -EINVAL;
	i2c_lock_bus(adapter, I2C_LOCK_ROOT_ADAPTER);
	ret = pico_i2c_set_frequency(i2c_get_adapdata(adapter), hz);
	i2c_unlock_bus(adapter, I2C_LOCK_ROOT_ADAPTER);
	return ret ?: count;
}
static DEVICE_ATTR_RW(bus_frequency);

static struct attribute *pico_i2c_attrs[] = {
	&dev_attr_bus_frequency.attr,
	NULL
};
ATTRIBUTE_GROUPS(pico_i2c);

static void pico_i2c_disable(void *data)
{
	struct pico_i2c *pico = data;

	dln2_transfer_tx(pico->pdev, PICO_I2C_DISABLE, &pico->port, sizeof(pico->port));
}

/* Turns the bus on, and prepares its adapter */
static int pico_i2c_start(struct platform_device *pdev, struct pico_i2c *pico, u8 port)
{
	int ret;

	pico->pdev = pdev;
	pico->port = port;
	ret = dln2_transfer_tx(pdev, PICO_I2C_ENABLE, &port, sizeof(port));
	if (ret)
		return ret;
	ret = pico_i2c_set_frequency(pico, PICO_I2C_DEFAULT_HZ);
	if (ret) {
		pico_i2c_disable(pico);
		return ret;
	}

	pico->adapter.owner = THIS_MODULE;
	pico->adapter.algo = &pico_i2c_algorithm;
	pico->adapter.quirks = &pico_i2c_quirks;
	/* If another master wins, the program decides what to do. The transfer can be a write. */
	pico->adapter.retries = 0;
	pico->adapter.dev.parent = &pdev->dev;
	pico->adapter.dev.groups = pico_i2c_groups;
	i2c_set_adapdata(&pico->adapter, pico);
	snprintf(pico->adapter.name, sizeof(pico->adapter.name), "pico-i2c%s-%s", port ? "2" : "",
		 dev_name(pdev->dev.parent));
	return 0;
}

/* Linux waits here until no program has the bus open */
static void pico_i2c_stop_second(struct pico_i2c_buses *buses)
{
	if (!buses->has_second)
		return;
	i2c_del_adapter(&buses->second.adapter);
	pico_i2c_disable(&buses->second);
	buses->has_second = false;
}

static int pico_i2c_start_second(struct platform_device *pdev, struct pico_i2c_buses *buses)
{
	int ret;

	if (buses->has_second)
		return 0;
	ret = pico_i2c_start(pdev, &buses->second, 1);
	/* The board only refuses it if a pin is in use as GPIO */
	if (ret)
		return ret == -EREMOTEIO ? -EBUSY : ret;
	ret = i2c_add_adapter(&buses->second.adapter);
	if (ret)
		pico_i2c_disable(&buses->second);
	else
		buses->has_second = true;
	return ret;
}

static ssize_t second_bus_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pico_i2c_buses *buses = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(buses->has_second));
}

static ssize_t second_bus_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count)
{
	struct pico_i2c_buses *buses = dev_get_drvdata(dev);
	bool enable;
	int ret = kstrtobool(buf, &enable);

	if (ret)
		return ret;
	ret = mutex_lock_interruptible(&buses->lock);
	if (ret)
		return ret;
	if (enable)
		ret = pico_i2c_start_second(to_platform_device(dev), buses);
	else
		pico_i2c_stop_second(buses);
	mutex_unlock(&buses->lock);
	return ret ?: count;
}
static DEVICE_ATTR_RW(second_bus);

static struct attribute *pico_i2c_second_attrs[] = {
	&dev_attr_second_bus.attr,
	NULL
};

static umode_t pico_i2c_second_is_visible(struct kobject *kobj, struct attribute *attr, int n)
{
	return pico_version(kobj_to_dev(kobj)) >= 0x0015 ? attr->mode : 0;
}

static const struct attribute_group pico_i2c_second_group = {
	.attrs = pico_i2c_second_attrs,
	.is_visible = pico_i2c_second_is_visible,
};

static const struct attribute_group *pico_i2c_device_groups[] = { &pico_i2c_second_group, NULL };

/* The file has already left */
static void pico_i2c_release_second(void *data)
{
	pico_i2c_stop_second(data);
}

static int pico_i2c_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct pico_i2c_buses *buses;
	int ret;

	buses = devm_kzalloc(dev, sizeof(*buses), GFP_KERNEL);
	if (!buses)
		return -ENOMEM;
	mutex_init(&buses->lock);
	platform_set_drvdata(pdev, buses);

	ret = pico_i2c_start(pdev, &buses->first, 0);
	if (ret)
		return dev_err_probe(dev, ret, "the bus could not be enabled\n");
	ret = devm_add_action_or_reset(dev, pico_i2c_disable, &buses->first);
	if (ret)
		return ret;
	ret = devm_i2c_add_adapter(dev, &buses->first.adapter);
	if (ret)
		return ret;
	return devm_add_action_or_reset(dev, pico_i2c_release_second, buses);
}

struct platform_driver pico_i2c_driver = {
	.probe = pico_i2c_probe,
	.driver = {
		.name = "pico-i2c",
		.dev_groups = pico_i2c_device_groups,
	},
};
