#include "prov.h"
#include "crc.h"
#include "hal.h"

const struct prov_page *prov_get(void)
{
	const struct prov_page *p = (const struct prov_page *)(const void *)hal_flash_ptr(PROV_ADDR);
	if (p->magic != PRV_MAGIC || p->version != 1 || p->hw_id != HW_ID) return 0;
	if (crc32_update(0, p, 1020) != p->crc32) return 0;
	return p;
}
