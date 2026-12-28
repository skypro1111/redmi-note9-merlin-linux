/* SPDX-License-Identifier: GPL-2.0 */
/*
 * OUR shadow of <linux/of_gpio.h>, which mainline removed together with
 * of_get_named_gpio(). Implemented in compat/ccci_stubs.c.
 */
#ifndef __CCCI_COMPAT_OF_GPIO_H__
#define __CCCI_COMPAT_OF_GPIO_H__
#include <linux/of.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>

int of_get_named_gpio(const struct device_node *np, const char *propname,
		      int index);

/*
 * gpio_get_value() by global GPIO number: the legacy numbered GPIO interface
 * is not built into this kernel (CONFIG_GPIOLIB_LEGACY is not set).
 * See ccci_stubs.c.
 */
int ccci_compat_gpio_get_value(unsigned int gpio);
#ifndef CONFIG_GPIOLIB_LEGACY
#define gpio_get_value(gpio) ccci_compat_gpio_get_value(gpio)
#endif
#endif
