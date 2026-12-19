#ifndef SHUTTER_BLOB_H
#define SHUTTER_BLOB_H
/* Offline layout for the NX300 1.45 shutter-limit RAM blob (all addresses are
 * ARM32 target addresses, never host pointers). Mirrors the lut-port/QView blob
 * header convention (magic/abi/sizes/entry/config/build_tag) so the proven
 * loader admission patterns can be reused. */
#include "shutter_limit_core.h"

#define SHUTTER_BLOB_MAGIC 0x53484231U /* 'SHB1' */
#define SHUTTER_BLOB_ABI 1U

struct shutter_blob_header {
    unsigned magic;          /* 0x53484231 */
    unsigned abi;            /* 1 */
    unsigned blob_size;      /* total mapped size */
    unsigned code_size;      /* header+text+rodata, mapped r-x, page aligned */
    unsigned data_offset;    /* __data_start, page aligned (== code_size) */
    unsigned data_size;
    unsigned entry;          /* shutter_calc_tv_max_hook offset */
    unsigned config_offset;  /* shutter_config offset inside data */
    unsigned config_size;    /* sizeof(struct nx_shutter_config) == 68 */
    unsigned build_tag;      /* sha256 of blob sources, first 4 bytes LE */
    unsigned reserved[6];    /* must stay zero (checked by loader/build) */
};
typedef char shutter_blob_header_size_check[sizeof(struct shutter_blob_header) == 64 ? 1 : -1];
typedef char shutter_blob_config_size_check[sizeof(struct nx_shutter_config) == 68 ? 1 : -1];

/* Loader admission for a blob file image (shared with the PC test). */
static int shutter_blob_header_valid(const struct shutter_blob_header *h, unsigned file_size,
                                     unsigned build_tag) {
    return h && h->magic == SHUTTER_BLOB_MAGIC && h->abi == SHUTTER_BLOB_ABI &&
           h->build_tag == build_tag &&
           h->blob_size == file_size && h->blob_size >= 4096 &&
           h->data_offset >= 4096 && h->data_offset % 4096 == 0 &&
           h->data_offset <= h->blob_size && h->code_size == h->data_offset &&
           h->data_size > 0 && h->data_size == h->blob_size - h->data_offset &&
           h->config_size == sizeof(struct nx_shutter_config) &&
           h->config_offset >= h->data_offset && h->config_offset % 4 == 0 &&
           h->config_offset <= h->blob_size - h->config_size &&
           h->entry >= 64 && h->entry < h->code_size && !(h->entry % 4) &&
           h->reserved[0] == 0 && h->reserved[1] == 0 && h->reserved[2] == 0 &&
           h->reserved[3] == 0 && h->reserved[4] == 0 && h->reserved[5] == 0;
}
#endif
