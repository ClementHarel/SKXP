#!/usr/bin/env python3
"""Write src/crypto/snra_key.h from the SNRA_KEY environment variable (64 hex chars = 32 bytes).

The key is stored as obfuscated bytes XOR a random mask so the raw key never
appears contiguously in the binary. Without SNRA_KEY the committed development
header is left untouched and the build protects nothing (a warning is printed).
"""
import os, secrets, sys

out = sys.argv[1] if len(sys.argv) > 1 else "src/crypto/snra_key.h"
hexkey = os.environ.get("SNRA_KEY", "").strip()
if not hexkey:
    print("::warning::SNRA_KEY secret not set — building with the public development key")
    sys.exit(0)
key = bytes.fromhex(hexkey)
if len(key) != 32:
    sys.exit("SNRA_KEY must be 64 hex characters (32 bytes)")
mask = secrets.token_bytes(32)
obf = bytes(k ^ m for k, m in zip(key, mask))

def arr(b):
    rows = [", ".join(f"0x{x:02x}" for x in b[i:i + 16]) for i in range(0, 32, 16)]
    return ",\n\t".join(rows)

with open(out, "w", newline="\n") as f:
    f.write(f"""/* snra_key.h — GENERATED AT BUILD TIME, do not commit. */
#ifndef SNRA_KEY_H
#define SNRA_KEY_H

#include <stdint.h>

static const volatile uint8_t SNRA_KEY_OBF[32] = {{
\t{arr(obf)} }};
static const volatile uint8_t SNRA_KEY_MASK[32] = {{
\t{arr(mask)} }};

#endif /* SNRA_KEY_H */
""")
print(f"{out} written from SNRA_KEY (release key)")
