// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * GPIO of the Pico USB I/O Board.
 *
 * With the driver gpio-dln2, Linux joins the edges that arrive together, and reads the line again to know
 * their direction, when it can have changed. This one gives them one at a time, each with the level that the
 * board saw. It also has the pull resistors, debouncing, and changes of several lines at once.
 */
#include <linux/gpio/driver.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/kfifo.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#define PICO_GPIO_CMD(cmd)	DLN2_CMD(cmd, 0x01)
#define PICO_GPIO_GET		PICO_GPIO_CMD(0x0b)
#define PICO_GPIO_SET		PICO_GPIO_CMD(0x0c)
#define PICO_GPIO_EVENT		PICO_GPIO_CMD(0x0f)
#define PICO_GPIO_ENABLE	PICO_GPIO_CMD(0x10)
#define PICO_GPIO_DISABLE	PICO_GPIO_CMD(0x11)
#define PICO_GPIO_DIRECTION	PICO_GPIO_CMD(0x13)
#define PICO_GPIO_EVENTS	PICO_GPIO_CMD(0x1e)
/* Only this board has these */
#define PICO_GPIO_BIAS		PICO_GPIO_CMD(0x40)
#define PICO_GPIO_DEBOUNCE	PICO_GPIO_CMD(0x41)
#define PICO_GPIO_GET_ALL	PICO_GPIO_CMD(0x42)
#define PICO_GPIO_SET_ALL	PICO_GPIO_CMD(0x43)

enum { BIAS_NONE, BIAS_UP, BIAS_DOWN };
enum { EVENTS_NONE, EVENTS_BOTH, EVENTS_RISING, EVENTS_FALLING };

#define PICO_GPIO_LINES		29

struct pico_gpio_event {
	u8 line;
	u8 level;
	/* The one that the events of the line had when it arrived */
	u8 generation;
};

struct pico_gpio {
	struct platform_device *pdev;
	struct gpio_chip chip;
	struct pico_onewire *onewire;
	unsigned long outputs;

	struct mutex irq_lock;
	unsigned long unmasked;
	u8 type[PICO_GPIO_LINES];
	/* What the board was told */
	u8 events[PICO_GPIO_LINES];
	u8 generation[PICO_GPIO_LINES];

	spinlock_t queue_lock;
	DECLARE_KFIFO(queue, struct pico_gpio_event, 1024);
	struct work_struct work;
	/* The event that is being given, and who gives it */
	struct task_struct *giver;
	struct pico_gpio_event given;
	/* How many times there was no room for some edges, in the board or here */
	atomic_t lost;
};

static const char *const pico_gpio_names[PICO_GPIO_LINES] = {
	"GP0", "GP1", "GP2", "GP3", "GP4", "GP5", "GP6", "GP7", "GP8", "GP9", "GP10", "GP11", "GP12", "GP13",
	"GP14", "GP15", "GP16", "GP17", "GP18", "GP19", "GP20", "GP21", "GP22", "GP23", "GP24", "GP25", "GP26",
	"GP27", "GP28",
};

static int pico_gpio_command(struct pico_gpio *pico, u16 command, unsigned int line, int value)
{
	struct {
		__le16 line;
		u8 value;
	} __packed tx = { cpu_to_le16(line), value };

	return dln2_transfer_tx(pico->pdev, command, &tx, value < 0 ? sizeof(tx.line) : sizeof(tx));
}

static int pico_gpio_request(struct gpio_chip *chip, unsigned int line)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	int ret = pico_gpio_command(pico, PICO_GPIO_ENABLE, line, -1);

	clear_bit(line, &pico->outputs);
	/* The board only refuses it if something else has the pin */
	return ret == -EREMOTEIO ? -EBUSY : ret;
}

static void pico_gpio_free(struct gpio_chip *chip, unsigned int line)
{
	pico_gpio_command(gpiochip_get_data(chip), PICO_GPIO_DISABLE, line, -1);
}

static int pico_gpio_get_direction(struct gpio_chip *chip, unsigned int line)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);

	return test_bit(line, &pico->outputs) ? GPIO_LINE_DIRECTION_OUT : GPIO_LINE_DIRECTION_IN;
}

