"""Black-box filesystem, CLI and validation policy tests. All inputs are synthetic."""
import argparse
import json
import subprocess
import tempfile
from pathlib import Path


def check(exe):
    with tempfile.TemporaryDirectory() as tmp:
        home = Path(tmp)
        (home / "parts").mkdir()
        (home / "other").mkdir()
        (home / "root.15a").write_bytes(b"LAYER BASE 1\r\nR {\r\nINCLUDE parts/mid\r\n}\r\n")
        (home / "parts/mid").write_text("INCLUDE leaf", encoding="utf8")
        (home / "leaf").write_bytes(b"COPY BASE\r\nCOPY EXTERN_A\r\nCOPY EXTERN_A\r\nCOPY OTHER_B")
        (home / "companion.13a").write_text("// EXTERN_A\n// OTHER_B_INDEX\n", encoding="utf8")
        (home / "other/context").write_text("// OTHER_B\n", encoding="utf8")
        (home / "symbols").write_text('{"rules":[{"file_globs":["le[ae]f"], "layer_like_symbols":["extern_a"]}]}', encoding="utf8")

        def run(*args, status=0, data=None):
            p = subprocess.run([exe, *args], cwd=home, input=data, capture_output=True, timeout=20)
            assert p.returncode == status, (p.returncode, status, p.stderr[:150])
            return p.stdout

        def obj(*args, **kw):
            return json.loads(run(*args, **kw))

        mode = ("--practical", "--companion", "companion.13a", "--companion", "parts/mid",
                "--companion", "leaf", "--companion", "other/context")
        diags = obj(*mode, "--diagnostics", "--origins", "root.15a")
        assert [d["code"] for d in diags] == ["semantic.reference.companion_candidate", "semantic.reference.external_candidate"]
        assert [d["line"] for d in diags] == [2, 4]
        assert all(d["filename"] == "leaf" and d["include_stack"] == ["root.15a", "parts/mid"] for d in diags)
        report = obj(*mode, "--manifest", "symbols", "--summary", "root.15a")
        assert (report["raw_unresolved"], report["deduped_unresolved"], report["manifest_resolved"],
                report["remaining_unresolved"], report["valid"]) == (3, 2, 1, 1, True)
        no_paths = obj(*mode, "--diagnostics", "root.15a")
        assert not any("filename" in d or "include_stack" in d for d in no_paths)
        assert len(run("--summary", "--files-from", "-", data=b"root.15a\ncompanion.13a\nleaf").splitlines()) == 3
        run("--format", "--output", "formatted", "root.15a")
        before = (home / "formatted").read_bytes()
        run("--format", "--output", "formatted", "leaf", status=2)
        assert before == (home / "formatted").read_bytes()
        assert obj("--validate", "--diagnostics", "absent", status=1)[0]["code"] == "validation.read_error"
        assert obj("--strict", "--validate", "--diagnostics", "-", status=1, data=b"X = (")[0]["severity"] == "error"
        recovered = obj("--fail-on-warnings", "--summary", "-", status=1, data=b"X = (1")
        assert recovered["status"] == 0 and recovered["diagnostics"] == 1
        prefix = b"DMACRO PAIR P Q { COPY P }\nLAYER A 1\nLAYER B 2\n"
        inline = b"OUT = DFM DV OVERRIDE CMACRO PAIR A B\n  DVPARAMS B VMIN 0 VMAX 1 SYNC\n  RDB \"results with spaces\""
        formatted = run("--format", "-", data=prefix + inline)
        assert b'"results with spaces"' in formatted
        assert obj("--strict", "-", data=prefix + inline) == obj("--strict", "-", data=formatted)
        bad_call = obj("--validate", "--diagnostics", "-", status=1, data=prefix + b"OUT = DFM DV OVERRIDE CMACRO PAIR A")
        assert [d["code"] for d in bad_call] == ["semantic.macro.argument_count"]
        # The number of paths doubles at each stage, but none are recursive.
        chain = []
        for i in range(36):
            for side in "AB":
                body = "" if i == 35 else f"CMACRO A{i+1}\nCMACRO B{i+1}"
                chain.append(f"DMACRO {side}{i} {{\n{body}\n}}")
        assert obj("--validate", "--diagnostics", "-", data="\n".join(chain).encode()) == []
        cycle = b"DMACRO FIRST { CMACRO SECOND }\nDMACRO SECOND { CMACRO FIRST }"
        recursive = obj("--validate", "--diagnostics", "-", status=1, data=cycle)
        assert [d["code"] for d in recursive] == ["semantic.macro.recursive"] * 2
        def tree(text):
            return obj("--strict", "-", data=text.encode())["statements"]

        def codes(text, invalid=False):
            ds = obj("--validate", "--strict", "--no-includes", "--diagnostics", "-", data=text.encode(), status=int(invalid))
            return [d["code"] for d in ds]

        def roundtrip(text):
            result = tree(text)
            assert tree(run("--format", "-", data=text.encode()).decode()) == result
            return result

        report, rule = roundtrip('DFM PATTERN MATCH REPORT\n"LAYER"\n"DRC"\nR { DFM SELECT BY NET A B }')
        assert report["arguments"] == ["LAYER", "DRC"] and rule["body"][0]["op"] == "DFM SELECT BY NET"
        assert not codes("LVS REPORT TRIVIAL PORTS YES\nLVS REPORT UNITS NO")
        assert codes("DFM PATTERN MATCH REPORT A\nNEXT = 2", True) == ["semantic.directive.missing_argument"]
        assert codes("LVS REPORT UNITS UNKNOWN_OPTION", True) == ["semantic.directive.invalid_value"]
        assert tree("X = NET INTERACT A B > 1") == roundtrip("X = A NET INTERACT B > 1")
        assert codes("LAYER A 1\nR { A NET INTERACT ABSENT > 1 }", True) == ["semantic.reference.undefined"]
        e, = roundtrip("X = EXPAND TEXT ? MARKERS BY 2*STEP\nPRIMARY ONLY CASE SENSITIVE")
        assert e["expression"]["operands"][0]["value"] == "?" and e["expression"]["modifiers"][0][1]["op"] == "*"
        d, = roundtrip('DFM SPEC VIA REDUNDANCY COUNT "ABC" TARGET V CONNECTIVITY [ A _TARGET1_ ] [ _TARGET2_ B ] END CONNECTIVITY')
        assert d["variant"] == "REDUNDANCY COUNT" and d["body"][-1]["keywords"] == ["END", "CONNECTIVITY"]
        block, = roundtrip('R {\nX = DFM COPY A\nB\n(C AND D)\n(ANGLE E == 0) NOT TOUCH EDGE F\nDFM RDB X "out.rdb"\n}')
        assignment, edge, rdb = block["body"]
        assert len(assignment["expression"]["operands"]) == 3 and edge["op"] == "NOT TOUCH EDGE" and rdb["op"] == "DFM RDB"
        assign, = roundtrip('X = DFM DP MASK0 A (OPPOSITE 0) B (ANCHOR "a b")')
        assert [v.get("name", v.get("text")) for v in assign["expression"]["operands"]] == ["A", "(OPPOSITE 0)", "B", '(ANCHOR "a b")']
        block, = roundtrip('R {\nNET AREA RATIO A B > 1 ACCUMULATE M\n#IFDEF F\nEXTRA\n#ENDIF\n'
                           '[ AREA(A) ] RDB "a b.rdb"\n#IFNDEF H\nTAIL\n#ENDIF\nLAST BY LAYER\n'
                           '#IFDEF OTHER\nCOPY C\n#ENDIF\n}')
        ratio, other = block["body"]
        assert ratio["modifiers"][-4]["then_body"][0]["text"] == "EXTRA"
        assert ratio["modifiers"][-3]["text"] == '[ AREA(A) ] RDB "a b.rdb"'
        assert ratio["modifiers"][-1]["text"] == "LAST BY LAYER" and other["then_body"][0]["op"] == "COPY"
        device_macro = "DMACRO P {\n<A> <B> [PROPERTY V\n#IFDEF F\n, W\n#ENDIF\nHIDDEN PROPERTY X,Y\n#DECRYPT\nopaque\n#ENDCRYPT\n"
        macro, = roundtrip(device_macro + "]\n}")
        aux, prop = macro["body"]
        assert aux["layers"] == ["A", "B"] and prop["properties"] == ["V"]
        assert prop["body"][0]["then_body"][0]["properties"] == ["W"] and prop["body"][1]["properties"] == ["X", "Y"]
        damaged = (device_macro + "}\nLAYER NEXT 1").encode()
        macro, following = obj("--ast", "-", data=damaged)["statements"]
        assert macro["body"][1]["body"][-1]["parse_status"] == "opaque" and following["name"] == "NEXT"
        assert [d["code"] for d in obj("--strict", "--diagnostics", "-", data=damaged, status=1)] == ["parser.property.unterminated"]

        literal = "#!tvf\r\n# comment\r\n::tvf::VERBATIM {LAYER A 1}; tvf::VERBATIM {\r\nR { COPY A }\r\n}\r\n"
        (home / "literal").write_bytes(literal.encode())
        script, = obj("--strict", "literal")["statements"]
        assert (script["parse_status"], script["content"], [v["name"] for v in script["body"]]) == ("literal", literal, ["A", "R"])
        run("--format", "--output", "literal.printed", "literal")
        assert (home / "literal.printed").read_bytes() == literal.encode()
        assert codes(literal) == []
        for tail, code in (("set x 1\ntvf::VERBATIM {LAYER B 2}", "parser.tvf.opaque_tcl"),
                           ("tvf::VERBATIM {LAYER B 2} extra", "parser.tvf.opaque_tcl"),
                           ("tvf::VERBATIM {\n// {\n}", "parser.tvf.unterminated_verbatim")):
            src = (literal + tail).encode()
            (home / "mixed").write_bytes(src)
            script, = obj("--ast", "mixed")["statements"]
            assert script["parse_status"] == "partial" and len(script["body"]) == 2
            diag, = obj("--strict", "--diagnostics", "mixed", status=1)
            assert (diag["code"], diag["start_offset"], diag["end_offset"]) == (code, len(literal), len(literal)+1)
        (home / "literal_fragment").write_text("LAYER REAL 1\n", encoding="utf8")
        (home / "wrapped").write_text("#!tvf\n#INCLUDE missing_before\ntvf::VERBATIM {\nINCLUDE literal_fragment\n}\n"
                                      "set x {\nINCLUDE missing_after\n}\n", encoding="utf8")
        diags = obj("--validate", "--diagnostics", "wrapped", status=1)
        assert sorted(d["code"] for d in diags) == ["parser.tvf.opaque_tcl", "semantic.tvf.incomplete"]

        maps = tree("LAYER MAP >=6 <=8 DATATYPE <4 92\nLAYER MAP 5 TEXTTYPE 2 90 7")
        assert [c["op"] for c in maps[0]["gds_num"]] == [">=", "<="]
        assert (maps[1]["internal_num"], maps[1]["target_texttype"]) == (90, 7)
        base = "LAYER MET 1\nLAYER LABELS 2\n"
        for long, short, args in (("INTERNAL", "INT", "MET"), ("EXTERNAL", "EXT", "MET"), ("ENCLOSURE", "ENC", "MET LABELS")):
            assert tree(base + f"R {{ {long} {args} < 1 }}")[-1]["body"][0]["op"] == short
            assert codes(base + f"R {{ {long} {args} }}", True) == ["semantic.drc.missing_constraint"]
        script = b'[/*\r\nINCLUDE absent\r\nputs "[ok]"\r\n*/]'
        (home / "script").write_bytes(b"TVF FUNCTION EDGE Demo " + script + b"\nINCLUDE leaf")
        assert not any("include" in d["code"] for d in obj("--validate", "--diagnostics", "script"))
        assert obj("--strict", "script")["statements"][0]["arguments"] == ["EDGE", "Demo", script.decode()]
        run("--format", "--output", "script.formatted", "script")
        assert script in (home / "script.formatted").read_bytes()
        device = base + 'DEVICE T MET MET(G) (S D) BY SHAPE\nTEXT MODEL LAYER LABELS TEXT PROPERTY LAYER LABELS MET SIGNATURE ? MET LABELS'
        n = tree(device)[-1]
        assert n["pins"] == [["MET", "G"]] and n["swap_lists"] == [["S", "D"]] and n["connection_mode"] == "SHAPE"
        assert n["text_model_layer"] == "LABELS" and n["text_property_layers"] == ["LABELS", "MET"] and n["signature"] == [None, ["MET", "LABELS"]]
        assert codes(device) == []
        assert codes("#DEFINE A 1\n#UNDEFINE A\n#DEFINE A 2") == []
        assert codes("#DEFINE A 1\n#DEFINE A 2", True) == ["semantic.duplicate_preprocessor"]
        pre = "#USING KEYWORD FMACRO\nDMACRO P X Y { X OR Y }\n" + base
        for call in ("CMACRO P MET LABELS", "FMACRO P(MET LABELS)"):
            assert codes(pre + "OUT = " + call + " OR MET") == []
            assert tree(pre + "OUT = " + call)[-1]["expression"]["name"] == "P"
        via = tree("DFM SPEC VIA V VIASHAPE 1 2 ENC1 0.1 ENC2 0.2")[0]
        assert via["kind"] == "VIA" and [c["keywords"][0] for c in via["body"]] == ["VIASHAPE", "ENC1", "ENC2"]
        for inner in ("LOCAL_RESULT = SIZE SRC BY GRID", "/*\nLOCAL_RESULT = SIZE SRC BY GRID\n*/"):
            local = base + "DFM SPEC SVRF W (SRC(NODAL) : LOCAL_RESULT) VARIABLES [GRID = 2] [\n" + inner + "\n] CENTER"
            spec = tree(local)[-1]
            assert spec["inputs"] == [["SRC", True]] and spec["outputs"] == ["LOCAL_RESULT"] and spec["center"]
            assert codes(local) == []
            assert codes(local + "\nBAD = COPY LOCAL_RESULT", True)
            assert codes(local.replace("SIZE SRC", "SIZE MET"), True)
        assert codes("RESOLUTION 0", True) == ["semantic.directive.invalid_value"]
        assert codes(base + 'OUT = DFM DV ANALYZE MET\nRDB "MiXeD.rdb"') == []
        assert codes(base + "OUT = DFM DV ANALYZE MET RDB NOPSEUDO", True) == ["semantic.drc.missing_modifier"]
        geom = base + "VARIABLE GAP 1\n"
        edge = tree(geom + "RESULT = EXPAND EDGE OUT BY GAP ((ANGLE == 90 MET) NOT TOUCH EDGE LABELS)")[-1]["expression"]
        assert len(edge["operands"]) == 1 and edge["operands"][0]["op"] == "NOT TOUCH EDGE"
        grow = tree(geom + "RESULT = GROW TOP BY GAP (INTERACT MET (OR MET LABELS))")[-1]["expression"]
        assert grow["operands"][0]["op"] == "INTERACT" and len(grow["operands"][0]["operands"]) == 2
        for op, direction in (("GROW", "TOP"), ("SHRINK", "BOTTOM"), ("EXPAND EDGE", "OUTSIDE")):
            src = f"OUT = {op} {direction} BY 2\n  (A OR B)\nLAYER NEXT 4"
            out, following = tree(src)
            operation = out["expression"]
            arg, = operation["operands"]
            assert (operation["op"], arg["op"], arg["left"]["name"], arg["right"]["name"]) == (op, "OR", "A", "B")
            assert operation["modifiers"][0] == direction and operation["modifiers"][1][1]["value"] == 2
            assert following["name"] == "NEXT"
            assert tree(run("--format", "-", data=src.encode()).decode()) == [out, following]
        check_rule, following = tree("CHECK_W {\nGROW A TOP BY 2\n(B OR C)\n}\nLAYER NEXT 4")
        first, second = check_rule["body"]
        assert (first["op"], first["operands"][0]["name"], second["op"], following["name"]) == ("GROW", "A", "OR", "NEXT")
        for op in ("CONNECT", "SCONNECT"):
            src = (op + ' M1 "wire B" MASK "BY" "TVF" "INCLUDE" LIB::M2\n  BY "LAYER"'
                   + (' LINK "rail A" ABUT ALSO' if op == "SCONNECT" else '') + "\nLAYER NEXT 4")
            connect, following = tree(src)
            assert connect["layers"] == ["M1", "wire B", "MASK", "BY", "TVF", "INCLUDE", "LIB::M2"]
            assert (connect["via_layer"], following["name"]) == ("LAYER", "NEXT")
            assert connect["link_name"] == ("rail A" if op == "SCONNECT" else None)
            assert connect["abut_also"] == (op == "SCONNECT")
            assert tree(run("--format", "-", data=src.encode()).decode()) == [connect, following]
        conn, after = tree('SCONNECT A "wire B"\n BY\n "via A"\n LINK\n "Net" ABUT\n ALSO\nLAYER NEXT 4')
        assert (conn["layers"], conn["via_layer"], conn["link_name"], conn["abut_also"], after["name"]) == (
            ["A", "wire B"], "via A", "Net", True, "NEXT")
        out, after = tree("OUT = EXPAND EDGE OUT BY FACTOR\n2\n (A OR B)\n CORNER\n FILL\nLAYER NEXT 4")
        op = out["expression"]
        assert (op["operands"][0]["op"], op["modifiers"][1][0], op["modifiers"][-1], after["name"]) == (
            "OR", "BY FACTOR", "CORNER FILL", "NEXT")
        for stem in ("CONNECT A B\n BY", "SCONNECT A B ABUT", "OUT = GROW TOP BY",
                     "OUT = GROW TOP BY 1\n (A OR B)\n BOTTOM BY",
                     "OUT = EXPAND EDGE OUT BY 2\n (A OR B)\n EXTEND BY FACTOR"):
            raw = (stem + "\nLAYER NEXT 4").encode()
            error, after = obj("--ast", "-", data=raw)["statements"]
            assert error["type"] == "ErrorNode" and "NEXT" not in error["skipped_text"] and after["name"] == "NEXT"
            assert [d["code"] for d in obj("--strict", "--diagnostics", "-", data=raw, status=1)] == ["parser.parse_error"]
        out, rule, after = tree("OUT = GROW TOP BY 2\nCHECK_X { COPY B }\nLAYER NEXT 4")
        assert (out["expression"]["operands"], rule["name"], after["name"]) == ([], "CHECK_X", "NEXT")
        branch, after = tree("#IFDEF TEST\nOUT = GROW TOP BY 2\n#ELSE\nOUT = COPY A\n#ENDIF\nLAYER NEXT 4")
        assert branch["then_body"][0]["expression"]["operands"] == [] and after["name"] == "NEXT"
        assert branch["else_body"][0]["expression"]["op"] == "COPY"
        counted = tree(base + "RESULT = (MET WITH EDGE == 1 LABELS) NOT WITH EDGE MET")[-1]["expression"]
        assert counted["op"] == "NOT WITH EDGE" and counted["left"]["expr"]["right"]["name"] == "LABELS"
        layers = [f"WIRE{i}" for i in range(33)]
        defs = "".join(f"LAYER {n} {i}\n" for i, n in enumerate(layers))
        assert codes(defs + "CONNECT " + " ".join(layers[:32])) == []
        assert codes(defs + "CONNECT " + " ".join(layers), True)


def release_paths(exe, library):
    roots = (Path.home(), Path(__file__).resolve().parents[1], exe.parent, library.parent)
    names = set()
    for path in roots:
        if path.parent == path:
            continue
        names.update((str(path), path.as_posix()))
        if len(path.drive) == 2 and path.drive[1] == ":":
            # MSYS GCC and a native Windows Python can spell the same directory differently.
            drive_path = path.drive[0].lower() + path.as_posix()[2:]
            names.update(("/" + drive_path, "/cygdrive/" + drive_path))
    needles = {name.lower().encode(encoding) for name in names for encoding in ("utf-8", "utf-16-le")}
    for path in (exe, library):
        data = path.read_bytes().lower()
        if any(needle in data for needle in needles):
            raise AssertionError(f"Local build path embedded in release file: {path.name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--release-library", type=Path, help="also check the release executable and library for local paths")
    args = parser.parse_args()
    exe = args.executable.resolve()
    check(str(exe))
    if args.release_library:
        release_paths(exe, args.release_library.resolve())
    print("CLI filesystem and policy tests passed.")
