//! TouchDroid v1 PIN enrollment provider (RFC 9382 SPAKE2-P256-SHA256-HKDF-HMAC).
//! Production crate: no deterministic test scalars and no PIN logging.

use pakery_core::crypto::CpaceGroup;
use pakery_crypto::{P256Group, Spake2P256};
use pakery_spake2::{PartyB, Spake2Output};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr;
use zeroize::Zeroizing;

type Desktop = PartyB<Spake2P256>;
type Scalar = <P256Group as CpaceGroup>::Scalar;

const OK: i32 = 0;
const ERR_INVALID: i32 = 1;
const ERR_VERIFY: i32 = 2;
const ERR_INTERNAL: i32 = 3;

const AD_PREFIX: &[u8] = b"tdp-pair/1";

fn derive_password_scalar(pin: &[u8; 6], window: &[u8; 16]) -> Option<Zeroizing<Scalar>> {
    if !pin.iter().all(u8::is_ascii_digit) {
        return None;
    }
    let mut derived = Zeroizing::new([0u8; 40]);
    let params = scrypt::Params::new(14, 8, 1, 40).ok()?;
    scrypt::scrypt(pin, window, &params, &mut derived[..]).ok()?;
    let mut wide = Zeroizing::new([0u8; 64]);
    wide[64 - derived.len()..].copy_from_slice(&derived[..]);
    let scalar = P256Group::scalar_from_wide_bytes(&wide[..]).ok()?;
    Some(Zeroizing::new(scalar))
}

fn associated_data(window: &[u8; 16]) -> [u8; 26] {
    let mut ad = [0u8; 26];
    ad[..10].copy_from_slice(AD_PREFIX);
    ad[10..].copy_from_slice(window);
    ad
}

pub struct TdPinDesktop {
    finished: Spake2Output,
}

/// Validates PinShareA, runs scrypt + SPAKE2-P256 role B, writes 65-byte PinShareB,
/// and stores the single-use confirmation state in `*out_handle`.
///
/// # Safety
/// All pointers must be valid for the documented fixed byte lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn td_pin_desktop_exchange(
    pin6: *const u8,
    window16: *const u8,
    phone_id32: *const u8,
    desktop_id32: *const u8,
    peer_share_a65: *const u8,
    out_share_b65: *mut u8,
    out_handle: *mut *mut TdPinDesktop,
) -> i32 {
    if pin6.is_null()
        || window16.is_null()
        || phone_id32.is_null()
        || desktop_id32.is_null()
        || peer_share_a65.is_null()
        || out_share_b65.is_null()
        || out_handle.is_null()
    {
        return ERR_INVALID;
    }
    unsafe {
        *out_handle = ptr::null_mut();
    }
    let result = catch_unwind(AssertUnwindSafe(|| unsafe {
        let pin: &[u8; 6] = &*pin6.cast::<[u8; 6]>();
        let window: &[u8; 16] = &*window16.cast::<[u8; 16]>();
        let phone_id: &[u8; 32] = &*phone_id32.cast::<[u8; 32]>();
        let desktop_id: &[u8; 32] = &*desktop_id32.cast::<[u8; 32]>();
        let share_a: &[u8; 65] = &*peer_share_a65.cast::<[u8; 65]>();
        if share_a[0] != 0x04 {
            return ERR_INVALID;
        }
        let Some(w) = derive_password_scalar(pin, window) else {
            return ERR_INVALID;
        };
        let ad = associated_data(window);
        let mut rng = rand_core::UnwrapErr(getrandom::SysRng);
        let Ok((share_b, state)) = Desktop::start(&w, phone_id, desktop_id, &ad, &mut rng) else {
            return ERR_INTERNAL;
        };
        if share_b.len() != 65 || share_b[0] != 0x04 {
            return ERR_INTERNAL;
        }
        let Ok(finished) = state.finish(share_a) else {
            return ERR_INVALID;
        };
        ptr::copy_nonoverlapping(share_b.as_ptr(), out_share_b65, 65);
        *out_handle = Box::into_raw(Box::new(TdPinDesktop { finished }));
        OK
    }));
    result.unwrap_or(ERR_INTERNAL)
}

/// Verifies PinConfirmA (32 bytes) and always destroys `*handle_ptr`.
/// Writes PinConfirmB (32 bytes) only when returning 0.
///
/// # Safety
/// All non-null pointers must be valid for the documented lengths.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn td_pin_desktop_verify(
    handle_ptr: *mut *mut TdPinDesktop,
    peer_confirm_a32: *const u8,
    out_confirm_b32: *mut u8,
) -> i32 {
    if handle_ptr.is_null() {
        return ERR_INVALID;
    }
    let handle = unsafe { ptr::replace(handle_ptr, ptr::null_mut()) };
    if handle.is_null() || peer_confirm_a32.is_null() || out_confirm_b32.is_null() {
        if !handle.is_null() {
            unsafe {
                drop(Box::from_raw(handle));
            }
        }
        return ERR_INVALID;
    }
    let result = catch_unwind(AssertUnwindSafe(|| unsafe {
        let state = Box::from_raw(handle);
        let confirm_a: &[u8; 32] = &*peer_confirm_a32.cast::<[u8; 32]>();
        if state.finished.verify_peer_confirmation(confirm_a).is_err() {
            return ERR_VERIFY;
        }
        if state.finished.confirmation_mac.len() != 32 {
            return ERR_INTERNAL;
        }
        ptr::copy_nonoverlapping(state.finished.confirmation_mac.as_ptr(), out_confirm_b32, 32);
        OK
    }));
    result.unwrap_or(ERR_INTERNAL)
}

