// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * PWM of the Pico USB I/O Board, in GP2, GP3 and GP10. Each pin is GPIO until a program asks for its channel.
 *
 * GP2 and GP3 have the same counter, so they can't have different periods at the same time.
 */
#include <linux/limits.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pwm.h>
#include <linux/version.h>
#include <linux/mfd/dln2.h>
#include "pico-io.h"

#if IS_ENABLED(CONFIG_PWM)

#define PICO_PWM_REQUEST	DLN2_CMD(0x60, 0x01)
#define PICO_PWM_SET		DLN2_CMD(0x61, 0x01)

#define PICO_PWM_CHANNELS	3
#define PICO_PWM_MIN_NS		20
#define PICO_PWM_MAX_NS		167114250

struct pico_pwm {
	struct platform_device *pdev;
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
	struct pwm_chip chip;
#endif
};

static struct pico_pwm *to_pico(struct pwm_chip *chip)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
	return container_of(chip, struct pico_pwm, chip);
#else
	return pwmchip_get_drvdata(chip);
#endif
}

/* The board only refuses what is right if the pin is in use, or the other pin has another period */
static int pico_pwm_send(struct pwm_chip *chip, u16 command, const void *data, unsigned int len)
{
	int ret = dln2_transfer_tx(to_pico(chip)->pdev, command, data, len);

	return ret == -EREMOTEIO ? -EBUSY : ret;
}

static int pico_pwm_request(struct pwm_chip *chip, struct pwm_device *pwm)
{
	u8 tx[] = { pwm->hwpwm, 1 };

	return pico_pwm_send(chip, PICO_PWM_REQUEST, tx, sizeof(tx));
}

static void pico_pwm_free(struct pwm_chip *chip, struct pwm_device *pwm)
{
	u8 tx[] = { pwm->hwpwm, 0 };

	pico_pwm_send(chip, PICO_PWM_REQUEST, tx, sizeof(tx));
}

static int pico_pwm_apply(struct pwm_chip *chip, struct pwm_device *pwm, const struct pwm_state *state)
{
	struct {
		u8 channel;
		u8 enable;
		u8 inverted;
		__le32 period_ns;
		__le32 high_ns;
	} __packed tx = {
		.channel = pwm->hwpwm,
		.enable = state->enabled,
		.inverted = state->polarity == PWM_POLARITY_INVERSED,
	};

	if (state->enabled) {
		if (state->period < PICO_PWM_MIN_NS || state->period > PICO_PWM_MAX_NS)
			return -EINVAL;
		tx.period_ns = cpu_to_le32(state->period);
		tx.high_ns = cpu_to_le32(state->duty_cycle);
	} else if (!pwm->state.enabled) {
		/* The pin doesn't change before the first signal */
		return 0;
	}
	return pico_pwm_send(chip, PICO_PWM_SET, &tx, sizeof(tx));
}

static const struct pwm_ops pico_pwm_ops = {
	.request = pico_pwm_request,
	.free = pico_pwm_free,
	.apply = pico_pwm_apply,
};

/* Does nothing if the board has a firmware without it */
int pico_pwm_create(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct pwm_chip *chip;
	struct pico_pwm *pico;

	if (pico_version(dev) < 0x0015)
		return 0;
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
	pico = devm_kzalloc(dev, sizeof(*pico), GFP_KERNEL);
	if (!pico)
		return -ENOMEM;
	chip = &pico->chip;
	chip->dev = dev;
	chip->npwm = PICO_PWM_CHANNELS;
#else
	chip = devm_pwmchip_alloc(dev, PICO_PWM_CHANNELS, sizeof(*pico));
	if (IS_ERR(chip))
		return PTR_ERR(chip);
	pico = pwmchip_get_drvdata(chip);
#endif
	pico->pdev = pdev;
	chip->ops = &pico_pwm_ops;
	return devm_pwmchip_add(dev, chip);
}

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 13, 0)
MODULE_IMPORT_NS(PWM);
#else
MODULE_IMPORT_NS("PWM");
#endif

#else
int pico_pwm_create(struct platform_device *pdev)
{
	return 0;
}
#endif