static int pico_gpio_direction_input(struct gpio_chip *chip, unsigned int line)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	int ret = pico_gpio_command(pico, PICO_GPIO_DIRECTION, line, 0);

	if (!ret)
		clear_bit(line, &pico->outputs);
	return ret;
}

static int pico_gpio_direction_output(struct gpio_chip *chip, unsigned int line, int value)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	int ret = pico_gpio_command(pico, PICO_GPIO_SET, line, !!value);

	if (!ret)
		ret = pico_gpio_command(pico, PICO_GPIO_DIRECTION, line, 1);
	if (!ret)
		set_bit(line, &pico->outputs);
	return ret;
}

/* The level of the pin, also of an output, which something else can be forcing */
static int pico_gpio_get(struct gpio_chip *chip, unsigned int line)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	__le16 tx = cpu_to_le16(line);
	u8 rx[3];
	unsigned int len = sizeof(rx);
	int ret;

	/* Who receives an event asks for the level to know its direction */
	if (READ_ONCE(pico->giver) == current && pico->given.line == line)
		return pico->given.level;

	ret = dln2_transfer(pico->pdev, PICO_GPIO_GET, &tx, sizeof(tx), rx, &len);
	if (ret < 0)
		return ret;
	return len == sizeof(rx) ? !!rx[2] : -EPROTO;
}

static int pico_gpio_get_multiple(struct gpio_chip *chip, unsigned long *mask, unsigned long *bits)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	__le32 rx;
	unsigned int len = sizeof(rx);
	int ret = dln2_transfer_rx(pico->pdev, PICO_GPIO_GET_ALL, &rx, &len);

	if (ret < 0)
		return ret;
	if (len != sizeof(rx))
		return -EPROTO;
	*bits = (*bits & ~*mask) | (le32_to_cpu(rx) & *mask);
	return 0;
}

static int pico_gpio_set_value(struct gpio_chip *chip, unsigned int line, int value)
{
	return pico_gpio_command(gpiochip_get_data(chip), PICO_GPIO_SET, line, !!value);
}

static int pico_gpio_set_values(struct gpio_chip *chip, unsigned long *mask, unsigned long *bits)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	__le32 tx[] = { cpu_to_le32(*mask), cpu_to_le32(*bits) };

	return dln2_transfer_tx(pico->pdev, PICO_GPIO_SET_ALL, tx, sizeof(tx));
}

#ifdef GPIO_SET_RETURNS_INT
#define pico_gpio_set pico_gpio_set_value
#define pico_gpio_set_multiple pico_gpio_set_values
#else
static void pico_gpio_set(struct gpio_chip *chip, unsigned int line, int value)
{
	pico_gpio_set_value(chip, line, value);
}

static void pico_gpio_set_multiple(struct gpio_chip *chip, unsigned long *mask, unsigned long *bits)
{
	pico_gpio_set_values(chip, mask, bits);
}
#endif

static int pico_gpio_set_config(struct gpio_chip *chip, unsigned int line, unsigned long config)
{
	struct pico_gpio *pico = gpiochip_get_data(chip);
	struct {
		__le16 line;
		__le32 us;
	} __packed debounce = { cpu_to_le16(line), cpu_to_le32(pinconf_to_config_argument(config)) };

	switch (pinconf_to_config_param(config)) {
	case PIN_CONFIG_BIAS_DISABLE:
		return pico_gpio_command(pico, PICO_GPIO_BIAS, line, BIAS_NONE);
	case PIN_CONFIG_BIAS_PULL_UP:
		return pico_gpio_command(pico, PICO_GPIO_BIAS, line, BIAS_UP);
	case PIN_CONFIG_BIAS_PULL_DOWN:
		return pico_gpio_command(pico, PICO_GPIO_BIAS, line, BIAS_DOWN);
	case PIN_CONFIG_INPUT_DEBOUNCE:
		return dln2_transfer_tx(pico->pdev, PICO_GPIO_DEBOUNCE, &debounce, sizeof(debounce));
	default:
		/* Linux does open drain and open source by itself, with the direction */
		return -ENOTSUPP;
	}
}

static void pico_gpio_irq_mask(struct irq_data *data)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct pico_gpio *pico = gpiochip_get_data(chip);

	clear_bit(irqd_to_hwirq(data), &pico->unmasked);
	gpiochip_disable_irq(chip, irqd_to_hwirq(data));
}

