"""Pack a RomFS that was extracted to loose files into the romfs.bin + index.json pair runtime/romfs.c reads.

tools/extract.py writes that pair from the NCA itself. A game dumped by another tool arrives as a folder of loose
files instead; this concatenates them (each aligned to 16 bytes) into romfs.bin and writes the index.json that
tools/romfs_index.py expects ({status, romfs_size, romfs_sha256, files: [{path, offset, size}]}). The image is not a
real RomFS (no IVFC levels or directory tables): the runtime only reads the files through the index.

    .venv\\Scripts\\python tools\\pack_romfs.py --src files\\romfs --out build\\extracted\\rfa120\\romfs

Standard library only. The output stays under build/ (game content).
"""
import argparse
import hashlib
import json
import sys
from pathlib import Path

ALIGN = 16


def pack(src, out):
    files = sorted((p for p in src.rglob('*') if p.is_file()), key=lambda p: p.relative_to(src).as_posix().encode())
    if not files:
        sys.exit(f'pack_romfs: no files under {src}')
    out.mkdir(parents=True, exist_ok=True)
    digest, entries, offset = hashlib.sha256(), [], 0
    with open(out / 'romfs.bin', 'wb') as image:
        for path in files:
            pad = -offset % ALIGN
            image.write(b'\0' * pad)
            digest.update(b'\0' * pad)
            offset += pad
            data = path.read_bytes()
            image.write(data)
            digest.update(data)
            entries.append({'path': path.relative_to(src).as_posix(), 'offset': offset, 'size': len(data)})
            offset += len(data)
    manifest = {'status': 'pass', 'source': str(src.resolve()), 'romfs_size': offset,
                'romfs_sha256': digest.hexdigest(), 'files': entries}
    (out / 'index.json').write_text(json.dumps(manifest, indent=1), encoding='utf-8')
    return manifest


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--src', type=Path, required=True, help='folder of loose RomFS files')
    ap.add_argument('--out', type=Path, required=True, help='folder for romfs.bin and index.json')
    args = ap.parse_args()
    m = pack(args.src, args.out)
    print(f'{len(m["files"]):,} files, {m["romfs_size"]:,} bytes, sha256 {m["romfs_sha256"][:16]}...')


if __name__ == '__main__':
    main()
