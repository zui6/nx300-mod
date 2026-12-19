/* NX300 1.45 shutter-limit RAM blob (freestanding ARM, mapped by the loader).
 *
 * Entry is reached through libiq-fw-slpcam.so's PLT GOT slot for
 * _ZN9CAeInfoIF16calcTvMaxCaptureEv (libiq + 0x3c08cc). Only the caller's
 * CAeInfoIF + 0xc8 field (read) and this blob's RW config page are touched.
 * No libc, no heap, no TLS, no file I/O; the loader writes the selection and
 * reads the counters back through /proc/<pid>/mem while the process is stopped.
 */
#include "shutter_blob.h"

__attribute__((section(".config"), visibility("hidden")))
struct nx_shutter_config shutter_config;

__attribute__((visibility("hidden"), noinline))
int shutter_calc_tv_max_hook(void *self) {
    return nx_shutter_hook_body(&shutter_config, self);
}
