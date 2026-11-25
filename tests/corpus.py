"""Compare every normalized statement and parse diagnostic, without reporting deck contents or paths."""
import argparse
import collections
import concurrent.futures
import hashlib
import itertools
import json
import subprocess
import sys
from pathlib import Path


def differing_field(left, right):
    stack = [(left, right, "$")]
    while stack:
        a, b, field = stack.pop()
        if isinstance(a, dict) and isinstance(b, dict):
            if a.keys() != b.keys():
                return field + ".fields"
            stack.extend((a[k], b[k], field + "." + k) for k in reversed(a))
        elif isinstance(a, (tuple, list)) and isinstance(b, list):
            if len(a) != len(b):
                return field + ".length"
            stack.extend((x, y, field + "[]") for x, y in zip(a, b))
        elif a != b:
            return field
    return None


def declaration_anchors(path):
    """Independent check of unambiguous complete LAYER and LAYER MAP lines, outside opaque/embedded bodies."""
    from svrf_parser.lexer import Lexer
    from svrf_parser.tokens import TokenType as T
    tokens = Lexer(path.read_bytes().decode("utf-8", "replace")).tokens()
    depth = 0
    line = []
    result = {}
    for token in tokens:
        if token.type in (T.NEWLINE, T.EOF):
            if depth == 0 and len(line) >= 3 and line[0].type == T.IDENT and line[0].value == "LAYER":
                if (len(line) == 6 and line[1].value == "MAP" and line[3].value in ("DATATYPE", "TEXTTYPE")
                        and all(line[i].type == T.NUMBER for i in (2, 4, 5))):
                    result[line[0].offset] = ("LayerMap", line[2].value, line[3].value, line[4].value, line[5].value)
                elif (line[1].type == T.IDENT and line[1].value not in ("MAP", "RESOLUTION")
                      and all(t.type == T.NUMBER for t in line[2:])):
                    result[line[0].offset] = ("LayerDef", line[1].raw.upper(), tuple(t.value for t in line[2:]))
            line = []
        else:
            if token.type == T.SYMBOL:
                if token.value in ("}", ")", "]"):
                    depth = max(0, depth-1)
                elif token.value in ("{", "(", "["):
                    depth += 1
            line.append(token)
    return result


def add_name(digest, name):
    raw = name.encode("utf8")
    digest.update(len(raw).to_bytes(8, "big"))
    digest.update(raw)


def strip_spans(node, anchors, result, names, wrappers, ref_rules):
    start = node["span"]["start_offset"]
    stack = [node]
    rules = []
    while stack:
        v = stack.pop()
        if isinstance(v, dict):
            span = v.pop("span")
            key = span["start_offset"]
            if v["type"] == "RuleCheckBlock":
                result["rules_checked"] += 1
                add_name(names, v["name"])
                rules.append((key, v))
            elif v["type"] == "EncryptedBlock":
                wrappers[v["parse_status"]] += 1
            if key in anchors and v["type"] in ("LayerMap", "LayerDef"):
                if v["type"] == "LayerMap":
                    item = ("LayerMap", v["gds_num"], v["map_type"], v["type_num"], v["internal_num"])
                else:
                    item = ("LayerDef", v["name"], tuple(v["numbers"]))
                if anchors[key] == item:
                    result["source_declarations_matched"] += 1
                    del anchors[key]
            stack.extend(reversed(v.values()))
        elif isinstance(v, list):
            stack.extend(reversed(v))
    for start_pos, rule in rules:
        queue = ref_rules.get((start_pos, rule["name"]))
        if queue:
            delta = differing_field(queue.popleft().to_dict(False), rule)
            if delta is None:
                result["rules_with_exact_ast"] += 1
            else:
                result["rule_difference:" + delta] += 1
    return start


