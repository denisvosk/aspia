"""Encode update metadata for retained Aspia 2.7.x readers and fixed readers."""
import argparse
from pathlib import Path
import re
from urllib.parse import urlsplit
from xml.etree import ElementTree as ET


def encode_update_metadata(version, description, url):
    if not re.fullmatch(r'\d+\.\d+\.\d+(?:\.\d+)?', version):
        raise ValueError('Expected a three- or four-component numeric release version')
    parsed = urlsplit(url)
    if parsed.scheme != 'https' and not (parsed.scheme == 'http' and parsed.hostname == '127.0.0.1'):
        raise ValueError('HTTPS required outside the isolated loopback test')
    root = ET.Element('update')
    for name, value in [('version', version), ('description', description), ('url', url)]:
        ET.SubElement(root, name).text = value
    # The retained 2.7.2 reader passes raw response bytes directly to RapidXML.
    # Keep the transport terminator until old readers have upgraded.
    return ET.tostring(root, encoding='utf-8', xml_declaration=True) + b'\n\0'


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--version', required=True)
    p.add_argument('--description', required=True)
    p.add_argument('--url', required=True)
    p.add_argument('--output', required=True, type=Path)
    args = p.parse_args()
    args.output.write_bytes(encode_update_metadata(args.version, args.description, args.url))