static void pico_gpio_irq_unmask(struct irq_data *data)
{
	struct gpio_chip *chip = irq_data_get_irq_chip_data(data);
	struct pico_gpio *pico = gpiochip_get_data(chip);

	gpiochip_enable_irq(chip, irqd_to_hwirq(data));
	set_bit(irqd_to_hwirq(data), &pico->unmasked);
}

static int pico_gpio_irq_set_type(struct irq_data *data, unsigned int type)
{
	struct pico_gpio *pico = gpiochip_get_data(irq_data_get_irq_chip_data(data));
	u8 *events = &pico->type[irqd_to_hwirq(data)];

	switch (type) {
	case IRQ_TYPE_EDGE_BOTH:
		*events = EVENTS_BOTH;
		return 0;
	case IRQ_TYPE_EDGE_RISING:
		*events = EVENTS_RISING;
		return 0;
	case IRQ_TYPE_EDGE_FALLING:
		*events = EVENTS_FALLING;
		return 0;
	default:
		return -EINVAL;
	}
}

static void pico_gpio_irq_bus_lock(struct irq_data *data)
{
	struct pico_gpio *pico = gpiochip_get_data(irq_data_get_irq_chip_data(data));

	mutex_lock(&pico->irq_lock);
}

/* The changes of above can't sleep, so the board is told here */
static void pico_gpio_irq_bus_sync_unlock(struct irq_data *data)
{
	struct pico_gpio *pico = gpiochip_get_data(irq_data_get_irq_chip_data(data));
	unsigned int line = irqd_to_hwirq(data);
	u8 events = test_bit(line, &pico->unmasked) ? pico->type[line] : EVENTS_NONE;
	struct {
		__le16 line;
		u8 events;
		__le16 period;
	} __packed tx = { cpu_to_le16(line), events };
	int ret;

	if (events != pico->events[line]) {
		ret = dln2_transfer_tx(pico->pdev, PICO_GPIO_EVENTS, &tx, sizeof(tx));
		if (!ret)
			pico->events[line] = events;
		else if (ret != -ENODEV)
			dev_err(&pico->pdev->dev, "line %u can't have those events: %d\n", line, ret);
		/* The board sends no more, and the ones that arrived are not for the next one who asks */
		if (events == EVENTS_NONE)
			WRITE_ONCE(pico->generation[line], pico->generation[line] + 1);
	}
	mutex_unlock(&pico->irq_lock);
}

static const struct irq_chip pico_gpio_irq_chip = {
	.name = "pico-gpio",
	.irq_mask = pico_gpio_irq_mask,
	.irq_unmask = pico_gpio_irq_unmask,
	.irq_set_type = pico_gpio_irq_set_type,
	.irq_bus_lock = pico_gpio_irq_bus_lock,
	.irq_bus_sync_unlock = pico_gpio_irq_bus_sync_unlock,
	.flags = IRQCHIP_IMMUTABLE,
	GPIOCHIP_IRQ_RESOURCE_HELPERS,
};

/* Gives the events one at a time. A nested interrupt has been attended when handle_nested_irq() returns. */
static void pico_gpio_work(struct work_struct *work)
{
	struct pico_gpio *pico = container_of(work, struct pico_gpio, work);
	unsigned int irq;

	WRITE_ONCE(pico->giver, current);
	while (kfifo_get(&pico->queue, &pico->given)) {
		if (pico->given.generation != READ_ONCE(pico->generation[pico->given.line]))
			continue;
		/* The board can announce a line that nobody has asked for. Zero would be an interrupt of the computer. */
		irq = irq_find_mapping(pico->chip.irq.domain, pico->given.line);
		if (irq)
			handle_nested_irq(irq);
	}
	WRITE_ONCE(pico->giver, NULL);
}

