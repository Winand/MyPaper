"""Compare static OTA markers in local BH1098 images. This does not test runtime support."""
import binascii
import sys
from pathlib import Path


def inspect(path):
    image = path.read_bytes()
    body = image[32:]
    if (image[:8] != bytes.fromhex("3412785601000300") or not body or len(body) % 34
            or len(body) != int.from_bytes(image[12:16], "little")
            or binascii.crc_hqx(body, 0xffff) != int.from_bytes(image[10:12], "little")):
        raise ValueError(f"{path}: unexpected image format, length or CRC")
    # The two extra bytes per block can interrupt strings and UUIDs.
    data = b"".join(body[i:i+32] for i in range(0, len(body), 34))
    print(f"{path}: {len(image)} bytes, body CRC OK")
    for key in ("ffc0", "ffc1", "ffc2"):
        uuid = bytes.fromhex(f"f000{key}04514000b000000000000000")
        print(f"  {key.upper()} UUID: {uuid in data or uuid[::-1] in data}")
    for marker in (b"AT+UPDATE=%u", b"AT+OTA=1", b"\0OTA\0"):
        print(f"  {marker!r}: {marker in data}")


if __name__ == "__main__":
    for image in (list(map(Path, sys.argv[1:])) or sorted(Path("sdcard").glob("BH1098*.bin"))):
        inspect(image)
