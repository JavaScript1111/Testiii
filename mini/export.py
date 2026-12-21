# SPDX-License-Identifier: GPL-2.0-only
"""Export or verify the exact newc archive linked into the EFI stub.

Do not walk a builder's /bin, recursively follow symlinks, or mknod. The
only device is recorded in the index, and links to BusyBox are materialized
so both Rock Ridge and Joliet readers can open them without resolving /init
against the *host* filesystem. Only the embedded archive is used to boot.
"""
import argparse
from hashlib import sha256
from pathlib import Path
import stat


def entries(archive):
    data = archive.read_bytes()
    pos = 0
    seen = set()
    while data[pos:pos + 6] == b'070701':
        fields = [int(data[i:i + 8], 16) for i in range(pos + 6, pos + 110, 8)]
        mode, uid, gid, links, _, size, _, _, major, minor, length = fields[1:12]
        pos += 110
        name = data[pos:pos + length - 1].decode()
        if length < 2 or data[pos + length - 1] != 0:
            raise ValueError('Invalid initramfs entry')
        pos = (pos + length + 3) & ~3
        if name == 'TRAILER!!!':
            return
        path = Path(name)
        if path.is_absolute() or '..' in path.parts or name in seen or not path.parts:
            raise ValueError(f'Invalid or duplicate path {name}')
        seen.add(name)
        if pos + size > len(data) or (stat.S_ISREG(mode) and links != 1):
            raise ValueError(f'Truncated or hard-linked input {name}')
        yield path, mode, uid, gid, major, minor, data[pos:pos + size]
        pos = (pos + size + 3) & ~3
    raise ValueError('Expected an uncompressed newc initramfs')


def export(archive, disc, check):
    root = disc / 'System'
    if not check:
        root.mkdir()
    index = ['Type\tMode\tUID\tGID\tPath\tSHA-256 / link / device']
    regular = set()
    expected = set()
    for path, mode, uid, gid, major, minor, payload in entries(archive):
        dest = root / path
        kind = stat.filemode(mode)[0]
        info = '-'
        if stat.S_ISCHR(mode):
            info = f'{major}:{minor}'
        elif stat.S_ISDIR(mode):
            if not check:
                dest.mkdir()
            if not dest.is_dir():
                raise ValueError(f'Missing directory {path}')
        elif stat.S_ISREG(mode):
            regular.add(path)
            info = sha256(payload).hexdigest()
            if not check:
                dest.write_bytes(payload)
            if dest.read_bytes() != payload:
                raise ValueError(f'Contents differ: {path}')
        elif stat.S_ISLNK(mode):
            info = payload.rstrip(b'\0').decode()
            target = path.parent / info if not info.startswith('/') else Path(info[1:])
            if target not in regular:
                raise ValueError(f'Unexpected link: {path} -> {info}')
            if not check:
                dest.hardlink_to(root / target)
            if dest.read_bytes() != (root / target).read_bytes():
                raise ValueError(f'Wrong alias: {path}')
        else:
            raise ValueError(f'Unexpected file type: {path}')
        if not stat.S_ISCHR(mode):
            expected.add(dest)
        index.append(f'{kind}\t{mode & 0o7777:04o}\t{uid}\t{gid}\t/{path}\t{info}')
    content = '\n'.join(index) + '\n'
    manifest = disc / 'System.tsv'
    if not check:
        manifest.write_text(content, encoding='utf-8')
    if manifest.read_text(encoding='utf-8') != content or set(root.rglob('*')) != expected:
        raise ValueError('System directory or index differs from the initramfs')
    print(f'System: {len(regular)} files, {len(index) - 1} entries checked')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    parser.add_argument('disc', type=Path)
    parser.add_argument('--check', action='store_true')
    export(**vars(parser.parse_args()))
