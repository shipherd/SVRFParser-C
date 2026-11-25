"""Compare native ASTs to public fixtures and inputs exercised by the reference tests."""
import argparse
import io
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


def public_inputs(ref, extended):
    from svrf_parser import Parser
    inputs = {}
    for path in sorted((ref / "tests" / "fixtures").rglob("*")):
        if path.is_file() and path.suffix != ".json":
            inputs[path.read_bytes().decode()] = path.stem
    if not extended:
        return inputs
    loader = unittest.TestLoader()
    suites = [loader.discover(str(ref / "tests" / tier), top_level_dir=str(ref))
              for tier in ("tier1", "tier3")]
    groups = ("parser", "updated_deck_syntax", "manual_gaps", "manual_accuracy", "documented_forms", "expression_contexts",
              "normalizer", "modifier_contracts", "clause_cst", "conditional_symbols",
              "validation", "semantic_passes", "operation_normalizer", "include_expansion",
              "ast_traversal_helpers", "svrf_constructs", "segmenter", "golden_snapshots",
              "operation_continuations", "tvf_script", "command_dictionary")
    suites.append(loader.loadTestsFromNames(["tests.test_" + g for g in groups]))
    current = None
    original = Parser.parse

    class Record(unittest.TextTestResult):
        def startTest(self, test):
            nonlocal current
            current = test.id().split(".")[-1]
            super().startTest(test)

    def capture(self):
        inputs.setdefault(self.source_text, current)
        return original(self)

    with patch.object(Parser, "parse", capture):
        result = unittest.TextTestRunner(stream=io.StringIO(), resultclass=Record).run(
            unittest.TestSuite(suites))
    if not result.wasSuccessful():
        raise RuntimeError(f"Reference tests failed: {result.errors[:1]} {result.failures[:1]}")
    return inputs


