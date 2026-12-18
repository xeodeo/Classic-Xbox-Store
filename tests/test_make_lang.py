"""Tests for scripts/make_lang.py. Run: python3 -I tests/test_make_lang.py"""
import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'scripts'))
import make_lang  # noqa: E402

DATA = os.path.join(HERE, 'data', 'lang')


def write(directory, name, text):
    path = os.path.join(directory, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)
    return path


class Generate(unittest.TestCase):
    def test_output_matches_snapshot(self):
        with tempfile.TemporaryDirectory() as out:
            make_lang.generate(DATA, os.path.join(DATA, 'src'), out)
            for name in ('LangMessages.h', 'LangTable.inc'):
                with open(os.path.join(out, name), encoding='utf-8') as f:
                    actual = f.read()
                with open(os.path.join(DATA, 'expected', name), encoding='utf-8') as f:
                    self.assertEqual(f.read(), actual, name)


class Errors(unittest.TestCase):
    def errors(self, catalogs, source='tr(Msg::A);'):
        with tempfile.TemporaryDirectory() as tmp:
            lang = os.path.join(tmp, 'lang')
            for name, text in catalogs.items():
                write(lang, name, text)
            src = os.path.join(tmp, 'src')
            write(src, 'use.cpp', source)
            with self.assertRaises(make_lang.CatalogErrors) as caught:
                make_lang.generate(lang, src, os.path.join(tmp, 'out'))
            return [(e.kind, os.path.basename(e.path), e.message_id) for e in caught.exception.errors]

    def test_malformed_line(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nB "b"\n', 'es.txt': 'A = "a"\n'}),
                         [(make_lang.Kind.MALFORMED, 'en.txt', None)])

    def test_unsupported_conversion(self):
        self.assertEqual(self.errors({'en.txt': 'A = "%d games"\n', 'es.txt': 'A = "%*d juegos"\n'}),
                         [(make_lang.Kind.CONVERSION, 'es.txt', 'A')])

    def test_unsupported_escape(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nB = "a\\xe1a"\n', 'es.txt': 'A = "a"\n'}),
                         [(make_lang.Kind.MALFORMED, 'en.txt', None)])

    def test_catalog_not_utf8(self):
        with tempfile.TemporaryDirectory() as tmp:
            write(tmp, 'en.txt', 'A = "a"\n')
            with open(os.path.join(tmp, 'es.txt'), 'wb') as f:
                f.write(b'A = "\xe1"\n')
            src = os.path.join(tmp, 'src')
            write(src, 'use.cpp', 'tr(Msg::A);')
            with self.assertRaises(make_lang.CatalogErrors) as caught:
                make_lang.generate(tmp, src, os.path.join(tmp, 'out'))
            self.assertEqual([(e.kind, os.path.basename(e.path)) for e in caught.exception.errors],
                             [(make_lang.Kind.ENCODING, 'es.txt')])

    def test_use_in_a_comment_does_not_count(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nB = "b"\n', 'es.txt': 'A = "a"\nB = "b"\n'},
                                     'tr(Msg::A); // Msg::B\n/* Msg::B */'),
                         [(make_lang.Kind.UNUSED, 'en.txt', 'B')])

    def test_unescaped_quote(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nB = "b"c"\n', 'es.txt': 'A = "a"\n'}),
                         [(make_lang.Kind.MALFORMED, 'en.txt', None)])

    def test_duplicate(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nA = "b"\n', 'es.txt': 'A = "a"\n'}),
                         [(make_lang.Kind.DUPLICATE, 'en.txt', 'A')])

    def test_missing_translation(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nB = "b"\n', 'es.txt': 'A = "a"\n'},
                                     'tr(Msg::A); tr(Msg::B);'),
                         [(make_lang.Kind.MISSING, 'es.txt', 'B')])

    def test_unknown_in_translation(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\n', 'es.txt': 'A = "a"\nB = "b"\n'}),
                         [(make_lang.Kind.UNKNOWN, 'es.txt', 'B')])

    def test_unused(self):
        self.assertEqual(self.errors({'en.txt': 'A = "a"\nB = "b"\n', 'es.txt': 'A = "a"\nB = "b"\n'}),
                         [(make_lang.Kind.UNUSED, 'en.txt', 'B')])

    def test_placeholder_mismatch(self):
        self.assertEqual(self.errors({'en.txt': 'A = "%d of %s"\n', 'es.txt': 'A = "%s de %d"\n'}),
                         [(make_lang.Kind.PLACEHOLDERS, 'es.txt', 'A')])

    def test_reference_language_required(self):
        self.assertEqual(self.errors({'es.txt': 'A = "a"\n'}),
                         [(make_lang.Kind.MISSING, 'en.txt', None)])


if __name__ == '__main__':
    unittest.main()
