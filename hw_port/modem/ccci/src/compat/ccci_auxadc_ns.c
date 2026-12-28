// SPDX-License-Identifier: GPL-2.0
/*
 * OUR file, linked into ccci_auxadc.ko: the IIO consumer functions that
 * eccci/ccci_auxadc.c calls are in a symbol namespace in mainline. The vendor
 * file is left unedited; the import lives here.
 */
#include <linux/module.h>

MODULE_IMPORT_NS("IIO_CONSUMER");
