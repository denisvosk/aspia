#!/usr/bin/env python3
"""Create the bounded static download payload for the configured Aspia update server."""
import argparse
import secrets
from pathlib import Path
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('destination', type=Path, help='New path ending in network-test.bin')
args = parser.parse_args()
if args.destination.name != 'network-test.bin':
    parser.error('the endpoint filename must be network-test.bin')
# Exclusive creation prevents replacing a site asset accidentally.
with args.destination.open('xb') as stream:
    for _ in range(32):
        stream.write(secrets.token_bytes(1024 * 1024))
print(f'Created {args.destination}: 32 MB. Publish next to the configured update endpoint.')
