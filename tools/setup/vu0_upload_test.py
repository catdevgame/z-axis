"""vu0_upload_test.py: the VU0 upload's two files in the generated folder's manifest (python3 -I vu0_upload_test.py).

vu0_upload.py writes vu0_upload.vif and vu0_upload.recomp into a folder the recompiler has finished, after its
.ps2recomp-manifest; list_in_manifest lists them there. The app build's key of a data folder
(platform/mac/make-app.sh data_print, run here as that script has it) must then be the manifest's, with no file
read; and its other path, hashing every file, must run on each python3 of this machine (Xcode's command line tools
have 3.9, which has no hashlib.file_digest)."""
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TREE = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(1, os.path.join(os.path.dirname(HERE), 'readable'))
spec = importlib.util.spec_from_file_location('vu0_upload', os.path.join(HERE, 'vu0_upload.py'))
vu0_upload = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vu0_upload)

HEAD = ('ps2recomp manifest 1\nrecompiler src-0 clang\nconfig 00 config.ns.toml\nelf 11 SLUS_204.15\n'
        'ghidra-map 22 ghidra-functions.csv\n')


def data_print():
    """make-app.sh's data_print: the Python between its heredoc's marks."""
    text = read(os.path.join(TREE, 'platform', 'mac', 'make-app.sh')).decode()
    return re.search(r"^data_print\(\) \{\n.*?<<'PY'\n(.*?)\nPY\n", text, re.S | re.M).group(1)


def read(path):
    with open(path, 'rb') as f:
        return f.read()


def pythons():
    found = {os.path.realpath(sys.executable)}
    for p in ('/usr/bin/python3', shutil.which('python3')):
        if p and os.path.exists(p):
            found.add(p)
    return sorted(found)


class Manifest(unittest.TestCase):
    def setUp(self):
        self.make()

    def make(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)
        self.files = {'register_functions.cpp': b'void r() {}\n', 'FUN_00100000_0x100000.cpp': b'x' * 40,
                      'zeta.h': b'#pragma once\n'}
        for name, data in self.files.items():
            with open(os.path.join(self.dir, name), 'wb') as f:
                f.write(data)
        listed = sorted((n.encode(), len(d)) for n, d in self.files.items())
        with open(os.path.join(self.dir, vu0_upload.MANIFEST), 'wb') as f:
            f.write(HEAD.encode() + b'files %d\n' % len(listed) + b''.join(b'%d %s\n' % (s, n) for n, s in listed))

    def upload(self):
        for name, data in (('vu0_upload.vif', b'\0' * 256), ('vu0_upload.recomp', b'0' * 40 + b'\n')):
            with open(os.path.join(self.dir, name), 'wb') as f:
                f.write(data)

    def key(self, python):
        run = subprocess.run([python, '-I', '-', '-DZX_X=' + self.dir], input=data_print(), capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        return run.stdout.split(), run.stderr

    def test_listed_in_the_recompilers_form(self):
        self.upload()
        self.assertTrue(vu0_upload.list_in_manifest(self.dir, ['vu0_upload.vif', 'vu0_upload.recomp']))
        text = read(os.path.join(self.dir, vu0_upload.MANIFEST))
        self.assertTrue(text.startswith(HEAD.encode() + b'files 5\n'))
        names = [l.split(b' ', 1)[1] for l in text[len(HEAD) + 8:].split(b'\n') if l]
        self.assertEqual(names, sorted(names))
        self.assertIn(b'256 vu0_upload.vif\n', text)
        self.assertIn(b'41 vu0_upload.recomp\n', text)
        # (again: the same manifest, each file once)
        vu0_upload.list_in_manifest(self.dir, ['vu0_upload.vif', 'vu0_upload.recomp'])
        self.assertEqual(read(os.path.join(self.dir, vu0_upload.MANIFEST)), text)

    def test_no_manifest_none_written(self):
        os.remove(os.path.join(self.dir, vu0_upload.MANIFEST))
        self.upload()
        self.assertFalse(vu0_upload.list_in_manifest(self.dir, ['vu0_upload.vif']))
        self.assertFalse(os.path.exists(os.path.join(self.dir, vu0_upload.MANIFEST)))

    def test_the_build_keys_the_folder_by_its_manifest(self):
        for python in pythons():
            with self.subTest(python=python):
                self.make()
                self.upload()
                (_, _, count, *key), err = self.key(python)
                self.assertNotEqual(key[0], 'manifest', 'two files not in the manifest: every file hashed')
                self.assertIn('hashing every file', err)
                vu0_upload.list_in_manifest(self.dir, ['vu0_upload.vif', 'vu0_upload.recomp'])
                (_, _, count, *key), err = self.key(python)
                manifest = read(os.path.join(self.dir, vu0_upload.MANIFEST))
                self.assertEqual((count, key), ('6', ['manifest', hashlib.sha256(manifest).hexdigest()]), err)
                self.assertIn('is what its manifest lists (5 files)', err)

    def test_the_other_path_runs_on_each_python(self):
        self.upload()
        want = hashlib.sha256()
        names = sorted(os.listdir(self.dir))
        for n in names:
            want.update(n.encode() + b'\0' + hashlib.sha256(read(os.path.join(self.dir, n))).digest())
        for python in pythons():
            with self.subTest(python=python):
                (_, _, count, *key), _ = self.key(python)
                self.assertEqual((count, key), (str(len(names)), [want.hexdigest()]))


if __name__ == '__main__':
    unittest.main()
