"""Shared Yaz0 decoder for shader archives and compressed NROs."""

import ctypes
import functools
import os


@functools.cache
def yaz0_native():
    """Use the decoder built into the APK, or fall back on desktop and older packers."""
    try:
        decode = ctypes.CDLL('libnxpack.so').dm_yaz0
    except (OSError, AttributeError):
        return None
    decode.restype = ctypes.c_int
    decode.argtypes = (ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t)
    return decode


def decompress(s, label='Yaz0'):
    """Yaz0 decompression (Super Mario 3D World + Bowser's Fury: almost all of RomFS is .szs = SARC wrapped in Yaz0). Android can use the native decoder. The Python decoder gives the same output and reports malformed input.
    Group header bits: 1 = one literal byte; 0 = back-reference, 2 bytes {length high nibble, 12-bit distance} (distance + 1); length 0 reads one more byte + 0x12, else + 2. Overlapping copies are expanded by their period"""
    n = int.from_bytes(s[4:8], 'big')
    # The longest copy is 273 bytes from three encoded bytes. Bound allocation before using C.
    if n and n <= 91 * (len(s) - 16) and os.environ.get('DM_YAZ0_NATIVE') != '0' and (decode := yaz0_native()):
        out = bytearray(n)
        view = ctypes.c_char.from_buffer(out)
        if not decode(s if isinstance(s, bytes) else bytes(s), len(s), ctypes.byref(view), n):
            return bytes(out)
    out = bytearray(); si = 16
    try:
        while len(out) < n:
            h = s[si]; si += 1
            for _ in range(8):
                if h & 0x80:
                    out.append(s[si]); si += 1
                else:
                    b1, b2 = s[si], s[si + 1]; si += 2
                    dist, ln = ((b1 & 15) << 8 | b2) + 1, b1 >> 4
                    if ln: ln += 2
                    else: ln = s[si] + 0x12; si += 1
                    st = len(out) - dist
                    if st < 0: raise ValueError(f'{label}: a back-reference at {si:#x} reaches {-st:#x} bytes before the start')
                    out += out[st:st + ln] if dist >= ln else (out[st:] * (ln // dist + 1))[:ln]
                if len(out) >= n: break
                h <<= 1
    except IndexError: raise ValueError(f'{label}: the Yaz0 stream ends at {len(s):#x} with {len(out):#x} of its {n:#x} bytes decoded') from None
    return bytes(out[:n])
