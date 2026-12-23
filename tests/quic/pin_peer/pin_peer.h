#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TdPinPhone TdPinPhone;

int32_t td_pin_phone_start(
    const uint8_t* pin6,
    const uint8_t* window16,
    const uint8_t* phone_id32,
    const uint8_t* desktop_id32,
    uint8_t* out_share_a65,
    TdPinPhone** out_handle);

int32_t td_pin_phone_finish(
    TdPinPhone** handle_ptr,
    const uint8_t* peer_share_b65,
    uint8_t* out_confirm_a32,
    TdPinPhone** out_confirm_handle);

int32_t td_pin_phone_verify(
    TdPinPhone** handle_ptr,
    const uint8_t* peer_confirm_b32);

void td_pin_phone_free(TdPinPhone* handle);

#ifdef __cplusplus
}
#endif
