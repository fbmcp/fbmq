// Author: Ioannis Brant-Ioannidis

/* C types of the C API (fbmq_c.h). Plain C. */

#ifndef FBMQ_INCLUDE_FBMQ_TYPES_C_H_
#define FBMQ_INCLUDE_FBMQ_TYPES_C_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Same values as fbmq::StatusCode. */
typedef enum fbmq_status {
  FBMQ_OK = 0,
  FBMQ_INVALID_ARGUMENT,
  FBMQ_NOT_FOUND,
  FBMQ_OUT_OF_MEMORY,
  FBMQ_IO,
  FBMQ_TRUNCATED,
  FBMQ_CORRUPT,
  FBMQ_CHECKSUM_MISMATCH,
  FBMQ_UNSUPPORTED,
  FBMQ_LIMIT_EXCEEDED,
  FBMQ_CANCELLED,
  FBMQ_ABORTED,
  FBMQ_DECODER_FAILED,
  FBMQ_LICENSE_MISSING,
  FBMQ_LICENSE_INVALID,
  FBMQ_LICENSE_EXPIRED,
  FBMQ_SOURCE_ERROR
} fbmq_status;

/* Same values as fbmq::LicenseState. */
typedef enum fbmq_license_state {
  FBMQ_LICENSE_STATE_VALID = 0,
  FBMQ_LICENSE_STATE_EXPIRING_SOON = 1,
  FBMQ_LICENSE_STATE_GRACE_PERIOD = 2,
  FBMQ_LICENSE_STATE_MISSING = 3,
  FBMQ_LICENSE_STATE_INVALID_FORMAT = 4,
  FBMQ_LICENSE_STATE_UNKNOWN_KEY = 5,
  FBMQ_LICENSE_STATE_INVALID_SIGNATURE = 6,
  FBMQ_LICENSE_STATE_WRONG_PRODUCT = 7,
  FBMQ_LICENSE_STATE_UNSUPPORTED_VERSION = 8,
  FBMQ_LICENSE_STATE_REVOKED = 9,
  FBMQ_LICENSE_STATE_CLOCK_SKEW = 10,
  FBMQ_LICENSE_STATE_NOT_YET_VALID = 11,
  FBMQ_LICENSE_STATE_EXPIRED = 12
} fbmq_license_state;

/* Text that is not NUL-terminated: use data and size. */
typedef struct fbmq_str {
  const char* data;
  size_t size;
} fbmq_str;

#ifdef __cplusplus
}
#endif

#endif /* FBMQ_INCLUDE_FBMQ_TYPES_C_H_ */
