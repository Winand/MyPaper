"""Analyze whether a PDF carries explicit reading-order information.

Checks:
  1. Document-level structure: tagged PDF (/MarkInfo), logical structure tree
     (/StructTreeRoot), /Lang, viewer preferences, page layout/mode, XMP.
  2. Page-level structure keys: /Tabs, /StructParents.
  3. Text order comparison: content-stream block order (PyMuPDF default)
     versus a column-aware recursive XY-cut of block bounding boxes, and versus
     a naive row-major (sort=True) order.

Usage: python tools/analyze_pdf_reading_order.py FILE.pdf [--pages N]
Requires: pymupdf
"""

import argparse
import sys
from collections import Counter

import pymupdf


def structure_report(doc):
    print("== Document structure ==")
    print("pages:", doc.page_count)
    print("metadata:", {k: v for k, v in doc.metadata.items() if v})
    cat = doc.pdf_catalog()
    keys = ["MarkInfo", "StructTreeRoot", "Lang", "PageLayout", "PageMode",
            "ViewerPreferences", "OutputIntents", "Metadata"]
    for key in keys:
        kind, value = doc.xref_get_key(cat, key)
        present = kind != "null"
        print(f"  /{key}: {'yes' if present else 'no'}"
              + (f" ({value})" if present and len(value) < 80 else ""))

    page_tabs = Counter()
    page_structparents = 0
    for p in doc:
        kind, value = doc.xref_get_key(p.xref, "Tabs")
        page_tabs[value if kind != "null" else "(none)"] += 1
        k2, _ = doc.xref_get_key(p.xref, "StructParents")
        if k2 != "null":
            page_structparents += 1
    print("  page /Tabs values:", dict(page_tabs))
    print("  pages with /StructParents:", page_structparents)

    xmp = doc.get_xml_metadata()
    print("  XMP metadata:", f"{len(xmp)} chars" if xmp else "none")
    for marker in ("StructTreeRoot", "pdfuaid", "pdfaid", "Marked"):
        if marker in xmp:
            print(f"    XMP contains {marker}")
    print()


def xy_cut_order(blocks, min_gap=10.0):
    """blocks: list of (idx, x0, y0, x1, y1). Returns list of idx in reading order."""
    def cut(items):
        n = len(items)
        if n <= 1:
            return items
        by_y = sorted(items, key=lambda b: (b[2], b[1]))
        gaps_h = []
        max_y1 = -1e9
        for i in range(n - 1):
            max_y1 = max(max_y1, by_y[i][4])
            gap = by_y[i + 1][2] - max_y1
            if gap >= min_gap:
                gaps_h.append((gap, i + 1))
        by_x = sorted(items, key=lambda b: (b[1], b[2]))
        gaps_v = []
        max_x1 = -1e9
        for i in range(n - 1):
            max_x1 = max(max_x1, by_x[i][3])
            gap = by_x[i + 1][1] - max_x1
            if gap >= min_gap:
                gaps_v.append((gap, i + 1))
        if gaps_h:
            _, k = max(gaps_h)
            return cut(by_y[:k]) + cut(by_y[k:])
        if gaps_v:
            _, k = max(gaps_v)
            return cut(by_x[:k]) + cut(by_x[k:])
        # Tight cluster (e.g. lines of a paragraph): vertical then horizontal.
        return sorted(items, key=lambda b: (round(b[2] / 4), b[1]))
    return [b[0] for b in cut(blocks)]


def column_count(blocks, page_width, min_gap=10.0):
    """Rough count of side-by-side text columns from non-full-width blocks."""
    narrow = [b for b in blocks if (b[3] - b[1]) < page_width * 0.5]
    if len(narrow) < 2:
        return 1
    intervals = sorted((b[1], b[3]) for b in narrow)
    merged = []
    for x0, x1 in intervals:
        if merged and x0 <= merged[-1][1] + min_gap:
            merged[-1][1] = max(merged[-1][1], x1)
        else:
            merged.append([x0, x1])
    return len(merged)