def compare(ref, exe, extended, details, validation=False, roundtrip=False):
    # The public stress fixture deliberately builds 1,400 nested ternaries.
    sys.setrecursionlimit(max(20000, sys.getrecursionlimit()))
    sys.path.insert(0, str(ref))
    from svrf_parser import parse, parse_with_diagnostics, validate_svrf
    from svrf_parser.exceptions import LexerError, ParseError
    inputs = public_inputs(ref, extended)
    expected = []
    failures = rt_bad = rt_count = val_bad = profile_bad = lex_bad = lex_count = strict_bad = 0
    inputs.update({s: "fatal lexical input" for s in ("|", "LAYER M 1\r\n|", "R {\n  COPY M\n}\n\x01")})
    with tempfile.TemporaryDirectory() as tmp:
        paths = []
        for src, label in inputs.items():
            try:
                ast, warnings = parse_with_diagnostics(src)
            except LexerError as err:
                lex_count += 1
                # File input retains original CRLF on all hosts.
                bad = Path(tmp) / "invalid"
                bad.write_bytes(src.encode("utf-8"))
                proc = subprocess.run([exe, "--diagnostics", bad], capture_output=True)
                ds = json.loads(proc.stdout)
                if (not proc.returncode or not ds or (ds[0]["line"], ds[0]["col"]) != (err.line, err.col)):
                    lex_bad += 1
                continue
            expected.append((label, json.loads(json.dumps(ast.to_dict(False))), src, not warnings))
            path = Path(tmp) / str(len(paths))
            path.write_bytes(src.encode("utf-8"))
            paths.append(str(path))
        run = subprocess.run([exe, "--ast", "--files-from", "-"],
                             input=("\n".join(paths) + "\n").encode(),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        output = run.stdout.splitlines()
        if run.returncode or len(output) != len(expected):
            raise RuntimeError(f"Native process status={run.returncode}, "
                               f"returned {len(output)} of {len(expected)} trees; {run.stderr[:150]!r}")
        strict_run = subprocess.run([exe, "--strict", "--summary", "--files-from", "-"],
                                    input=("\n".join(paths) + "\n").encode(), capture_output=True, timeout=120)
        strict_rows = [json.loads(row) for row in strict_run.stdout.splitlines()]
        if len(strict_rows) != len(paths):
            raise RuntimeError("Incomplete strict results")
        if validation:
            val_run = subprocess.run([exe, "--validate", "--no-includes", "--no-classify-external", "--diagnostics", "--files-from", "-"],
                                     input=("\n".join(paths) + "\n").encode(), capture_output=True, timeout=120)
            native_diag = [json.loads(row) for row in val_run.stdout.splitlines()]
            if len(native_diag) != len(paths):
                raise RuntimeError("Incomplete validation results")
            prof = subprocess.run([exe, "--profile", "--no-includes", "--no-classify-external", "--files-from", "-"],
                                  input=("\n".join(paths) + "\n").encode(), capture_output=True, timeout=120)
            profiles = [json.loads(row) for row in prof.stdout.splitlines()]
            if len(profiles) != len(paths):
                raise RuntimeError("Incomplete dialect profiles")
        for index, (row, (label, reference, src, clean)) in enumerate(zip(output, expected)):
            native = json.loads(row)
            try:
                parse(src, strict=True)
                strict_ok = True
            except (LexerError, ParseError):
                strict_ok = False
            if strict_ok != (strict_rows[index]["status"] == 0):
                if strict_bad < details:
                    print("Strict disposition:", label, repr(src[:100]), strict_ok, strict_rows[index]["status"])
                strict_bad += 1
            if native != reference:
                if failures < details:
                    print(label, repr(src[:180]))
                    print("  reference:", str(reference["statements"])[:450])
                    print("  native:   ", str(native["statements"])[:450])
                failures += 1
            if validation:
                ref_result = validate_svrf(src, follow_includes=False)
                if profiles[index] != json.loads(json.dumps(ref_result.profile.to_dict())):
                    if profile_bad < details:
                        print("Dialect profile:", label)
                    profile_bad += 1
                actual = sorted((d["severity"], d["code"]) for d in native_diag[index])
                wanted = sorted((d.severity, d.code) for d in ref_result.diagnostics)
                if actual != wanted:
                    if val_bad < details:
                        print("Validation:", label, repr(src[:80]), wanted[:5], actual[:5])
                    val_bad += 1
            if roundtrip and clean:
                rt_count += 1
                target = Path(tmp) / f"{index}.formatted"
                subprocess.run([exe, "--format", "--output", target, paths[index]], capture_output=True, check=True)
                second = subprocess.run([exe, "--ast", target], capture_output=True)
                if second.returncode != 0 or json.loads(second.stdout) != native:
                    if rt_bad < details:
                        print("Round trip:", label, repr(src[:100]))
                    rt_bad += 1
    print(f"ASTs matched exactly: {len(expected)-failures}/{len(expected)}")
    print(f"Fatal lexical status and location: {lex_count-lex_bad}/{lex_count}")
    print(f"Strict parse disposition: {len(expected)-strict_bad}/{len(expected)}")
    if roundtrip:
        print(f"Native format/reparse: {rt_count-rt_bad}/{rt_count} clean inputs")
    if validation:
        print(f"Validation code/severity multisets matched: {len(expected)-val_bad}/{len(expected)} (no includes)")
        print(f"Dialect profiles matched: {len(expected)-profile_bad}/{len(expected)}")
    return bool(failures or rt_bad or val_bad or profile_bad or lex_bad or strict_bad)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("reference", type=Path)
    cli.add_argument("executable", type=Path)
    cli.add_argument("--extended", action="store_true")
    cli.add_argument("--details", type=int, default=0)
    cli.add_argument("--validation", action="store_true")
    cli.add_argument("--roundtrip", action="store_true")
    args = cli.parse_args()
    sys.exit(compare(args.reference.resolve(), args.executable.resolve(), args.extended, args.details,
                     args.validation, args.roundtrip))
