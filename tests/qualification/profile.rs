//! Qualification only. Fixed scalars are restricted to the published RFC test.
use hex_literal::hex;
use pakery_core::crypto::CpaceGroup;
use pakery_crypto::{P256Group, Spake2P256};
use pakery_spake2::{PartyA, PartyB};
use zeroize::Zeroizing;

type Phone = PartyA<Spake2P256>;
type Desktop = PartyB<Spake2P256>;
type Scalar = <P256Group as CpaceGroup>::Scalar;

fn scalar(input: &[u8]) -> Scalar {
    // Pakery's big-endian reduction API takes a zero-extended 64-byte input.
    let mut wide = Zeroizing::new([0; 64]);
    wide[64 - input.len()..].copy_from_slice(input);
    P256Group::scalar_from_wide_bytes(&wide[..]).unwrap()
}

#[test]
fn independent_rfc9382_appendix_b() {
    // https://www.rfc-editor.org/rfc/rfc9382#appendix-B, first P-256 vector.
    let w = scalar(&hex!(
        "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f"
    ));
    let x = scalar(&hex!(
        "43dd0fd7215bdcb482879fca3220c6a968e66d70b1356cac18bb26c84a78d729"
    ));
    let y = scalar(&hex!(
        "dcb60106f276b02606d8ef0a328c02e4b629f84f89786af5befb0bc75b6e66be"
    ));
    let (pa, a) = Phone::start_with_scalar(&w, &x, b"server", b"client", b"").unwrap();
    let (pb, b) = Desktop::start_with_scalar(&w, &y, b"server", b"client", b"").unwrap();
    assert_eq!(
        pa,
        hex!(
            "04a56fa807caaa53a4d28dbb9853b9815c61a411118a6fe516a8798434751470f9010153ac33d0d5f2047ffdb1a3e42c9b4e6be662766e1eeb4116988ede5f912c"
        )
    );
    assert_eq!(
        pb,
        hex!(
            "0406557e482bd03097ad0cbaa5df82115460d951e3451962f1eaf4367a420676d09857ccbc522686c83d1852abfa8ed6e4a1155cf8f1543ceca528afb591a1e0b7"
        )
    );
    let a = a.finish(&pb).unwrap();
    let b = b.finish(&pa).unwrap();
    let ca = hex!("58ad4aa88e0b60d5061eb6b5dd93e80d9c4f00d127c65b3b35b1b5281fee38f0");
    let cb = hex!("d3e2e547f1ae04f2dbdbf0fc4b79f8ecff2dff314b5d32fe9fcef2fb26dc459b");
    assert_eq!(a.confirmation_mac, ca);
    b.verify_peer_confirmation(&ca).unwrap();
    assert_eq!(b.confirmation_mac, cb);
    a.verify_peer_confirmation(&cb).unwrap();
}

const WINDOW: [u8; 16] = hex!("000102030405060708090a0b0c0d0e0f");
const PHONE: [u8; 32] = [0xa1; 32];
const DESKTOP: [u8; 32] = [0xb2; 32];

fn mapping(pin: &[u8; 6]) -> Zeroizing<[u8; 40]> {
    assert!(pin.iter().all(u8::is_ascii_digit));
    let mut bytes = Zeroizing::new([0; 40]);
    let params = scrypt::Params::new(14, 8, 1, 40).unwrap();
    scrypt::scrypt(pin, &WINDOW, &params, &mut bytes[..]).unwrap();
    bytes
}

#[test]
fn leading_zero_mapping() {
    // Independent Python hashlib.scrypt fixture, using all six ASCII digits.
    let bytes = mapping(b"001234");
    assert!(
        *bytes
            == hex!(
                "6141100bd34f33b12953fc88e5b3617fc4cbffac6009337f33da841695e49e0a6cbfd6e72654ef51"
            )
    );
    // Independent unsigned big-endian reduction of that fixture modulo the P-256 order.
    let reduced = Zeroizing::new(scalar(&bytes[..]));
    assert!(
        P256Group::scalar_to_bytes(&reduced)
            == hex!("fca33038b1231dc3de49883fb0ea1dc2cfe12ae11f3f3bb1f5bffc82693154d5")
    );
}

#[test]
fn profile_and_confirmation_boundaries() {
    let w = Zeroizing::new(scalar(&mapping(b"001234")[..]));
    let other = Zeroizing::new(scalar(&mapping(b"001235")[..]));
    let aad = [b"tdp-pair/1".as_slice(), &WINDOW].concat();
    let mut wrong_window = aad.clone();
    wrong_window[10] ^= 1;
    let mut rng = rand_core::UnwrapErr(getrandom::SysRng);
    for (desktop_w, first, second, context, matches) in [
        (&w, &PHONE, &DESKTOP, &aad, true),
        (&other, &PHONE, &DESKTOP, &aad, false),
        (&w, &DESKTOP, &PHONE, &aad, false),
        (&w, &PHONE, &DESKTOP, &wrong_window, false),
    ] {
        let (pa, a) = Phone::start(&w, &PHONE, &DESKTOP, &aad, &mut rng).unwrap();
        let (pb, b) = Desktop::start(desktop_w, first, second, context, &mut rng).unwrap();
        for share in [&pa, &pb] {
            assert!(share.len() == 65 && share[0] == 4);
        }
        let a = a.finish(&pb).unwrap();
        let b = b.finish(&pa).unwrap();
        let ca = &a.confirmation_mac;
        assert_eq!(ca.len(), 32);
        if !matches {
            assert!(b.verify_peer_confirmation(ca).is_err());
            continue;
        }
        b.verify_peer_confirmation(ca).unwrap();
        let cb = &b.confirmation_mac;
        assert_eq!(cb.len(), 32);
        a.verify_peer_confirmation(cb).unwrap();
        for (receiver, tag) in [(&a, cb), (&b, ca)] {
            let mut changed = tag.clone();
            changed[31] ^= 1;
            assert!(receiver.verify_peer_confirmation(&changed).is_err());
            assert!(receiver.verify_peer_confirmation(&tag[..31]).is_err());
        }
    }
}