def concordance(a, b):
    if len(a) < 2:
        return 1.0
    pos_b = {v: i for i, v in enumerate(b)}
    n = len(a)
    total = n * (n - 1) // 2
    agree = 0
    for i in range(n):
        for j in range(i + 1, n):
            if (a[i] in pos_b and a[j] in pos_b and
                    ((pos_b[a[i]] < pos_b[a[j]]))):
                agree += 1
    return agree / total if total else 1.0


def analyze_pdf(path, max_pages=0):
    doc = pymupdf.open(path)
    structure_report(doc)
    print("== Text order analysis ==")
    total = doc.page_count if max_pages <= 0 else min(doc.page_count, max_pages)
    exact_xy = exact_sort = 0
    multi_col_pages = 0
    multi_exact_xy = 0
    multi_conc_xy = 0.0
    multi_conc_sort = 0.0
    sum_conc_xy = sum_conc_sort = 0.0
    mismatches = []
    empty_pages = 0
    for pno in range(total):
        page = doc[pno]
        raw = page.get_text("blocks")
        text_blocks = []
        for bi, b in enumerate(raw):
            x0, y0, x1, y1, text = b[:5]
            btype = b[6] if len(b) > 6 else 0
            if btype == 0 and text.strip():
                text_blocks.append((bi, float(x0), float(y0), float(x1), float(y1), text.strip()))
        if len(text_blocks) < 2:
            empty_pages += 1
            continue
        stream = [b[0] for b in text_blocks]
        geom = xy_cut_order(text_blocks)
        sorted_blocks = page.get_text("blocks", sort=True)
        by_geom = {(b[1], b[2], b[3], b[4], b[5]): b[0] for b in text_blocks}
        sort_order = []
        for b in sorted_blocks:
            text = b[4].strip()
            btype = b[6] if len(b) > 6 else 0
            if btype != 0 or not text:
                continue
            key = (float(b[0]), float(b[1]), float(b[2]), float(b[3]), text)
            if key in by_geom:
                sort_order.append(by_geom[key])
        c_xy = concordance(stream, geom)
        c_sort = concordance(stream, sort_order) if len(sort_order) == len(stream) else 0.0
        cols = column_count(text_blocks, page.rect.width)
        if cols >= 2:
            multi_col_pages += 1
            if stream == geom:
                multi_exact_xy += 1
            multi_conc_xy += c_xy
            multi_conc_sort += c_sort
        sum_conc_xy += c_xy
        sum_conc_sort += c_sort
        if stream == geom:
            exact_xy += 1
        if stream == sort_order:
            exact_sort += 1
        if stream != geom and len(mismatches) < 8:
            mismatches.append((pno + 1, len(text_blocks), cols, c_xy, c_sort))

    analyzed = total - empty_pages
    print(f"pages analyzed: {analyzed}/{total} (text pages)")
    print(f"pages with side-by-side columns: {multi_col_pages}")
    print(f"content order == XY-cut column-aware order (exact): {exact_xy}/{analyzed} "
          f"({100.0*exact_xy/max(1,analyzed):.1f}%)")
    print(f"content order == naive row-major order (exact):    {exact_sort}/{analyzed} "
          f"({100.0*exact_sort/max(1,analyzed):.1f}%)")
    print(f"mean pairwise order agreement vs XY-cut:   {100.0*sum_conc_xy/max(1,analyzed):.1f}%")
    print(f"mean pairwise order agreement vs row-major: {100.0*sum_conc_sort/max(1,analyzed):.1f}%")
    if multi_col_pages:
        print(f"multi-column pages: exact XY-cut match {multi_exact_xy}/{multi_col_pages}; "
              f"mean agreement XY-cut {100.0*multi_conc_xy/multi_col_pages:.1f}% vs "
              f"row-major {100.0*multi_conc_sort/multi_col_pages:.1f}%")
    if mismatches:
        print("sample pages where content order != XY-cut (page, blocks, columns, agree_xy, agree_sort):")
        for row in mismatches:
            print("  ", row)
    doc.close()


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("pdf")
    ap.add_argument("--pages", type=int, default=0, help="limit number of pages analyzed")
    args = ap.parse_args()
    analyze_pdf(args.pdf, args.pages)


if __name__ == "__main__":
    main()
