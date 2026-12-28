/* SPDX-License-Identifier: GPL-2.0 */
/*
 * <linux/of_gpio.h> no longer exists. The WMT code only uses it to look up
 * optional board GPIOs (combo-chip pins, wifi_ant_swap_gpio) that the SoC
 * integrated CONNSYS on merlin does not need, so the lookup reports "absent".
 */
#ifndef _PORT_LINUX_OF_GPIO_H
#define _PORT_LINUX_OF_GPIO_H

#include <linux/errno.h>
#include <linux/gpio.h>
#include <linux/of.h>

static inline int port_of_get_named_gpio(const struct device_node *np,
					 const char *propname, int index)
{
	return -ENOENT;
}
#define of_get_named_gpio(np, name, idx) port_of_get_named_gpio((np), (name), (idx))

/*
 * CONFIG_GPIOLIB_LEGACY is off in mt6768_defconfig, so the integer GPIO API
 * the combo-chip code paths use is not there. With no board GPIOs described
 * those paths never run; these only keep them compiling.
 */
#ifndef CONFIG_GPIOLIB_LEGACY
static inline bool gpio_is_valid(int number) { return false; }
static inline int gpio_request(unsigned int gpio, const char *label) { return -ENOSYS; }
static inline void gpio_free(unsigned int gpio) { }
static inline int gpio_direction_input(unsigned int gpio) { return -ENOSYS; }
static inline int gpio_direction_output(unsigned int gpio, int value) { return -ENOSYS; }
static inline int gpio_get_value(unsigned int gpio) { return 0; }
static inline void gpio_set_value(unsigned int gpio, int value) { }
static inline int gpio_to_irq(unsigned int gpio) { return -EINVAL; }
#endif

#endif
