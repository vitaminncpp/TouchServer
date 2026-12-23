#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TdPinDesktop TdPinDesktop;

/* Return codes:
 *  0 = success
 *  1 = invalid input (null pointer, non-digit PIN, malformed share point)
 *  2 = verification failed (confirmation tag mismatch)
 *  3 = internal error / panic
 */

/* Validates PinShareA, runs scrypt + SPAKE2-P256-SHA256-HKDF-HMAC (role B),
 * writes the 65-byte uncompressed PinShareB, and retains the confirmation state
 * until td_pin_desktop_verify or td_pin_desktop_free is called. */
int32_t td_pin_desktop_exchange(
    const uint8_t* pin6,
    const uint8_t* window16,
    const uint8_t* phone_id32,
    const uint8_t* desktop_id32,
    const uint8_t* peer_share_a65,
    uint8_t* out_share_b65,
    TdPinDesktop** out_handle);

/* Single-use verification of PinConfirmA (32 bytes). Always frees and zeroes
 * *handle_ptr. Writes PinConfirmB (32 bytes) ONLY when returning 0. */
int32_t td_pin_desktop_verify(
    TdPinDesktop** handle_ptr,
    const uint8_t* peer_confirm_a32,
    uint8_t* out_confirm_b32);

/* Frees and zeroes an unused handle safely. Accepts null. */
void td_pin_desktop_free(TdPinDesktop* handle);

#ifdef __cplusplus
}
#endif
