"""Compile a UTF-8 locale dictionary in TextId order. Missing entries use English."""
import argparse
import json
import re
from pathlib import Path

UI = Path(__file__).resolve().parents[1] / 'main/ui'


def catalog():
    header = (UI / 'UiLocale.h').read_text(encoding='utf-8')
    body = header.split('enum class TextId')[1].split('{')[1].split('};')[0]
    ids = re.findall(r'\b\w+\b', re.sub(r'//.*', '', body))
    source = (UI / 'UiLocale.cpp').read_text(encoding='utf-8')
    # Both board variants of the wallpaper label occupy the same TextId.
    source = re.sub(r'#if CONFIG_IDF_TARGET_ESP32S31\n(.*?)#else\n.*?#endif', r'\1', source, flags=re.S)
    labels = re.findall(r'^\s*\{("(?:[^"\\]|\\.)*"),', source, re.M)
    if ids.pop() != 'Count' or len(ids) != len(labels):
        raise ValueError(f'TextId and English labels out of sync: {len(ids)}, {len(labels)}')
    return dict(zip(ids, map(json.loads, labels)))


def compile_table(base, translations, strict=False):
    unknown = translations.keys() - base.keys()
    if unknown:
        raise ValueError(f'Unknown TextIds: {sorted(unknown)}')
    tokens = re.compile(r'%(?:%|[-+0-9.]*l*[a-zA-Z])?|\{n\}')
    lines = []
    for key, english in base.items():
        value = translations.get(key)
        if not value and not strict:
            lines.append('nullptr,')
            continue
        if not isinstance(value, str) or not value.strip() or '\0' in value:
            raise ValueError(f'Invalid or missing translation: {key}')
        if tokens.findall(english) != tokens.findall(value):
            raise ValueError(f'Format mismatch: {key}')
        lines.append(json.dumps(value, ensure_ascii=False) + ',')
    return '\n'.join(lines) + '\n'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('locale', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--strict', action='store_true')
    args = parser.parse_args()
    table = compile_table(catalog(), json.loads(args.locale.read_text(encoding='utf-8')), args.strict)
    args.output.write_text(table, encoding='utf-8')