/// Frees an unused desktop PIN handle safely.
///
/// # Safety
/// `handle` must be null or returned by `td_pin_desktop_exchange`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn td_pin_desktop_free(handle: *mut TdPinDesktop) {
    if !handle.is_null() {
        let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
            drop(Box::from_raw(handle));
        }));
    }
}

#[cfg(test)]
mod test_peer {
    use super::*;
    use pakery_spake2::{PartyA, PartyAState};

    type Phone = PartyA<Spake2P256>;

    pub enum TdPinPhone {
        Started(PartyAState<Spake2P256>),
        Finished(Spake2Output),
    }

    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn td_pin_phone_start(
        pin6: *const u8,
        window16: *const u8,
        phone_id32: *const u8,
        desktop_id32: *const u8,
        out_share_a65: *mut u8,
        out_handle: *mut *mut TdPinPhone,
    ) -> i32 {
        if pin6.is_null()
            || window16.is_null()
            || phone_id32.is_null()
            || desktop_id32.is_null()
            || out_share_a65.is_null()
            || out_handle.is_null()
        {
            return ERR_INVALID;
        }
        unsafe {
            *out_handle = ptr::null_mut();
        }
        catch_unwind(AssertUnwindSafe(|| unsafe {
            let pin: &[u8; 6] = &*pin6.cast::<[u8; 6]>();
            let window: &[u8; 16] = &*window16.cast::<[u8; 16]>();
            let phone_id: &[u8; 32] = &*phone_id32.cast::<[u8; 32]>();
            let desktop_id: &[u8; 32] = &*desktop_id32.cast::<[u8; 32]>();
            let Some(w) = derive_password_scalar(pin, window) else {
                return ERR_INVALID;
            };
            let ad = associated_data(window);
            let mut rng = rand_core::UnwrapErr(getrandom::SysRng);
            let Ok((share_a, state)) = Phone::start(&w, phone_id, desktop_id, &ad, &mut rng) else {
                return ERR_INTERNAL;
            };
            ptr::copy_nonoverlapping(share_a.as_ptr(), out_share_a65, 65);
            *out_handle = Box::into_raw(Box::new(TdPinPhone::Started(state)));
            OK
        }))
        .unwrap_or(ERR_INTERNAL)
    }

    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn td_pin_phone_finish(
        handle_ptr: *mut *mut TdPinPhone,
        peer_share_b65: *const u8,
        out_confirm_a32: *mut u8,
        out_confirm_handle: *mut *mut TdPinPhone,
    ) -> i32 {
        if handle_ptr.is_null() || peer_share_b65.is_null() || out_confirm_a32.is_null() || out_confirm_handle.is_null() {
            return ERR_INVALID;
        }
        let handle = unsafe { ptr::replace(handle_ptr, ptr::null_mut()) };
        unsafe {
            *out_confirm_handle = ptr::null_mut();
        }
        if handle.is_null() {
            return ERR_INVALID;
        }
        catch_unwind(AssertUnwindSafe(|| unsafe {
            let TdPinPhone::Started(state) = *Box::from_raw(handle) else {
                return ERR_INVALID;
            };
            let share_b: &[u8; 65] = &*peer_share_b65.cast::<[u8; 65]>();
            if share_b[0] != 0x04 {
                return ERR_INVALID;
            }
            let Ok(finished) = state.finish(share_b) else {
                return ERR_INVALID;
            };
            ptr::copy_nonoverlapping(finished.confirmation_mac.as_ptr(), out_confirm_a32, 32);
            *out_confirm_handle = Box::into_raw(Box::new(TdPinPhone::Finished(finished)));
            OK
        }))
        .unwrap_or(ERR_INTERNAL)
    }

    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn td_pin_phone_verify(
        handle_ptr: *mut *mut TdPinPhone,
        peer_confirm_b32: *const u8,
    ) -> i32 {
        if handle_ptr.is_null() {
            return ERR_INVALID;
        }
        let handle = unsafe { ptr::replace(handle_ptr, ptr::null_mut()) };
        if handle.is_null() || peer_confirm_b32.is_null() {
            if !handle.is_null() {
                unsafe {
                    drop(Box::from_raw(handle));
                }
            }
            return ERR_INVALID;
        }
        catch_unwind(AssertUnwindSafe(|| unsafe {
            let TdPinPhone::Finished(finished) = *Box::from_raw(handle) else {
                return ERR_INVALID;
            };
            let confirm_b: &[u8; 32] = &*peer_confirm_b32.cast::<[u8; 32]>();
            if finished.verify_peer_confirmation(confirm_b).is_ok() { OK } else { ERR_VERIFY }
        }))
        .unwrap_or(ERR_INTERNAL)
    }

