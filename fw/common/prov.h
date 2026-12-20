#pragma once
#include "layout.h"
/* Returns the provisioning page if magic, version, hw_id and CRC32 are valid, else NULL. */
const struct prov_page *prov_get(void);
