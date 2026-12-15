/* od_module_mark.c -- see od_module_mark.h. */
#include "od_module_mark.h"

#include <string.h>

#include "od_flash_nor.h"
#include "od_hal_spi.h"

static bool filled(const uint8_t *p, uint32_t n, uint8_t v)
{
	for (uint32_t i = 0u; i < n; i++) {
		if (p[i] != v) {
			return false;
		}
	}
	return true;
}

bool od_module_mark_ids(uint8_t jedec[3], uint8_t uid[16])
{
	static const uint8_t uid_cmd[5] = { 0x4Bu, 0u, 0u, 0u, 0u };
	const uint8_t jedec_cmd = 0x9Fu;
	uint8_t again[16];

	return od_hal_spi_xfer(&jedec_cmd, 1u, jedec, 3u) == OD_HAL_SPI_OK
	       && od_hal_spi_xfer(uid_cmd, sizeof uid_cmd, uid, 16u) == OD_HAL_SPI_OK
	       && od_hal_spi_xfer(uid_cmd, sizeof uid_cmd, again, sizeof again) == OD_HAL_SPI_OK
	       && memcmp(uid, again, sizeof again) == 0 && !filled(uid, 16u, 0x00u)
	       && !filled(uid, 16u, 0xFFu);
}

void od_nor_mark_medium(const uint8_t jedec[3], const uint8_t uid[16],
			   uint8_t out[OD_STORE_MARK_ID_SIZE])
{
	memcpy(out, jedec, 3u);
	memcpy(&out[3], uid, OD_STORE_MARK_ID_SIZE - 3u);
	for (unsigned i = 0u; i < 3u; i++) {
		out[3u + i] ^= uid[OD_STORE_MARK_ID_SIZE - 3u + i];
	}
}

od_legacy_mark_t od_module_mark_legacy(void)
{
	static uint8_t page[OD_STORE_MARK_PAGE_SIZE];
	const od_flash_nor_info_t *nor = od_flash_nor_info();
	uint8_t prefix[OD_STORE_MARK_PREFIX_SIZE];
	uint8_t jedec[3];
	uint8_t uid[16];
	uint8_t medium[OD_STORE_MARK_ID_SIZE];
	uint8_t device[OD_STORE_MARK_ID_SIZE];
	od_store_mark_log_t log;
	od_store_mark_live_t live;

	if (nor == NULL || !nor->present || !od_flash_nor_read(0u, prefix, sizeof prefix)
	    || !od_module_mark_ids(jedec, uid) || jedec[0] != nor->manufacturer
	    || jedec[1] != nor->mem_type || jedec[2] != nor->capacity_code) {
		return OD_LEGACY_MARK_UNPROVEN;
	}
	od_store_mark_log_init(&log);
	for (uint8_t i = OD_STORE_MARK_PAGE_FIRST; i <= OD_STORE_MARK_PAGE_LAST; i++) {
		if (!od_flash_nor_read((uint32_t)i * OD_STORE_MARK_PAGE_SIZE, page, sizeof page)
		    || !od_store_mark_log_page(&log, i, page)) {
			return OD_LEGACY_MARK_UNREADABLE;
		}
	}
	od_nor_mark_medium(jedec, uid, medium);
	od_store_mark_device(device);
	od_store_mark_log_live(&log, device, medium,
			       od_store_mark_bind_raw(prefix, 0u, nor->size_bytes), &live);
	return live.nonce != 0u ? OD_LEGACY_MARK_ADOPTED : OD_LEGACY_MARK_UNADOPTED;
}
