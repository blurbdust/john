#!/usr/bin/env python3

# sccm2john extracts a hash for the "sccm" format from a ConfigMgr (SCCM, MECM)
# task sequence media variables file, such as variables.dat on boot media or
# the .var file a PXE distribution point serves.  The hash is the one PXEThief
# prints: the cipher name and the first 40 bytes of the file.
#
# Only media protected by a password can be cracked.  Without one, the file is
# encrypted under a fixed key and needs no cracking.
#
# This software is Copyright (c) 2026 blurbdust, and it is hereby released to
# the general public under the following terms:
# Redistribution and use in source and binary forms, with or without
# modification, are permitted.

import os
import struct
import sys

# The ALG_ID at offset 16, and the cipher name PXEThief writes for it
CIPHERS = {
    0x660e: "aes128$",
    0x6610: "aes256$",
    0x6603: "3des..$",
}


def process_file(filename):
    with open(filename, "rb") as f:
        data = f.read(40)

    if len(data) < 40:
        sys.stderr.write("%s: too short for a media variables file\n" % filename)
        return

    header_len, = struct.unpack("<I", data[4:8])
    alg_id, = struct.unpack("<I", data[16:20])

    if header_len != 0x14:
        sys.stderr.write("%s: not a media variables file\n" % filename)
        return

    if alg_id not in CIPHERS:
        sys.stderr.write("%s: unsupported ALG_ID 0x%04x\n" % (filename, alg_id))
        return

    sys.stdout.write("%s:$sccm$%s%s\n" % (os.path.basename(filename), CIPHERS[alg_id], data.hex()))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.stderr.write("Usage: %s <media variables file> [...]\n" % sys.argv[0])
        sys.exit(1)

    for name in sys.argv[1:]:
        process_file(name)