def compare(job):
    reference, exe, path = job
    sys.path.insert(0, reference)
    from svrf_parser import ast, parse_file_with_diagnostics
    from svrf_parser.exceptions import LexerError
    sys.setrecursionlimit(max(20000, sys.getrecursionlimit()))
    result = collections.Counter()
    try:
        tree, warnings = parse_file_with_diagnostics(path)
    except LexerError:
        summary = json.loads(subprocess.run([exe, "--summary", path], capture_output=True).stdout)
        result["matching_lex_failures" if summary["status"] == 1 else "disposition_differences"] = 1
        return result
    first = {}
    ref_names, native_names = hashlib.sha256(), hashlib.sha256()
    ref_wrappers, native_wrappers = collections.Counter(), collections.Counter()
    ref_rules = collections.defaultdict(collections.deque)
    anchors = declaration_anchors(Path(path))
    py_missing = set(anchors)
    for node in tree.walk():
        if node.start_offset in py_missing:
            if isinstance(node, ast.LayerMap):
                value = ("LayerMap", node.gds_num, node.map_type, node.type_num, node.internal_num)
            elif isinstance(node, ast.LayerDef):
                value = ("LayerDef", node.name, tuple(node.numbers))
            else:
                value = None
            if value == anchors[node.start_offset]:
                py_missing.remove(node.start_offset)
        if isinstance(node, ast.RuleCheckBlock):
            add_name(ref_names, node.name)
            ref_rules[(node.start_offset, node.name)].append(node)
        elif isinstance(node, ast.EncryptedBlock):
            ref_wrappers[node.parse_status] += 1
    by_offset = {s.start_offset: s for s in tree.statements}
    result["python_source_declarations_matched"] = len(anchors) - len(py_missing)
    result["python_unmatched_source_declarations"] = len(py_missing)
    result["source_declarations_checked"] = len(anchors)
    with subprocess.Popen([exe, "--statements", "--spans", path], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL) as proc:
        for stmt, row in itertools.zip_longest(tree.statements, proc.stdout):
            c = json.loads(row) if row is not None else None
            at = strip_spans(c, anchors, result, native_names, native_wrappers, ref_rules) if c is not None else None
            expected = stmt.to_dict(False) if stmt is not None else None
            if stmt is None or row is None:
                reason = "top_level_count"
            else:
                # Normalize tuple/list differences without another full-tree JSON copy.
                reason = differing_field(expected, c)
            if c is not None:
                aligned = by_offset.pop(at, None)
                if aligned is None:
                    result["native_only:" + c["type"]] += 1
                else:
                    diff = reason if aligned is stmt else differing_field(aligned.to_dict(False), c)
                    if diff is None:
                        result["source_aligned_exact_statements"] += 1
                    else:
                        result["source_aligned_difference:" + type(aligned).__name__ + diff[1:]] += 1
            if reason:
                first[reason] = first.get(reason, 0) + 1
            result["statements_checked"] += 1
        if proc.wait():
            result["disposition_differences"] += 1
    result["files_with_tree"] = 1
    result["files_with_exact_ordered_rule_names"] = int(ref_names.digest() == native_names.digest())
    result["files_with_exact_wrapper_counts"] = int(ref_wrappers == native_wrappers)
    for s in by_offset.values():
        result["reference_only:" + type(s).__name__] += 1
    result["unmatched_source_declarations"] = len(anchors)
    result["files_with_exact_ast"] = int(not first)
    for reason, count in first.items():
        result["ast_difference:" + reason] += count
    rows = json.loads(subprocess.run([exe, "--diagnostics", path], capture_output=True).stdout)
    positions = ("line", "col", "end_line", "end_col", "start_offset", "end_offset")
    ref = [(d.code, *(getattr(d, k) for k in positions)) for d in warnings]
    native = [(d["code"], *(d[k] for k in positions)) for d in rows]
    result["python_files_without_parse_diagnostics"] = int(not ref)
    result["native_files_without_parse_diagnostics"] = int(not native)
    result["files_with_exact_parse_diagnostic_codes"] = int([v[0] for v in ref] == [v[0] for v in native])
    result["files_with_exact_parse_diagnostic_spans"] = int(ref == native)
    return result


def audit_one(job):
    try:
        return compare(job)
    except Exception as exc:
        # OS and parser exceptions may include private file names or excerpts.
        return collections.Counter({"audit_failures": 1, "failure_type:" + type(exc).__name__: 1})


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("reference", type=Path)
    cli.add_argument("executable", type=Path)
    cli.add_argument("inputs", type=Path)
    cli.add_argument("--jobs", type=int, default=1, help="number of simultaneous reference trees held in memory")
    args = cli.parse_args()
    files = [args.inputs] if args.inputs.is_file() else sorted(p for p in args.inputs.rglob("*") if p.is_file())
    if not files or args.jobs < 1:
        cli.error("supply a file or nonempty directory and a positive worker count")
    jobs = [(str(args.reference.resolve()), str(args.executable.resolve()), str(p)) for p in files]
    total = collections.Counter()
    with concurrent.futures.ProcessPoolExecutor(max_workers=args.jobs) as pool:
        for row in pool.map(audit_one, jobs):
            total.update(row)
    print(json.dumps(dict(total), indent=2, sort_keys=True))
    return bool(total["audit_failures"] or total["disposition_differences"] or total["unmatched_source_declarations"]
                or total["python_unmatched_source_declarations"] or any(
        total["files_with_tree"] != total[key] for key in (
            "files_with_exact_ast", "files_with_exact_parse_diagnostic_spans",
            "files_with_exact_ordered_rule_names", "files_with_exact_wrapper_counts")))


if __name__ == "__main__":
    sys.exit(main())
