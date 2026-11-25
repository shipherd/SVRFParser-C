"""Verify generated grammar tables against a local Python reference checkout."""
import argparse
import json
import sys
from pathlib import Path


def tables(source):
    sys.path.insert(0, str(source.resolve()))
    from svrf_parser.command_dictionary import COMMANDS
    trie = {}
    for name, command in COMMANDS.items():
        branch = trie
        for word in name.split():
            branch = branch.setdefault(word, {})
        branch[None] = command
    pending = [("", trie)]
    rows = []
    for word, branch in pending:
        first = len(pending)
        children = sorted(k for k in branch if k is not None)
        pending.extend((k, branch[k]) for k in children)
        cmd = branch.get(None)
        name = json.dumps(cmd.name) if cmd else "NULL"
        forms = json.dumps(";".join(" ".join(f) for f in cmd.forms)) if cmd and cmd.forms is not None else "NULL"
        route = "M_" + cmd.route.upper() if cmd and cmd.route else "M_NONE"
        rows.append(f'    {{"{word}", {first}, {len(children)}, {name}, {forms}, {route}, {cmd.min_args if cmd else 0}}},')
    yield "dictionary.inc", rows
    from svrf_parser.dfm_defaults import PATTERNS
    yield "defaults.inc", [
        f'    {{"{target}", {len(pattern.split())}, {{{", ".join(map(json.dumps, pattern.split()))}}}}},'
        for target, patterns in PATTERNS.items() for pattern in patterns]
    from svrf_parser.dfm_spec_parser import _CLAUSE_HEADS, _MAT_HEADS, _MIN_ARGUMENTS, _VARIANTS
    from svrf_parser.operation_expression_handlers import _CELL_MODIFIERS, _TEXT_MODIFIERS
    from svrf_parser.perc_parser import _CLAUSE_WORDS
    from svrf_parser.semantic_symbols import (_SEMANTIC_REFERENCE_SKIP_NAMES, _SVRF_KEYWORDS,
                                              _DIRECTIVE_HEADS, _DRC_MODIFIERS)
    from svrf_parser.semantic_directives import _DIRECTIVE_MIN_ARGUMENTS, _DIRECTIVE_ALLOWED_ARGUMENT_COUNTS
    grammar = source / "svrf_parser" / "svrf_spec" / "data"
    words = json.loads((grammar / "keywords.json").read_bytes())
    tables = json.loads((grammar / "parser_tables.json").read_bytes())["tables"]
    tables.update(cell_modifier=_CELL_MODIFIERS, text_modifier=_TEXT_MODIFIERS, skip_reference=_SEMANTIC_REFERENCE_SKIP_NAMES,
                  perc_clause=_CLAUSE_WORDS, fill_variant=_VARIANTS,
                  fill_clause={ws[0] for ws in _CLAUSE_HEADS},
                  mat_clause={ws[0] for ws in _MAT_HEADS})
    roles = {word: set(flags) for word, flags in words["keyword_registry"].items()}
    for key, values in tables.items():
        for word in values:
            roles.setdefault(word, set()).add(key)
    flags = sorted(set().union(*roles.values()))
    assert len(flags) <= 64
    mask = {key: 1 << i for i, key in enumerate(flags)}
    yield "flags.inc", [f"#define F_{key.upper()} UINT64_C({mask[key]})" for key in flags]
    aliases = words["keyword_aliases"]
    lines = []
    for word in sorted(roles.keys() | aliases.keys()):
        canonical = aliases.get(word, word)
        bits = sum(mask[key] for key in roles[canonical])
        bp = tables["infix_bp"].get(canonical, 0)
        lines.append(f'    {{"{word}", {{"{canonical}", UINT64_C({bits}), {bp}}}}},')
    yield "words.inc", lines
    entries = json.loads((grammar / "operation_schemas.json").read_bytes())["entries"]
    lines = []
    for e in sorted(entries, key=lambda e: (-len(e["head_prefix"]), e["name"])):
        head = ", ".join(json.dumps(w) for w in e["head_prefix"])
        lines.append(f'    {{{{{head}, NULL}}, "{e["name"]}", '
                     f'"{e.get("parse_strategy", "default")}"}},')
    yield "operations.inc", lines
    lines = []
    for mode, heads in (("DFM_FILL", _CLAUSE_HEADS), ("DFM_MAT", _MAT_HEADS)):
        for head in sorted(heads, key=lambda ws: (-len(ws), ws)):
            words = ", ".join(json.dumps(w) for w in head)
            lines.append(f'    {{{mode}, {_MIN_ARGUMENTS.get(head[0], 0)}, {{{words}, NULL}}}},')
    yield "clauses.inc", lines
    roles_c = {"layer": "R_LAYER", "scalar": "R_SCALAR", "literal": "R_LITERAL",
               None: "R_GENERIC"}
    lines = []
    for name, c in sorted(json.loads((grammar / "operation_schemas.json").read_bytes())["contracts"].items()):
        roles = ", ".join(roles_c[r] for r in c.get("operand_roles", [])) or "R_GENERIC"
        lines.append(f'    {{"{name}", {c.get("min_operands", 0)}, {c.get("min_constraints", 0)}, '
                     f'{c.get("min_modifiers", 0)}, {int(c.get("requires_content", False))}, '
                     f'{{{roles}}}, {roles_c[c.get("single_operand_role")]}, '
                     f'{roles_c[c.get("variadic_operand_role")]} }},')
    yield "contracts.inc", lines
    lines = []
    for keys in sorted(_DIRECTIVE_MIN_ARGUMENTS.keys() | _DIRECTIVE_ALLOWED_ARGUMENT_COUNTS.keys()):
        mask = sum(1 << n for n in _DIRECTIVE_ALLOWED_ARGUMENT_COUNTS.get(keys, []))
        lines.append(f'    {{"{" ".join(keys)}", {_DIRECTIVE_MIN_ARGUMENTS.get(keys, 0)}, {mask}}},')
    yield "directive_counts.inc", lines
    yield "skip_names.inc", [f'    "{word}",' for word in sorted(
        set(_SEMANTIC_REFERENCE_SKIP_NAMES) | _SVRF_KEYWORDS | _DIRECTIVE_HEADS | _DRC_MODIFIERS)]
    from svrf_parser.dialect_profile import DIALECT_PROFILE_REGISTRY as profiles
    from svrf_parser.feature_spec import SUPPORT_NOTICE_REGISTRY as notices
    entries = sorted((*profiles.ast_profiles, *profiles.directive_profiles, *profiles.operation_profiles),
                     key=lambda e: e.name)
    dialects = sorted({v for e in entries for v in e.dialects})
    families = sorted({e.family for e in entries})
    tags = sorted({v for e in entries for v in e.tags})
    yield "profile_groups.inc", [
        f'static const char *const {name}[] = {{{", ".join(map(json.dumps, items))}}};'
        for name, items in (("dialects", dialects), ("families", families), ("tags", tags))]
    lines = []
    for e in entries:
        keys = getattr(e, "keywords", getattr(e, "head_prefix", ()))
        kind = getattr(e, "node_type", "Directive" if hasattr(e, "keywords") else "DRCOp")
        notice = notices.get(e.name)
        msg = json.dumps(notice.message) if notice and notice.emit_warning else "NULL"
        dmask = sum(1 << dialects.index(v) for v in e.dialects)
        tmask = sum(1 << tags.index(v) for v in e.tags)
        assert max(dmask.bit_length(), tmask.bit_length(), len(families)) <= 64 and len(keys) < 6
        lines.append(f'    {{"{e.name}", N_{kind}, {{{", ".join([*map(json.dumps, keys), "NULL"])}}}, '
                     f'{len(keys)}, UINT64_C({dmask}), {families.index(e.family)}, UINT64_C({tmask}), '
                     f'{int(e.support_level != "full")}, {msg}}},')
    yield "profile.inc", lines


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("--generate", action="store_true")
    args = parser.parse_args()
    for filename, entries in tables(args.reference):
        data = ("/* Generated from specification data; see tests/check_tables.py. */\n"
                + "\n".join(entries) + "\n").encode("ascii")
        dest = Path(__file__).resolve().parents[1] / "src" / filename
        if args.generate:
            dest.write_bytes(data)
        elif dest.read_bytes().replace(b"\r\n", b"\n") != data:
            raise SystemExit(f"stale grammar table: {filename}")
