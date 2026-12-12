# Spec 15 — Xc crypto services

Evidence: objdump of the export stubs (0x8002f937–0x8002f9fb) and XcUpdateCrypto (0x8002f84c), the default vector at 0x80036270, and batch_decompile
`ev_9eece4e7…`, `ev_d5297719…`, `ev_f406717f…` (RSA encrypt/decrypt, key-length, PKCS#1 check, modexp, DES parity, key table, block crypt, CBC, crypt service).
The algorithms are the published SHA-1, HMAC, RC4, RSA and DES (FIPS 46-3). **Status: implemented (milestone 5c).**

**HMAC with a long key** (observed on the 4627 kernel with OXOS's conformance title, 2026-12-10): a key longer than the 64-byte block is cut to its
first 64 bytes; the published HMAC would hash it first. RFC 2202's sixth case (80 bytes of 0xAA) gives 070a9899 2c4c1a83 474cb780 fc564608 df3cf503,
and a key of 65 bytes gives what its first 64 give.

## Crypto vector
- The 16 exported Xc functions go through a function table (SHAInit, SHAUpdate, SHAFinal, RC4Key, RC4Crypt, HMAC, PKEncPublic, PKDecPrivate, PKGetKeyLen,
  VerifyPKCS1Signature, ModExp, DESKeyParity, KeyTable, BlockCrypt, BlockCryptCBC, CryptService).
- `XcUpdateCrypto(vector, out)` (0x8002F84C): each non-null entry of `vector` (16 pointers in the exports' order, read without a null test of the table)
  replaces its slot of the live vector (0x80036270, in `.data`: a quick reboot starts every title with the defaults again). Then `out`, when not null,
  receives the constant default table (0x80012818, the kernel's own 16 routines, 64 bytes): always that one, never the live vector, so a caller that
  chains to what it replaced reaches the kernel's own routines. It is not a ROM hash.
- XcCryptService returns 0.
- XcSHAInit / XcSHAUpdate / XcSHAFinal(context, digest): the published SHA-1. Final writes the 20-byte digest and re-initialises the context (as
  XcSHAInit), so the same context goes straight on to a new hash (4627 0x80031490, 5838 0x80032350).

## Public key (BSAFE key blobs)
- **'RSA1' public:** {magic 0x31415352, KeyLength (modulus buffer bytes), BitLength, DataLength (= bits/8 − 1), PublicExponent, modulus[KeyLength]}.
- **'RSA2' private:** the same header, then modulus[KeyLength], prime1, prime2, exponent1, exponent2, coefficient (KeyLength/2 each), private
  exponent[KeyLength].
- Numbers are little-endian. Operations use N = 2 × (bits/64 + (bits % 64 ≠ 0 after /2 ? 2 : 1)) dwords.
- XcPKGetKeyLen returns KeyLength.
- **XcPKEncPublic(key, in, out):** exponent 1 copies; the input must be below the modulus; out = in^e mod n; 1/0. XcPKDecPrivate does the same with the private
  key (the reference uses CRT).
- **XcVerifyPKCS1Signature(sig, pubKey, digest):** the signature's (BitLength + 7) / 8 bytes, zero-extended to KeyLength, through the public-key
  operation (failing → FALSE); then the little-endian block: the digest reversed (20 bytes); optionally one of two SHA-1 DigestInfo prefixes, stored
  reversed (15 bytes with NULL parameters, 30 21 30 09 06 05 2B 0E 03 02 1A 05 00 04 14, or 13 without, 30 1F 30 07 06 05 2B 0E 03 02 1A 04 14;
  4627 0x80036260); a 00; FF bytes up to DataLength − 2; 01 at DataLength − 1 and 00 at DataLength. Without a prefix the 00 follows the digest.
- **XcModExp(A, B, C, D, N):** A = B^C mod D over N dwords.

## DES
- XcDESKeyParity forces odd parity on each byte.
- XcKeyTable(cipher, table, key): cipher 0 = DES (one 128-byte table); any other value = 3DES (tables at +0, +0x80, +0x100 from key bytes 0–7, 8–15,
  16–23). The same cipher test in XcBlockCrypt and XcBlockCryptCBC.
- XcBlockCrypt(cipher, out, in, table, op): DES: op 0 decrypts, any other value encrypts. 3DES: op 1 encrypts (E1 D2 E3), any other value decrypts
  (D3 E2 D1).
- XcBlockCryptCBC(cipher, length, out, in, table, op, feedback): 8-byte blocks while below in + length (a last part shorter than 8 is a whole block:
  8 bytes read and written). op 1 encrypts (XOR with the feedback, then the cipher; the output is the next feedback); any other op decrypts (the cipher
  with op 0, then XOR; the input is the next feedback). The feedback buffer is updated (4627 0x8002F7FF, 0x80033DC0).
