/* Author: Ioannis Brant-Ioannidis */

/* Compiled as C: the C API header must be plain C11. */

#include "fbmq/fbmq_c.h"

int fbmq_capi_smoke(void) {
  fbmq_source src;
  fbmq_read_request req;
  fbmq_filter* f = fbmq_filter_text(0, "x", 1, 0);
  fbmq_source_init(&src);
  fbmq_read_request_init(&req);
  if (f == NULL) return 1;
  fbmq_filter_destroy(f);
  return fbmq_version()[0] == '4' ? 0 : 2;
}
