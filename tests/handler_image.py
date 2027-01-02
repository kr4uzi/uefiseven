"""Fixed places in the INT 10h handler image, for more than one test.

Int10hHandler.asm and UefiSeven.h have the same numbers: the display record,
the far pointer to the record in use and the entry. The 16 bytes of an intact
record add up to RECORD_SUM.
"""
IMAGE_RECORD = 0x200
RECORD_POINTER = 0x210
ENTRY = 0x214
RECORD_SUM = 0x5a
# Flags at offset 12 of the record.
RECORD_MODE = 0x01
RECORD_VGA = 0x04