    #[unsafe(no_mangle)]
    pub unsafe extern "C" fn td_pin_phone_free(handle: *mut TdPinPhone) {
        if !handle.is_null() {
            let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
                drop(Box::from_raw(handle));
            }));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use super::test_peer::*;

    #[test]
    fn c_abi_round_trip_and_leading_zeros() {
        let pin = *b"004207";
        let window = [0x11u8; 16];
        let phone = [0xa1u8; 32];
        let desktop = [0xb2u8; 32];
        let mut share_a = [0u8; 65];
        let mut share_b = [0u8; 65];
        let mut confirm_a = [0u8; 32];
        let mut confirm_b = [0u8; 32];
        let mut p_handle = ptr::null_mut();
        let mut p_confirm = ptr::null_mut();
        let mut d_handle = ptr::null_mut();
        unsafe {
            assert_eq!(td_pin_phone_start(pin.as_ptr(), window.as_ptr(), phone.as_ptr(), desktop.as_ptr(), share_a.as_mut_ptr(), &mut p_handle), OK);
            assert_eq!(share_a[0], 0x04);
            assert_eq!(td_pin_desktop_exchange(pin.as_ptr(), window.as_ptr(), phone.as_ptr(), desktop.as_ptr(), share_a.as_ptr(), share_b.as_mut_ptr(), &mut d_handle), OK);
            assert_eq!(share_b[0], 0x04);
            assert_eq!(td_pin_phone_finish(&mut p_handle, share_b.as_ptr(), confirm_a.as_mut_ptr(), &mut p_confirm), OK);
            assert!(p_handle.is_null());
            assert_eq!(td_pin_desktop_verify(&mut d_handle, confirm_a.as_ptr(), confirm_b.as_mut_ptr()), OK);
            assert!(d_handle.is_null());
            assert_eq!(td_pin_phone_verify(&mut p_confirm, confirm_b.as_ptr()), OK);
            assert!(p_confirm.is_null());
        }
    }

    #[test]
    fn c_abi_rejects_wrong_pin_and_malformed_share() {
        let pin = *b"004207";
        let wrong = *b"004208";
        let window = [0x22u8; 16];
        let phone = [0xa1u8; 32];
        let desktop = [0xb2u8; 32];
        let mut share_a = [0u8; 65];
        let mut share_b = [0u8; 65];
        let mut confirm_a = [0u8; 32];
        let mut confirm_b = [0xeeu8; 32];
        let mut p_handle = ptr::null_mut();
        let mut p_confirm = ptr::null_mut();
        let mut d_handle = ptr::null_mut();
        unsafe {
            // Compressed/invalid share prefix must be rejected.
            let mut bad_share = [0u8; 65];
            bad_share[0] = 0x02;
            assert_eq!(td_pin_desktop_exchange(pin.as_ptr(), window.as_ptr(), phone.as_ptr(), desktop.as_ptr(), bad_share.as_ptr(), share_b.as_mut_ptr(), &mut d_handle), ERR_INVALID);
            assert!(d_handle.is_null());
            // Non-digit PIN must be rejected.
            assert_eq!(td_pin_desktop_exchange(b"12a456".as_ptr(), window.as_ptr(), phone.as_ptr(), desktop.as_ptr(), bad_share.as_ptr(), share_b.as_mut_ptr(), &mut d_handle), ERR_INVALID);
            // Wrong PIN must fail verification without overwriting confirm_b.
            assert_eq!(td_pin_phone_start(pin.as_ptr(), window.as_ptr(), phone.as_ptr(), desktop.as_ptr(), share_a.as_mut_ptr(), &mut p_handle), OK);
            assert_eq!(td_pin_desktop_exchange(wrong.as_ptr(), window.as_ptr(), phone.as_ptr(), desktop.as_ptr(), share_a.as_ptr(), share_b.as_mut_ptr(), &mut d_handle), OK);
            assert_eq!(td_pin_phone_finish(&mut p_handle, share_b.as_ptr(), confirm_a.as_mut_ptr(), &mut p_confirm), OK);
            assert_eq!(td_pin_desktop_verify(&mut d_handle, confirm_a.as_ptr(), confirm_b.as_mut_ptr()), ERR_VERIFY);
            assert!(d_handle.is_null());
            assert_eq!(confirm_b, [0xeeu8; 32]);
            td_pin_phone_free(p_confirm);
        }
    }
}
