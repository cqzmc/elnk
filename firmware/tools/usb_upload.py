"""Send a local photo through the frame's USB serial port."""

import argparse
from datetime import date
import json
import os
from pathlib import Path
import sys
import time
import zlib

from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont, ImageOps
import serial


PREFIX = "ELNK/1 "


def wait_reply(port, timeout):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        line = port.readline().decode("utf-8", errors="replace").strip()
        if line.startswith(PREFIX):
            message = line[len(PREFIX):]
            if message.startswith("ERROR "):
                raise RuntimeError(message[len("ERROR "):])
            return message
    raise TimeoutError("no reply from the frame")


def expect(port, expected, timeout):
    received = wait_reply(port, timeout)
    if received != expected:
        raise RuntimeError(f"expected {expected}, received {received}")


def keep_red_accents(canvas, indices):
    red, green, blue = canvas.split()
    excess = ImageChops.subtract(red, ImageChops.lighter(green, blue)).tobytes()
    warmth = ImageChops.subtract(green, blue).tobytes()
    result = bytearray(monochrome(canvas))
    width = canvas.width
    for offset, (ink, red_value, red_excess, warm_excess) in enumerate(
        zip(indices, red.tobytes(), excess, warmth)
    ):
        x, y = offset % width, offset // width
        if ((x + y) % 2 == 0 and ink >= 2 and red_value >= 105 and
                red_excess >= 32 and red_excess * 3 >= red_value and warm_excess * 4 <= red_excess):
            result[offset] = 2
    return result


def monochrome(canvas):
    dithered = canvas.convert("L").convert("1", dither=Image.Dither.FLOYDSTEINBERG)
    return dithered.convert("L").tobytes().translate(bytes([0] + [1] * 255))


def woodcut_indices(canvas):
    gray = ImageOps.autocontrast(canvas.convert("L").filter(ImageFilter.MedianFilter(3)), cutoff=1)
    local_light = gray.filter(ImageFilter.GaussianBlur(2))
    dark_edges = ImageChops.subtract(local_light, gray).tobytes()
    tones = gray.point(lambda value: min(255, round(value * 1.12 + 5))).tobytes()
    width, height = canvas.size
    result = bytearray(len(tones))
    for y in range(height):
        row = y * width
        bend = y * y // (4 * height)
        for x in range(width):
            offset = row + x
            tone = tones[offset]
            if tone < 58 or (tone < 210 and dark_edges[offset] >= 18):
                continue
            primary_width = (219 - tone) // 17
            cross_width = (127 - tone) // 23
            hatch = (x + 2 * y + bend) % 13 < primary_width
            cross_hatch = (2 * x - y) % 19 < cross_width
            result[offset] = int(not (hatch or cross_hatch))
    return result


def photo_indices(canvas, rgb):
    palette = Image.new("P", (1, 1))
    padded = rgb + [rgb[-1]] * (256 - len(rgb))
    palette.putpalette([channel for color in padded for channel in color])
    indices = canvas.quantize(palette=palette, dither=Image.Dither.FLOYDSTEINBERG).tobytes()
    last = len(rgb) - 1
    if len(rgb) == 3:
        return keep_red_accents(canvas, indices)
    return bytes(min(ink, last) for ink in indices)