/* It can't sleep */
static void pico_gpio_event(struct platform_device *pdev, u16 echo, const void *data, int len)
{
	struct pico_gpio *pico = platform_get_drvdata(pdev);
	const struct {
		__le16 count;
		u8 lost;
		__le16 line;
		u8 level;
	} __packed *message = data;
	struct pico_gpio_event event;
	unsigned long flags;
	bool lost;

	if (len < sizeof(*message) || le16_to_cpu(message->line) >= PICO_GPIO_LINES)
		return;
	event.line = le16_to_cpu(message->line);
	event.level = !!message->level;
	event.generation = READ_ONCE(pico->generation[event.line]);

	spin_lock_irqsave(&pico->queue_lock, flags);
	lost = !kfifo_put(&pico->queue, event);
	spin_unlock_irqrestore(&pico->queue_lock, flags);
	if (lost || message->lost) {
		atomic_inc(&pico->lost);
		dev_warn_ratelimited(&pdev->dev, "the lines change too fast, and some edges were lost\n");
	}
	schedule_work(&pico->work);
}

static void pico_gpio_stop(void *data)
{
	struct pico_gpio *pico = data;

	dln2_unregister_event_cb(pico->pdev, PICO_GPIO_EVENT);
	cancel_work_sync(&pico->work);
}

struct pico_onewire *pico_gpio_onewire(struct device *dev)
{
	struct pico_gpio *pico = dev_get_drvdata(dev);

	return pico->onewire;
}

static int pico_gpio_probe(struct platform_device *pdev)
{
	struct pico_gpio *pico = devm_kzalloc(&pdev->dev, sizeof(*pico), GFP_KERNEL);
	struct gpio_irq_chip *irq;
	int ret;

	if (!pico)
		return -ENOMEM;
	pico->pdev = pdev;
	mutex_init(&pico->irq_lock);
	spin_lock_init(&pico->queue_lock);
	INIT_KFIFO(pico->queue);
	INIT_WORK(&pico->work, pico_gpio_work);

	pico->chip.label = "pico-gpio";
	pico->chip.parent = &pdev->dev;
	pico->chip.owner = THIS_MODULE;
	pico->chip.base = -1;
	pico->chip.ngpio = PICO_GPIO_LINES;
	pico->chip.names = pico_gpio_names;
	pico->chip.can_sleep = true;
	pico->chip.request = pico_gpio_request;
	pico->chip.free = pico_gpio_free;
	pico->chip.get_direction = pico_gpio_get_direction;
	pico->chip.direction_input = pico_gpio_direction_input;
	pico->chip.direction_output = pico_gpio_direction_output;
	pico->chip.get = pico_gpio_get;
	pico->chip.get_multiple = pico_gpio_get_multiple;
	pico->chip.set = pico_gpio_set;
	pico->chip.set_multiple = pico_gpio_set_multiple;
	pico->chip.set_config = pico_gpio_set_config;

	irq = &pico->chip.irq;
	gpio_irq_chip_set_chip(irq, &pico_gpio_irq_chip);
	irq->handler = handle_simple_irq;
	irq->default_type = IRQ_TYPE_NONE;
	irq->threaded = true;

	platform_set_drvdata(pdev, pico);
	ret = devm_gpiochip_add_data(&pdev->dev, &pico->chip, pico);
	if (ret)
		return ret;
	ret = dln2_register_event_cb(pdev, PICO_GPIO_EVENT, pico_gpio_event);
	if (ret)
		return ret;
	/* It runs before the lines leave */
	ret = devm_add_action_or_reset(&pdev->dev, pico_gpio_stop, pico);
	if (ret)
		return ret;
	ret = pico_pwm_create(pdev);
	if (ret)
		return ret;
	pico->onewire = pico_onewire_create(pdev);
	return PTR_ERR_OR_ZERO(pico->onewire);
}

static ssize_t edges_lost_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pico_gpio *pico = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%u\n", (unsigned int)atomic_read(&pico->lost));
}
static DEVICE_ATTR_RO(edges_lost);

static struct attribute *pico_gpio_attrs[] = {
	&dev_attr_edges_lost.attr,
	NULL
};

static const struct attribute_group pico_gpio_group = {
	.attrs = pico_gpio_attrs,
};

static const struct attribute_group *pico_gpio_groups[] = {
	&pico_gpio_group,
	&pico_onewire_group,
	NULL
};

struct platform_driver pico_gpio_driver = {
	.probe = pico_gpio_probe,
	.driver = {
		.name = "pico-gpio",
		.dev_groups = pico_gpio_groups,
	},
};
