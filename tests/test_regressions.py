#!/usr/bin/env python3
"""Portable runtime regressions using an actual 7-Zip shared library.

usage: test_regressions.py <archiver-cli> <engine> [7z-command]
All archives and links are generated inside a temporary test directory.
"""

import io
import os
from pathlib import Path
import secrets
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
import zipfile

from test_extract import write_encrypted_zip

CLI = Path(sys.argv[1]).resolve()
ENGINE = Path(sys.argv[2]).resolve()
SEVEN = Path(sys.argv[3]).resolve() if len(sys.argv) > 3 else None
del sys.argv[1:]


class ExtractionRegressions(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="regression-", dir=CLI.parent)
        self.base = Path(self.temp.name).resolve()
        assert self.base.is_relative_to(CLI.parent)
        self.addCleanup(self.temp.cleanup)

    def run_cli(self, command, archive, dest=None, password=None):
        args = [str(CLI), command, str(archive)]
        if dest is not None:
            args.append(str(dest))
        result = subprocess.run(
            [*args, "--engine", str(ENGINE)],
            input=b"" if password is None else (password + "\n").encode("utf-8"),
            capture_output=True, timeout=30,
        )
        if password:
            self.assertNotIn(password.encode("utf-8"), result.stdout + result.stderr)
        return result

    def expect_code(self, result, code):
        self.assertEqual(result.returncode, code, (result.stdout, result.stderr))

    def zip(self, name="plain.zip", members=None):
        path = self.base / name
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            for member, data in (members or {"sub/hello.txt": b"hello\n"}).items():
                archive.writestr(member, data)
        return path

    @unittest.skipUnless(SEVEN, '7z required')
    def test_renamed_first_numeric_volume(self):
        payload = os.urandom(8192)
        (self.base / 'payload').write_bytes(payload)
        for ext in ('zip', '7z'):
            subprocess.run([SEVEN, 'a', '-mx=0', '-v3k', 'data.' + ext, 'payload'],
                           cwd=self.base, check=True, capture_output=True)
            pieces = [(self.base / f'data.{ext}.{k:03}').read_bytes() for k in (1, 2, 3)]
            for i, (first, prefix) in enumerate([
                    ('例子.' + ext + '.MP4', '例子.' + ext + '.'),
                    ('x.mp4', 'x.'), ('001.mp4', ''), ('book.001.pdf', 'book.'),
                    ('abc.mp4', 'abc.' + ext + '.'), ('q.001.unknown', 'q.')]):
                with self.subTest(ext=ext, first=first):
                    folder = self.base / f'{ext}-{i}'
                    folder.mkdir()
                    paths = [folder / name for name in (first, prefix + '002', prefix + '003')]
                    for path, part in zip(paths, pieces):
                        path.write_bytes(part)
                    (folder / 'unrelated.002').write_bytes(b'not a volume')
                    self.expect_code(self.run_cli('extract', paths[0], folder / 'out'), 0)
                    self.assertEqual((folder / 'out/payload').read_bytes(), payload)
                    self.expect_code(self.run_cli('test', paths[-1]), 0)
                    self.assertEqual([p.read_bytes() for p in paths], pieces)
                    paths[1].unlink()
                    result = self.run_cli('list', paths[0])
                    self.expect_code(result, 10)
                    self.assertIn(b'002', result.stdout + result.stderr)

    def test_renamed_archive_wins_over_numeric_filename(self):
        data = self.zip().read_bytes()
        for i, name in enumerate(('notes.pdf', 'notes.PDF', 'notes.2024.pdf',
                                  'notes.002', 'notes.001.mp4', 'notes.自定义')):
            path = self.base / name
            path.write_bytes(data)
            (self.base / 'notes.0001.pdf').write_bytes(b'wrong')
            (self.base / 'notes.001').write_bytes(b'wrong')
            self.expect_code(self.run_cli('extract', path, self.base / str(i)), 0)
            self.assertEqual((self.base / str(i) / 'sub/hello.txt').read_bytes(), b'hello\n')
        pdf = self.base / 'real.pdf'
        pdf.write_bytes(b'%PDF-1.7\n%%EOF')
        self.assertNotEqual(self.run_cli('list', pdf).returncode, 0)

    def test_stored_rar_renamed_to_pdf(self):
        # Minimal RAR 4 fixture containing one uncompressed payload.txt.
        archive = self.base / 'report.2024.PDF'
        archive.write_bytes(bytes.fromhex(
            '526172211a0700cf907300000d00000000000000fd9c7400802b001300000013'
            '00000003dc2ead3f0000000014300b00a48100007061796c6f61642e7478744d'
            '696c6b5a6970205241522066697874757265c43d7b00400700'
        ))
        self.expect_code(self.run_cli('extract', archive, self.base / 'out'), 0)
        self.assertEqual((self.base / 'out/payload.txt').read_bytes(), b'MilkZip RAR fixture')

    def test_ambiguous_renamed_volume_does_not_guess(self):
        data = self.zip(members={'payload': os.urandom(9000)}).read_bytes()
        first = self.base / 'movie.mp4'
        first.write_bytes(data[:4096])
        for name in ['movie.002', 'movie.zip.002']:
            (self.base / name).write_bytes(data[4096:])
        self.assertNotEqual(self.run_cli('test', first).returncode, 0)

    def test_raw_and_corrupt_splits(self):
        data = self.zip().read_bytes()
        for i, block in enumerate((data[:45], data[45:80], data[80:]), 1):
            (self.base / f'raw.z0{i}.mp4').write_bytes(block)
        self.expect_code(self.run_cli('extract', self.base / 'raw.z03.mp4', self.base / 'raw'), 0)
        self.assertEqual((self.base / 'raw/sub/hello.txt').read_bytes(), b'hello\n')
        (self.base / 'bad.7z.001').write_bytes(b'garbage')
        (self.base / 'bad.7z.002').write_bytes(b'garbage')
        self.expect_code(self.run_cli('list', self.base / 'bad.7z.002'), 3)

    @unittest.skipUnless(sys.platform in ('darwin', 'win32'), 'platform code page backend')
    def test_legacy_zip_password(self):
        password = '中文'
        path = self.base / 'legacy.zip'
        write_encrypted_zip(path, 'entry', b'payload', password.encode('gbk'))
        book = self.base / 'book'
        book.write_bytes(('wrong\n' + password + '\n').encode())
        result = self.run_cli('try-passwords', path, book)
        self.expect_code(result, 0)
        self.assertIn(b'matched 1', result.stdout)
        self.expect_code(self.run_cli('extract', path, self.base / 'out', password), 0)
        self.assertEqual((self.base / 'out/entry').read_bytes(), b'payload')

    def test_raw_three_digit_and_truncated(self):
        data = self.zip(members={'payload': os.urandom(8000)}).read_bytes()
        for i in range(100):
            part = self.base / f'raw.z{i + 1:02}'
            part.write_bytes(data[i * 80:(i + 1) * 80 if i < 99 else None])
        self.expect_code(self.run_cli('test', part), 0)
        single = self.base / 'single.z01'
        single.write_bytes(data)
        self.expect_code(self.run_cli('test', single), 0)
        single.write_bytes(data[:-100])
        result = self.run_cli('list', single)
        self.expect_code(result, 10)
        self.assertIn(b'single.zip', result.stdout + result.stderr)

    def test_pkware_missing_disk(self):
        data = bytearray(b'PK\x07\x08' + self.zip().read_bytes())
        cd = data.index(b'PK\x01\x02')
        struct.pack_into('<I', data, cd + 42, 4)
        struct.pack_into('<HH', data, len(data) - 18, 2, 2)
        struct.pack_into('<I', data, len(data) - 6, 0)
        first = self.base / 'PART.Z01'
        first.write_bytes(data[:42])
        (self.base / 'part.ZIP').write_bytes(data[cd:])
        result = self.run_cli('list', first)
        self.expect_code(result, 10)
        self.assertIn(b'part.z02', (result.stdout + result.stderr).lower())

    @unittest.skipUnless(SEVEN, '7z required')
    def test_disguised_seven(self):
        (self.base / 'source').write_bytes(os.urandom(4096))
        subprocess.run([SEVEN, 'a', '-mx=0', 'raw.7z', 'source'], cwd=self.base,
                       check=True, capture_output=True)
        data = (self.base / 'raw.7z').read_bytes()
        for suffix in ('.mp4', '.删'):
            (self.base / ('raw.7z.001' + suffix)).write_bytes(data[:2048])
            last = self.base / ('raw.7z.002' + suffix)
            last.write_bytes(data[2048:])
            self.expect_code(self.run_cli('test', last), 0)

    @unittest.skipUnless(SEVEN, '7z required')
    def test_bounded_password_probe(self):
        (self.base / 'empty').touch()
        with (self.base / 'big').open('wb') as f:
            f.truncate(40 << 20)
        for ext in ('zip', '7z'):
            name = self.base / ('secret.' + ext)
            args = ['-mem=AES256'] if ext == 'zip' else []
            subprocess.run([SEVEN, 'a', '-mx=0', '-psecret', *args, name, 'empty', 'big'],
                           cwd=self.base, check=True, capture_output=True)
            passwords = self.base / 'passwords'
            passwords.write_bytes(b'wrong\nsecret\n')
            start = time.monotonic()
            result = self.run_cli('try-passwords', name, passwords)
            elapsed = time.monotonic() - start
            self.expect_code(result, 0)
            self.assertIn(b'matched 1', result.stdout)
            self.assertLess(elapsed, 0.5, ext)

    def test_zip_list_and_extract(self):
        data = secrets.token_bytes(1024 * 1024)
        archive = self.zip(members={"sub/hello.txt": data, "empty.txt": b""})
        for _ in range(3):
            result = self.run_cli("list", archive)
            self.expect_code(result, 0)
            self.assertIn(b"sub/hello.txt", result.stdout)
        dest = self.base / "out"
        self.expect_code(self.run_cli("extract", archive, dest), 0)
        self.assertEqual((dest / "sub/hello.txt").read_bytes(), data)
        self.assertEqual((dest / "empty.txt").read_bytes(), b"")

    def test_tar_and_compressed_tar(self):
        for mode, suffix in (("w", ".tar"), ("w:gz", ".tar.gz"),
                             ("w:bz2", ".tar.bz2"), ("w:xz", ".tar.xz"),
                             ("w:gz", ".tar.gz.删"), ("w:xz", ".tar.xz.bak")):
            with self.subTest(suffix=suffix):
                archive = self.base / ("archive" + suffix)
                with tarfile.open(archive, mode) as tf:
                    item = tarfile.TarInfo("sub/hello.txt")
                    item.size = 6
                    tf.addfile(item, io.BytesIO(b"hello\n"))
                dest = self.base / ("out" + suffix.replace(".", "-"))
                self.expect_code(self.run_cli("extract", archive, dest), 0)
                self.assertEqual((dest / "sub/hello.txt").read_bytes(), b"hello\n")

    def test_existing_file_preserved(self):
        archive = self.zip()
        dest = self.base / "out"
        (dest / "sub").mkdir(parents=True)
        existing = dest / "sub/hello.txt"
        existing.write_bytes(b"original user data")
        self.expect_code(self.run_cli("extract", archive, dest), 2)
        self.assertEqual(existing.read_bytes(), b"original user data")

    def test_existing_hardlink_preserved(self):
        outside = self.base / "outside.txt"
        outside.write_bytes(b"original user data")
        dest = self.base / "out"
        (dest / "sub").mkdir(parents=True)
        os.link(outside, dest / "sub/hello.txt")
        self.expect_code(self.run_cli("extract", self.zip(), dest), 2)
        self.assertEqual(outside.read_bytes(), b"original user data")

    def test_wrong_password_cleanup_and_retry(self):
        archive = self.base / "encrypted.zip"
        password = secrets.token_hex(16)
        write_encrypted_zip(archive, "secret.txt", b"secret contents", password.encode())
        dest = self.base / "out"
        self.expect_code(self.run_cli("extract", archive, dest), 5)
        self.expect_code(self.run_cli("extract", archive, dest, "wrong"), 6)
        self.assertFalse((dest / "secret.txt").exists())
        self.expect_code(self.run_cli("extract", archive, dest, password), 0)
        self.assertEqual((dest / "secret.txt").read_bytes(), b"secret contents")

    def test_crc_failure_removes_incomplete_file(self):
        archive = self.base / "corrupt.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_STORED) as zf:
            zf.writestr("hello.txt", b"original contents")
        raw = bytearray(archive.read_bytes())
        name_len, extra_len = struct.unpack_from("<HH", raw, 26)
        raw[30 + name_len + extra_len] ^= 1
        archive.write_bytes(raw)
        dest = self.base / "out"
        self.expect_code(self.run_cli("extract", archive, dest), 3)
        self.assertFalse((dest / "hello.txt").exists())

    def test_zip_slip_rejected_before_writes(self):
        archive = self.zip(members={"keep.txt": b"ok", "../outside.txt": b"escape"})
        dest = self.base / "out"
        self.expect_code(self.run_cli("extract", archive, dest), 7)
        self.assertFalse((self.base / "outside.txt").exists())
        self.assertFalse((dest / "keep.txt").exists())

    def test_renamed_files_detected_and_missing_volumes_reported(self):
        for name in ("notes.dat", "opened-archive"):
            with self.subTest(name=name):
                self.expect_code(self.run_cli("list", self.zip(name)), 0)
        for name in ("part.7z.001", "x.part01.rar"):
            with self.subTest(name=name):
                self.expect_code(self.run_cli("list", self.zip(name)), 0)

    def test_unicode_archive_and_destination(self):
        archive = self.zip("压缩包😀.zip", {"目录😀/文件🦊.txt": b"unicode"})
        dest = self.base / "输出😀"
        self.expect_code(self.run_cli("extract", archive, dest), 0)
        self.assertEqual((dest / "目录😀/文件🦊.txt").read_bytes(), b"unicode")

    @unittest.skipUnless(os.name == "nt", "Windows junction regression")
    def test_windows_junction_refused(self):
        import _winapi
        dest = self.base / "out"
        outside = self.base / "outside"
        dest.mkdir()
        outside.mkdir()
        link = dest / "sub"
        _winapi.CreateJunction(str(outside), str(link))
        try:
            self.expect_code(self.run_cli("extract", self.zip(), dest), 7)
            self.expect_code(self.run_cli("extract", self.zip(), link), 7)
            self.assertEqual(list(outside.iterdir()), [])
        finally:
            link.rmdir()

    @unittest.skipUnless(os.name == "nt", "Windows path aliases")
    def test_windows_aliases_rejected(self):
        for name in ("sub/.. /outside.txt", "NUL.txt", "dir/file.", "COM1"):
            with self.subTest(name=name):
                archive = self.zip(members={name: b"unsafe"})
                self.expect_code(self.run_cli("extract", archive, self.base / "out"), 7)

    @unittest.skipUnless(SEVEN, "pass a 7z command to test 7z encryption")
    def test_7z_and_header_encrypted_password(self):
        source = self.base / "hello.txt"
        source.write_bytes(b"seven zip")
        for encrypted in (False, True):
            archive = self.base / ("encrypted.7z" if encrypted else "plain.7z")
            password = secrets.token_hex(16) if encrypted else None
            args = [str(SEVEN), "a", "-t7z", str(archive), str(source)]
            if encrypted:
                args += ["-p" + password, "-mhe=on"]
            subprocess.run(args, capture_output=True, check=True, timeout=30)
            if encrypted:
                self.expect_code(self.run_cli("list", archive), 5)
                self.expect_code(self.run_cli("list", archive, password="wrong"), 6)
            dest = self.base / ("encrypted-out" if encrypted else "plain-out")
            self.expect_code(self.run_cli("extract", archive, dest, password), 0)
            self.assertEqual((dest / "hello.txt").read_bytes(), source.read_bytes())

    def test_tar_zstd(self):
        tar = self.base / "inner.tar"
        with tarfile.open(tar, "w") as tf:
            item = tarfile.TarInfo("sub/hello.txt")
            item.size = 5
            tf.addfile(item, io.BytesIO(b"hello"))
        archive = self.base / "archive.tar.zst"
        # A small RFC 8878 frame with a single raw block needs no external
        # zstd encoder (7-Zip supports decoding, but not creating this format).
        data = tar.read_bytes()
        assert len(data) < 128 * 1024
        frame = b"\x28\xb5\x2f\xfd\xa0" + struct.pack("<I", len(data))
        frame += ((len(data) << 3) | 1).to_bytes(3, "little") + data
        archive.write_bytes(frame)
        dest = self.base / "out"
        self.expect_code(self.run_cli("extract", archive, dest), 0)
        self.assertEqual((dest / "sub/hello.txt").read_bytes(), b"hello")


if __name__ == "__main__":
    unittest.main(verbosity=2)
