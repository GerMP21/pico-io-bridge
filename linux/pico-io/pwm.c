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

/* Linux 6.17 has /dev/pwmchipN, only for the drivers with waveforms */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 17, 0)
#define PICO_PWM_WAVEFORMS
#endif

#ifdef PICO_PWM_WAVEFORMS
/* What the board does, in its own steps. Without a signal, count is 0. */
struct pico_pwm_signal {
	u16 count;
	/* The first part of the period, which is high, or low if it is inverted */
	u16 first;
	u8 divider;
	bool inverted;
};
#endif

struct pico_pwm {
	struct platform_device *pdev;
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 9, 0)
	struct pwm_chip chip;
#endif
#ifdef PICO_PWM_WAVEFORMS
	/* The signal of each channel, and none after it is requested */
	struct pico_pwm_signal now[PICO_PWM_CHANNELS];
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

#ifdef PICO_PWM_WAVEFORMS
	to_pico(chip)->now[pwm->hwpwm] = (struct pico_pwm_signal) { };
#endif
	return pico_pwm_send(chip, PICO_PWM_REQUEST, tx, sizeof(tx));
}

static void pico_pwm_free(struct pwm_chip *chip, struct pwm_device *pwm)
{
	u8 tx[] = { pwm->hwpwm, 0 };

	pico_pwm_send(chip, PICO_PWM_REQUEST, tx, sizeof(tx));
}

struct pico_pwm_set {
	u8 channel;
	u8 enable;
	u8 inverted;
	__le32 period_ns;
	__le32 high_ns;
} __packed;

#ifdef PICO_PWM_WAVEFORMS

/* The same as in dln2-pwm.c */
#define PICO_PWM_CYCLE_NS	10
#define PICO_PWM_MAX_COUNT	65535

static int pico_pwm_round_tohw(struct pwm_chip *chip, struct pwm_device *pwm,
			       const struct pwm_waveform *wf, void *wfhw)
{
	struct pico_pwm_signal *signal = wfhw;
	u32 cycles, before, divider, step, high;

	*signal = (struct pico_pwm_signal) { };
	if (!wf->period_length_ns)
		return 0;
	/* A longer period isn't rounded down, because it could be a mistake */
	if (wf->period_length_ns < PICO_PWM_MIN_NS || wf->period_length_ns > PICO_PWM_MAX_NS)
		return -EINVAL;

	cycles = (u32)wf->period_length_ns / PICO_PWM_CYCLE_NS;
	/* Until the board, which calculates it again, obtains the same */
	do {
		before = cycles;
		divider = DIV_ROUND_UP(cycles, PICO_PWM_MAX_COUNT);
		cycles = cycles / divider * divider;
	} while (cycles != before);

	step = divider * PICO_PWM_CYCLE_NS;
	signal->divider = divider;
	signal->count = cycles / divider;
	high = min_t(u32, (u32)wf->duty_length_ns / step, signal->count);
	/* The board can only start with the pulse or end with it */
	signal->inverted = wf->duty_offset_ns &&
			   wf->duty_offset_ns + wf->duty_length_ns >= wf->period_length_ns;
	signal->first = signal->inverted ? signal->count - high : high;
	return 0;
}

static int pico_pwm_round_fromhw(struct pwm_chip *chip, struct pwm_device *pwm,
				 const void *wfhw, struct pwm_waveform *wf)
{
	const struct pico_pwm_signal *signal = wfhw;
	u32 step = signal->divider * PICO_PWM_CYCLE_NS;

	*wf = (struct pwm_waveform) {
		.period_length_ns = signal->count * step,
		.duty_length_ns = signal->first * step,
	};
	if (signal->inverted) {
		wf->duty_length_ns = (signal->count - signal->first) * step;
		/* Without a pulse there is nothing to move */
		if (wf->duty_length_ns)
			wf->duty_offset_ns = signal->first * step;
	}
	return 0;
}

static int pico_pwm_read(struct pwm_chip *chip, struct pwm_device *pwm, void *wfhw)
{
	struct pico_pwm_signal *signal = wfhw;

	*signal = to_pico(chip)->now[pwm->hwpwm];
	return 0;
}

static int pico_pwm_write(struct pwm_chip *chip, struct pwm_device *pwm, const void *wfhw)
{
	const struct pico_pwm_signal *signal = wfhw;
	struct pico_pwm_signal *now = &to_pico(chip)->now[pwm->hwpwm];
	u32 step = signal->divider * PICO_PWM_CYCLE_NS;
	struct pico_pwm_set tx = {
		.channel = pwm->hwpwm,
		.enable = !!signal->count,
		.inverted = signal->inverted,
		.period_ns = cpu_to_le32(signal->count * step),
		.high_ns = cpu_to_le32(signal->first * step),
	};
	int ret;

	if (!signal->count) {
		/* The pin doesn't change before the first signal */
		if (!now->count)
			return 0;
		/*
		 * It stays at the level of the end of the last one. If that one was always high, only the polarity
		 * that sysfs keeps says which level is off.
		 */
		tx.inverted = test_bit(PWMF_EXPORTED, &pwm->flags) ?
			      pwm->state.polarity == PWM_POLARITY_INVERSED : now->inverted;
	}
	ret = pico_pwm_send(chip, PICO_PWM_SET, &tx, sizeof(tx));
	if (!ret)
		*now = *signal;
	return ret;
}

static const struct pwm_ops pico_pwm_ops = {
	.request = pico_pwm_request,
	.free = pico_pwm_free,
	.sizeof_wfhw = sizeof(struct pico_pwm_signal),
	.round_waveform_tohw = pico_pwm_round_tohw,
	.round_waveform_fromhw = pico_pwm_round_fromhw,
	.read_waveform = pico_pwm_read,
	.write_waveform = pico_pwm_write,
};

#else

static int pico_pwm_apply(struct pwm_chip *chip, struct pwm_device *pwm, const struct pwm_state *state)
{
	struct pico_pwm_set tx = {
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

#endif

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
