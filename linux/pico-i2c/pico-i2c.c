// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * I2C bus of the Pico USB I/O Board.
 *
 * The driver i2c-dln2 has a fixed clock, and releases the bus between a write and a read, because it sends
 * them one by one. This one sends them together, in a command that only this board has, and lets the clock
 * be changed in the file bus_frequency of the adapter. It takes the place of i2c-dln2 only in this board.
 */
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/mfd/dln2.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/usb.h>

#define PICO_VENDOR	0x1d50
#define PICO_PRODUCT	0x6170
/* The first version with these commands */
#define PICO_VERSION	0x0014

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
	struct i2c_adapter adapter;
	u32 hz;
	/* The adapter only makes one transfer at a time */
	u8 command[PICO_I2C_MAX_COMMAND];
	u8 response[1 + PICO_I2C_MAX_LEN];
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

	pico->command[0] = 0;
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
	} __packed tx = { .hz = cpu_to_le32(hz) };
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
	u8 port = 0;

	dln2_transfer(pico->pdev, PICO_I2C_DISABLE, &port, sizeof(port), NULL, NULL);
}

static int pico_i2c_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct pico_i2c *pico;
	u8 port = 0;
	int ret;

	pico = devm_kzalloc(dev, sizeof(*pico), GFP_KERNEL);
	if (!pico)
		return -ENOMEM;
	pico->pdev = pdev;

	ret = dln2_transfer(pdev, PICO_I2C_ENABLE, &port, sizeof(port), NULL, NULL);
	if (ret < 0)
		return dev_err_probe(dev, ret, "the bus could not be enabled\n");
	ret = devm_add_action_or_reset(dev, pico_i2c_disable, pico);
	if (ret)
		return ret;
	ret = pico_i2c_set_frequency(pico, PICO_I2C_DEFAULT_HZ);
	if (ret)
		return dev_err_probe(dev, ret, "the clock could not be set\n");

	pico->adapter.owner = THIS_MODULE;
	pico->adapter.algo = &pico_i2c_algorithm;
	pico->adapter.quirks = &pico_i2c_quirks;
	pico->adapter.retries = 3;
	pico->adapter.dev.parent = dev;
	pico->adapter.dev.groups = pico_i2c_groups;
	i2c_set_adapdata(&pico->adapter, pico);
	snprintf(pico->adapter.name, sizeof(pico->adapter.name), "pico-i2c-%s", dev_name(dev->parent));
	return devm_i2c_add_adapter(dev, &pico->adapter);
}

static struct platform_driver pico_i2c_driver = {
	.probe = pico_i2c_probe,
	.driver.name = "pico-i2c",
};

static bool is_pico_i2c(struct device *dev)
{
	struct usb_device *usb;

	/* The functions of dln2 are children of a USB interface */
	if (strcmp(to_platform_device(dev)->name, "dln2-i2c") || !dev->parent || !dev->parent->type ||
	    strcmp(dev->parent->type->name ?: "", "usb_interface"))
		return false;

	usb = interface_to_usbdev(to_usb_interface(dev->parent));
	return le16_to_cpu(usb->descriptor.idVendor) == PICO_VENDOR &&
	       le16_to_cpu(usb->descriptor.idProduct) == PICO_PRODUCT &&
	       le16_to_cpu(usb->descriptor.bcdDevice) >= PICO_VERSION;
}

/* Which driver the device is for. Any, with an empty name. */
static int set_override(struct device *dev, const char *name)
{
#ifdef PLATFORM_DRIVER_OVERRIDE
	return driver_set_override(dev, &to_platform_device(dev)->driver_override, name, strlen(name));
#else
	return device_set_driver_override(dev, name);
#endif
}

static int notify(struct notifier_block *nb, unsigned long action, void *data)
{
	struct device *dev = data;

	/* Before Linux looks for its driver */
	if (action == BUS_NOTIFY_ADD_DEVICE && is_pico_i2c(dev) &&
	    set_override(dev, pico_i2c_driver.driver.name))
		dev_warn(dev, "i2c-dln2 keeps the bus\n");
	return NOTIFY_DONE;
}

static struct notifier_block notifier = { .notifier_call = notify };

/* Boards that were already connected, probably with i2c-dln2 */
static int take(struct device *dev, void *unused)
{
	if (is_pico_i2c(dev) && dev->driver != &pico_i2c_driver.driver &&
	    !set_override(dev, pico_i2c_driver.driver.name)) {
		device_release_driver(dev);
		if (device_attach(dev) < 0)
			dev_warn(dev, "the bus could not be taken\n");
	}
	return 0;
}

static int give_back(struct device *dev, void *unused)
{
	if (is_pico_i2c(dev) && !set_override(dev, "") && device_attach(dev) < 0)
		dev_warn(dev, "the bus could not be given back\n");
	return 0;
}

static int __init pico_i2c_init(void)
{
	int ret = platform_driver_register(&pico_i2c_driver);

	if (ret)
		return ret;
	ret = bus_register_notifier(&platform_bus_type, &notifier);
	if (ret) {
		platform_driver_unregister(&pico_i2c_driver);
		return ret;
	}
	bus_for_each_dev(&platform_bus_type, NULL, NULL, take);
	return 0;
}

static void __exit pico_i2c_exit(void)
{
	bus_unregister_notifier(&platform_bus_type, &notifier);
	platform_driver_unregister(&pico_i2c_driver);
	bus_for_each_dev(&platform_bus_type, NULL, NULL, give_back);
}

module_init(pico_i2c_init);
module_exit(pico_i2c_exit);

MODULE_DESCRIPTION("I2C bus of the Pico USB I/O Board");
MODULE_LICENSE("Dual MIT/GPL");
