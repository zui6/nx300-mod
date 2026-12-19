#ifndef QVIEW_BLOB_H
#define QVIEW_BLOB_H
/* Offline prototype layout for the QView RAM blob (all addresses are ARM32
 * target addresses, never host pointers). Mirrors the lut-port blob header
 * convention (magic/abi/size/entries/config) so the existing loader patterns
 * can be reused. */
struct qview_blob_header {
    unsigned magic;          /* 0x51425631 'Q1VB' */
    unsigned abi;            /* 1 */
    unsigned blob_size;      /* total mapped size */
    unsigned code_size;      /* header+text+rodata, mapped r-x, page aligned */
    unsigned data_offset;    /* __data_start, page aligned (== code_size) */
    unsigned data_size;
    unsigned entry;          /* qview_publish_hook offset */
    unsigned config_offset;  /* qview_config offset inside data */
    unsigned config_size;    /* sizeof(struct qview_blob_config) == 300 */
    unsigned build_tag;      /* sha256 of blob sources, first 4 bytes LE */
    unsigned reserved[6];    /* must stay zero (checked by loader/build) */
};

struct qview_blob_config {
    unsigned abi;              /* 1 */
    unsigned size;             /* sizeof(struct qview_blob_config) */
    unsigned lib_base;         /* libcapture-fw-slpcam-nx300.so load bias */
    unsigned original_publish; /* lib_base + 0x30148c */
    unsigned qview_return;     /* lib_base + 0x1fda50 */
    unsigned mode;             /* 0=passthrough 1=probe(read-only) 2=lut */
    unsigned layout;           /* bit2 uv_order:VU(1)/UV(0); other bits reserved (0).
                                  P1 layout (fixed, supports 3:2 / 16:9 / 1:1):
                                  y_stride = GWidth;
                                  visible Y base = oy*GWidth + ox (h rows);
                                  UV plane base = GWidth*(GHeight + 4)  (the
                                  4 rows are the original GHeight before
                                  QViewReady subtracted 4);
                                  visible UV base = plane + (oy/2)*GWidth + ox
                                  ((h/2) chroma rows, uv_stride = GWidth). */
    unsigned max_ms;           /* soft per-frame budget; 0 = unlimited */
    unsigned max_span;         /* max byte span from base to end of UV; 0 = 1 MiB */
    unsigned log_max;          /* max log lines; 0 = 200 */
    char log_path[96];         /* empty disables logging */
    char root[164];            /* e.g. "/mnt/mmc/nx300m-mod" */
};
typedef char qview_blob_config_size_check[sizeof(struct qview_blob_config) == 300 ? 1 : -1];

#define QVIEW_BLOB_MAGIC 0x51425631U
#define QVIEW_BLOB_ABI 1U
#define QVIEW_MODE_PASSTHROUGH 0U
#define QVIEW_MODE_PROBE 1U
#define QVIEW_MODE_LUT 2U
#endif
