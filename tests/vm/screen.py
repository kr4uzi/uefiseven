"""What is on a screenshot. Reading text needs ImageMagick and Tesseract."""
import shutil
import subprocess


def screen_size(ppm):
    with ppm.open("rb") as stream:
        stream.readline()
        return tuple(map(int, stream.readline().split()))


def read_screen(ppm, compact=False, crop="512x360+0+0"):
    # English WinPE opens cmd, Notepad and Find at the top left. Only
    # enlarge the small system font for OCR. Keep the full guest screenshot.
    gray = subprocess.check_output([shutil.which("magick") or "convert", ppm, "-colorspace", "gray",
                                    *(["-crop", crop] if crop else []), "-resize", "300%", "+repage", "pgm:-"],
                                   timeout=10)
    # At 640x480 the two title bars are close enough that sparse text
    # detection skips the inactive Notepad title behind the Find dialog.
    text = subprocess.check_output(["tesseract", "stdin", "stdout", "-l", "eng", "--psm", "6" if compact else "11"],
                                   input=gray, timeout=10).decode()
    return " ".join(text.lower().split())
