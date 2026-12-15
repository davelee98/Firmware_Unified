/* Ownership-mark evidence of the XIAO nRF52840 module's flash (protocol 13.5). */
#ifndef OD_MODULE_MARK_H
#define OD_MODULE_MARK_H

#include <stdbool.h>
#include <stdint.h>

#include "od_store_adopt.h"
#include "od_store_mark.h"

#ifdef __cplusplus
extern "C" {
#endif

/* JEDEC bytes, then the unique ID twice (4Bh and four dummy bytes, P25Q16H section 10.41), on
 * the module bus the caller has open with the part awake. False unless both ID reads agree and
 * name a programmed ID. */
bool od_module_mark_ids(uint8_t jedec[3], uint8_t uid[16]);

/* The medium identity a mark names for a SPI NOR part, the module's or the carrier's: the JEDEC
 * bytes, then the 16-byte unique ID folded into the 13 bytes left, its last three bytes XORed
 * onto its first three. */
void od_nor_mark_medium(const uint8_t jedec[3], const uint8_t uid[16],
			   uint8_t out[OD_STORE_MARK_ID_SIZE]);

/* For the mounted module store, with the bus open and the part awake: ADOPTED or UNADOPTED for
 * the mark that names this device, the part and its layout; UNREADABLE when the layout and the
 * part are proven and a mark page cannot be read; UNPROVEN otherwise. */
od_legacy_mark_t od_module_mark_legacy(void);

#ifdef __cplusplus
}
#endif

#endif /* OD_MODULE_MARK_H */