def packed_photo(photo, width, height, colors, fit, style="photo"):
    if width <= 0 or width % 2 or height <= 0 or not 2 <= len(colors) <= 16:
        raise ValueError("unsupported frame geometry or palette")
    colors = sorted(colors, key=lambda color: color["id"])
    if [color["id"] for color in colors] != list(range(len(colors))):
        raise ValueError("invalid palette IDs")
    rgb = [tuple(bytes.fromhex(color["hex"].lstrip("#"))) for color in colors]
    if any(len(color) != 3 for color in rgb):
        raise ValueError("invalid palette colors")
    if fit == "cover":
        fitted = ImageOps.fit(photo, (width, height), Image.Resampling.LANCZOS)
    else:
        fitted = ImageOps.contain(photo, (width, height), Image.Resampling.LANCZOS)
    canvas = Image.new("RGB", (width, height), rgb[1])
    canvas.paste(fitted, ((width - fitted.width) // 2, (height - fitted.height) // 2), fitted)

    if style == "woodcut":
        indices = woodcut_indices(canvas)
    else:
        sharpened = canvas.filter(ImageFilter.UnsharpMask(radius=0.8, percent=65, threshold=3))
        indices = monochrome(sharpened) if style == "mono" else photo_indices(sharpened, rgb)
    return bytes((a << 4) | b for a, b in zip(indices[::2], indices[1::2]))


def packed_footer(width, height, caption_width, caption, font_path):
    canvas = Image.new("L", (width, height), 255)
    if caption:
        if font_path is None:
            font_path = Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / "msyh.ttc"
        size = 23
        font = ImageFont.truetype(str(font_path), size)
        while size > 12 and font.getlength(caption) > caption_width - 36:
            size -= 1
            font = ImageFont.truetype(str(font_path), size)
        ImageDraw.Draw(canvas).text((18, height // 2 + 2), caption, font=font, fill=0, anchor="lm")
    indices = canvas.tobytes().translate(bytes([0] * 150 + [1] * 106))
    return bytes((a << 4) | b for a, b in zip(indices[::2], indices[1::2]))


def weather_packet(weather):
    if weather is None:
        return b""
    day = date.fromisoformat(weather[0])
    code, low, high = map(int, weather[1:])
    if not 0 <= code <= 99 or not -80 <= low <= high <= 70:
        raise ValueError("invalid weather values")
    return f"WEATHER {day.isoformat()} {code} {low} {high}\n".encode("ascii")


def upload(port, photo, args):
    port.reset_input_buffer()
    port.rts = True
    time.sleep(0.15)
    port.rts = False
    expect(port, "USB", 10)
    port.write(b"ELNKUSB2\n")
    message = wait_reply(port, 3)
    if not message.startswith("READY2 "):
        raise RuntimeError(f"unexpected frame description: {message}")
    _, width, photo_height, height, caption_width, block, palette = message.split(" ", 6)
    width, photo_height, height, caption_width, block = map(int, (width, photo_height, height, caption_width, block))
    if not 0 < block <= 4096 or not 0 < photo_height < height <= 1600 or not 36 < caption_width < width <= 1600:
        raise ValueError("unsupported serial frame format")
    frame = packed_photo(photo, width, photo_height, json.loads(palette), args.fit, args.style)
    frame += packed_footer(width, height - photo_height, caption_width, args.caption, args.font)
    checksum = zlib.crc32(frame)
    print(f"Sending {len(frame)} bytes (CRC32 {checksum:08x}).", flush=True)
    port.write(args.weather + f"FRAME {checksum:08x}\n".encode("ascii"))
    for offset in range(0, len(frame), block):
        expect(port, "NEXT", 4)
        chunk = frame[offset:offset + block]
        if port.write(chunk) != len(chunk):
            raise RuntimeError("incomplete serial write")
    expect(port, "DRAWING", 5)
    print("Frame received. Refreshing the panel.", flush=True)
    expect(port, "SHOWN", 85)
    print("Display refresh completed.", flush=True)
    until = time.monotonic() + 4
    while time.monotonic() < until:
        line = port.readline().decode("utf-8", errors="replace")
        if "Deep sleep, timer" in line:
            print("Device entered deep sleep.", flush=True)
            break


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("photo", type=Path)
    parser.add_argument("--port", default="COM4")
    parser.add_argument("--fit", choices=("contain", "cover"), default="cover")
    parser.add_argument("--style", choices=("photo", "mono", "woodcut"), default="photo")
    parser.add_argument("--caption", default="", help="left footer text, up to 22 characters")
    parser.add_argument("--font", type=Path, help="caption font file, defaults to Microsoft YaHei on Windows")
    parser.add_argument("--weather", nargs=4, metavar=("DATE", "WMO", "LOW", "HIGH"), help="cached forecast")
    args = parser.parse_args()
    try:
        args.caption = args.caption.strip()
        if len(args.caption) > 22 or "\n" in args.caption or "\r" in args.caption:
            raise ValueError("caption must fit on one line, up to 22 characters")
        args.weather = weather_packet(args.weather)
        with Image.open(args.photo) as source:
            photo = ImageOps.exif_transpose(source).convert("RGBA")
        with serial.Serial(port=None, baudrate=115200, timeout=0.25, write_timeout=3) as port:
            port.port = args.port
            port.dtr = port.rts = False
            port.open()
            upload(port, photo, args)
    except (OSError, ValueError, RuntimeError) as failure:
        print(f"Upload failed: {failure}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
