#!/usr/bin/env python3
"""Generate OpenShim's Enhanced stock base imports.

Stock Redux materials inherit their techniques with
`import * from "BZBase.material"` (213 files) or
`import * from "BZTerrainBase.material"` (the detail atlases). Stock bases only
carry Classic schemes, so under the Enhanced viewport scheme those materials
fall back to stock shaders. OpenShim redirects those two imports, while its
Enhanced resources are ready, to the files written here
(src/patches/ogre_script_import_cache.cpp).

Each output is the stock base verbatim plus:
  - the `en-*` and `og-*` techniques of Campaign Reimagined's CR_BZBase /
    CR_BZBaseCockpit / CR_BZTerrainBase, retargeted to OpenShim's OSE_* programs;
  - the abstract passes those techniques use, renamed BZPassScheme* ->
    OSEPassScheme* (BZTerrainPassScheme* -> OSETerrainPassScheme*) so they do
    not collide with the stock passes of the same file.
CR's image-based-lighting fragment overrides are CR programs. Object ones
(CR_BaseIBL*) become OpenShim's OSE_BaseIBL* twins and keep their IBL texture
units, so stock objects get the static and per-planet IBL without CR. Terrain
ones (CR_TerrainIBL*) become the plain OSE_TerrainEN* fragment of the same
tier and their IBL texture units are dropped. CR's `CR_ShimOrStock_*` aliases
retarget directly to `OSE_*`. Stock schemes and glow rendering are unchanged.
The OSE_BaseIBLHigh* passes also get a `teamMap` texture unit right after
brdfLut, bound to the neutral openshim_team_off.dds; single-player player paint
(src/patches/sp_player_paint.cpp) swaps it on the player ship's clone only.

The outputs use a `.import` extension so no resource group parses them as
scripts: they are only ever read through the redirected import, which keeps the
redefined BZBase/BZTerrainBase objects out of the material manager.

Usage:
  python scripts/generate_stock_enhanced_base.py \
      --stock-dir "<Redux>/BZ_ASSETS_CORE/common/BZ_MATERIALS" \
      --cr-dir "<Campaign-Reimagined>/Materials" [--check]
"""

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PAYLOAD = REPO / "resources" / "renderer" / "enhanced"

TARGETS = [
    {
        "stock": "BZBase.material",
        "cr": "CR_BZBase.material",
        "out": "openshim_stock_bzbase.import",
        "pass_from": "BZPassScheme",
        "pass_to": "OSEPassScheme",
        "materials": {"BZBase": "CR_BZBase", "BZBaseCockpit": "CR_BZBaseCockpit"},
        "keep_ibl": True,
        "default_emissive": True,
        "pbr_orm": True,
    },
    {
        "stock": "BZTerrainBase.material",
        "cr": "CR_BZTerrainBase.material",
        "out": "openshim_stock_bzterrainbase.import",
        "pass_from": "BZTerrainPassScheme",
        "pass_to": "OSETerrainPassScheme",
        "materials": {"BZTerrainBase": "CR_BZTerrainBase"},
    },
]

IBL_FRAGMENTS = [
    (re.compile(r"\bCR_BaseIBLHigh(PSSM|Shadow|NoShadow)_fragment\b"), r"OSE_BaseIBLHigh\1_fragment"),
    (re.compile(r"\bCR_TerrainIBLHigh(PSSM|Shadow|NoShadow)_fragment\b"), r"OSE_TerrainENHigh\1_fragment"),
    (re.compile(r"\bCR_ShimOrStock_(\w+)\b"), r"OSE_\1"),
]
IBL_UNITS = ("irradianceMap", "prefilteredEnvMap", "brdfLut")

# Neutral team-paint and pattern units for the en-high IBL programs
# (TEAM_PAINT_ENABLED + OSE_TEAM_PATTERN).
TEAM_UNIT = (
    "\n\n\t\t\ttexture_unit teamMap\n"
    "\t\t\t{\n"
    "\t\t\t\ttexture_alias OpenShimTeamMask\n"
    "\t\t\t\ttexture openshim_team_off.dds 2d\n"
    "\t\t\t}\n\n"
    "\t\t\ttexture_unit teamPatternMap\n"
    "\t\t\t{\n"
    "\t\t\t\ttexture_alias OpenShimTeamPattern\n"
    "\t\t\t\ttexture openshim_team_off.dds 2d\n"
    "\t\t\t\ttex_address_mode wrap\n"
    "\t\t\t}"
)

# Neutral linear ORM (AO=1, roughness=0.5, metallic=0) and optional Enhanced
# base colour units for opt-in PBR materials (#1976).
ORM_UNITS = (
    "\n\n\t\t\ttexture_unit ormMap\n"
    "\t\t\t{\n"
    "\t\t\t\ttexture_alias OrmMap\n"
    "\t\t\t\ttexture openshim_orm_default.dds 2d\n"
    "\t\t\t}\n\n"
    "\t\t\ttexture_unit pbrAlbedoMap\n"
    "\t\t\t{\n"
    "\t\t\t\ttexture_alias PbrAlbedoMap\n"
    "\t\t\t\ttexture openshim_orm_default.dds 2d\n"
    "\t\t\t}"
)


def load(path):
    return path.read_text(encoding="latin-1").replace("\r\n", "\n")


def strip_comments(text):
    return re.sub(r"//[^\n]*", "", text)


def blocks(text):
    """Top-level `{}` blocks as (header line, start, end); `//` comments skipped."""
    out = []
    depth = 0
    pos = 0
    header_start = 0
    header = ""
    n = len(text)
    while pos < n:
        if text.startswith("//", pos):
            nl = text.find("\n", pos)
            pos = n if nl < 0 else nl
            continue
        c = text[pos]
        if c == "{":
            if depth == 0:
                lines = [l.strip() for l in strip_comments(text[header_start:pos]).split("\n") if l.strip()]
                header = lines[-1] if lines else ""
                # The block starts at its header line, comments above it excluded.
                line_start = text.rfind("\n", 0, text.rfind(header, header_start, pos)) + 1
                block_start = line_start
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                out.append((header, block_start, pos + 1))
                header_start = pos + 1
        pos += 1
    if depth != 0:
        raise ValueError("unbalanced braces")
    return out


def find_block(text, header):
    for h, s, e in blocks(text):
        if h == header:
            return s, e
    raise KeyError(header)


def drop_ibl_units(technique):
    for unit in IBL_UNITS:
        while True:
            m = re.search(r"\n[ \t]*texture_unit\s+" + unit + r"\s*\{", technique)
            if not m:
                break
            depth = 0
            pos = technique.index("{", m.start())
            while True:
                if technique[pos] == "{":
                    depth += 1
                elif technique[pos] == "}":
                    depth -= 1
                    if depth == 0:
                        break
                pos += 1
            end = pos + 1
            technique = technique[:m.start()] + technique[end:]
    technique = re.sub(r"\n[ \t]*\n([ \t]*\n)+", "\n\n", technique)
    return re.sub(r"\n[ \t]*\n([ \t]*\})", r"\n\1", technique)


def add_team_unit(technique):
    """Append the teamMap unit after brdfLut in an OSE_BaseIBLHigh* pass."""
    if not re.search(r"\bOSE_BaseIBLHigh\w*_fragment\b", technique):
        return technique
    m = re.search(r"\n[ \t]*texture_unit\s+brdfLut\s*\{", technique)
    if not m:
        raise ValueError("OSE_BaseIBLHigh technique has no brdfLut unit to anchor teamMap on")
    depth = 0
    pos = technique.index("{", m.start())
    while True:
        if technique[pos] == "{":
            depth += 1
        elif technique[pos] == "}":
            depth -= 1
            if depth == 0:
                break
        pos += 1
    return technique[:pos + 1] + TEAM_UNIT + technique[pos + 1:]


def add_pbr_orm_support(technique):
    """Wire pbrParams + ormMap/pbrAlbedoMap into Enhanced High/Medium/Low passes (#1976)."""
    m = re.search(
        r"(fragment_program_ref\s+OSE_Base(?:IBLHigh|ENHigh|ENMedium|ENLow)(?:NoShadow|Shadow|PSSM)_fragment\s*\{)([^}]*)(\})",
        technique,
    )
    if not m:
        return technique
    inner = m.group(2)
    if "pbrParams" not in inner:
        existing = inner.rstrip(" \t\n")
        param_line = (existing + "\n" if existing else "\n") + "\t\t\t\tparam_named pbrParams float4 $pbr $pbrBaseColor 0 0\n\t\t\t"
        technique = technique[:m.start(2)] + param_line + technique[m.end(2):]
    # Append ormMap + pbrAlbedoMap at the end of the pass block so they always
    # sit after every inherited/IBL/team texture unit.
    pass_m = re.search(r"\bpass\b[^{]*\{", technique)
    if not pass_m:
        raise ValueError("Enhanced PBR technique has no pass block")
    depth = 0
    pos = technique.index("{", pass_m.start())
    while True:
        if technique[pos] == "{":
            depth += 1
        elif technique[pos] == "}":
            depth -= 1
            if depth == 0:
                break
        pos += 1
    # Insert right before the newline + indent preceding the pass closing brace.
    insert_at = pos
    while insert_at > 0 and technique[insert_at - 1] in " \t":
        insert_at -= 1
    if insert_at > 0 and technique[insert_at - 1] == "\n":
        insert_at -= 1
    return technique[:insert_at] + ORM_UNITS + technique[insert_at:]


def add_pbr_variables(out, s, e):
    """Declare default `$pbr` and `$pbrBaseColor` variables in BZBase / BZBaseCockpit."""
    segment = out[s:e]
    if re.search(r"^\s*set\s+\$pbr\b", segment, re.M):
        return out
    updated, count = re.subn(
        r'^([ \t]*)set\s+\$glow\b[^\n]*\n',
        lambda m: (
            m.group(0)
            + m.group(1) + 'set $pbr "0"\n'
            + m.group(1) + 'set $pbrBaseColor "0"\n'
        ),
        segment,
        count=1,
        flags=re.M,
    )
    if count != 1:
        raise ValueError("material has no `set $glow` line to anchor `$pbr` on")
    return out[:s] + updated + out[e:]


def default_emissive(block):
    """Declare `emissive 1 1 1` on an Enhanced abstract pass.

    The Enhanced object shaders scale the emissive map by the pass emissive
    colour (0 = dark, 1 = as authored) so scripts can dim or pulse running
    lights. Ogre's default pass emissive is black, so an Enhanced pass that
    never sets one must declare white or its emissive map disappears. The
    renamed OSE passes are only used by en-* techniques, so stock schemes and
    the glow technique are untouched.
    """
    if re.search(r"^[ \t]*emissive\b", block, re.M):
        return block
    block, count = re.subn(r"^([ \t]*)specular\b[^\n]*\n", lambda m: m.group(0) + m.group(1) + "emissive 1 1 1\n",
                           block, count=1, flags=re.M)
    if count != 1:
        raise ValueError("abstract pass has no specular line to anchor emissive on")
    return block


def profile_techniques(material_body):
    inner = material_body[material_body.index("{") + 1:material_body.rindex("}")]
    out = []
    for header, s, e in blocks(inner):
        block = inner[s:e]
        scheme = re.search(r"^\s*scheme\s+(\S+)", strip_comments(block), re.M)
        if header == "technique" and scheme and (
            scheme.group(1).startswith("en-") or scheme.group(1).startswith("og-")
        ):
            out.append(block)
    return out


def declared_programs():
    names = set()
    for program in PAYLOAD.glob("*.program"):
        for m in re.finditer(r"^\s*(?:vertex|fragment)_program\s+(\S+)", strip_comments(load(program)), re.M):
            names.add(m.group(1))
    return names


def glow_technique_offset(text, start, end):
    """Offset of the first `scheme glow` technique inside `text[start:end]`, or None."""
    body_start = text.index("{", start, end) + 1
    body_end = text.rindex("}", start, end)
    inner = text[body_start:body_end]
    for header, ts, te in blocks(inner):
        if header != "technique":
            continue
        scheme = re.search(r"^\s*scheme\s+(\S+)", strip_comments(inner[ts:te]), re.M)
        if scheme and scheme.group(1) == "glow":
            return body_start + ts
    return None


def generate(target, stock_dir, cr_dir, programs):
    stock_path = stock_dir / target["stock"]
    cr_path = cr_dir / target["cr"]
    stock = load(stock_path)
    cr = load(cr_path)
    pass_re = re.compile(r"\b" + target["pass_from"] + r"(\w+)")

    # en-* and og-* techniques per stock material, retargeted.
    additions = {}
    used_passes = set()
    for stock_material, cr_material in target["materials"].items():
        s, e = find_block(cr, "material " + cr_material)
        techniques = []
        for technique in profile_techniques(cr[s:e]):
            technique = re.sub(r"//[^\n]*\n", "", technique)
            for pattern, replacement in IBL_FRAGMENTS:
                technique = pattern.sub(replacement, technique)
            if not target.get("keep_ibl"):
                technique = drop_ibl_units(technique)
            else:
                technique = add_team_unit(technique)
            if target.get("pbr_orm"):
                technique = add_pbr_orm_support(technique)
            used_passes.update(m.group(0) for m in pass_re.finditer(technique))
            technique = pass_re.sub(target["pass_to"] + r"\1", technique)
            techniques.append(technique)
        if not techniques:
            raise ValueError(f"{cr_path.name}: material {cr_material} has no en-*/og-* techniques")
        additions[stock_material] = techniques

    # The abstract passes those techniques use, renamed.
    passes = []
    for name in sorted(used_passes):
        s, e = find_block(cr, "abstract pass " + name)
        block = re.sub(r"//[^\n]*\n", "", cr[s:e])
        for pattern, replacement in IBL_FRAGMENTS:
            block = pattern.sub(replacement, block)
        # The OSE PSSM v2 shaders compare depth by hand through an ordinary
        # SamplerState, so CR's hardware-comparison sampler state is dropped.
        block = re.sub(r"^[ \t]*compare_(?:test|func)\b[^\n]*\n", "", block, flags=re.M)
        if target.get("default_emissive") and "OG" not in name:
            block = default_emissive(block)
        passes.append(pass_re.sub(target["pass_to"] + r"\1", block, count=1))

    out = stock.rstrip("\n") + "\n"
    # Insert en-* techniques before `scheme glow` (or at the end if absent),
    # last first so earlier offsets stay valid. Keeping `scheme glow` last
    # matches CR's CR_BZBase / CR_BZTerrainBase: when Enhanced scheme pruning
    # drops plain stock tiers, technique 0 stays an en-* diffuse pass instead
    # of `scheme glow` (whose unit 0 is EmissiveMap / black.dds, which the
    # engine's MapRadar terrain palette sampler reads from technique 0).
    spans = sorted(((find_block(out, "material " + m), m) for m in additions), reverse=True)
    for (s, e), material in spans:
        glow_at = glow_technique_offset(out, s, e)
        joined = "\n\n\t".join(t.strip("\n").lstrip() for t in additions[material])
        if glow_at is not None:
            insert = "\t// ---- OpenShim Enhanced (en-*) & Retro (og-*) techniques ----\n\n\t" + joined + "\n\n"
            out = out[:glow_at] + insert + out[glow_at:]
        else:
            close = out.rindex("}", s, e)
            insert = "\n\t// ---- OpenShim Enhanced (en-*) & Retro (og-*) techniques ----\n\n\t" + joined + "\n"
            out = out[:close] + insert + out[close:]
        if target.get("pbr_orm"):
            ns, ne = find_block(out, "material " + material)
            out = add_pbr_variables(out, ns, ne)
    first_material = min(s for (s, _), _ in spans)
    out = (out[:first_material]
           + "// ---- OpenShim Enhanced & Retro abstract passes ----\n\n"
           + "\n\n".join(passes) + "\n\n"
           + out[first_material:])

    header = (
        "// GENERATED by scripts/generate_stock_enhanced_base.py -- do not edit.\n"
        f"// Stock Redux {target['stock']} with the en-* and og-* techniques of Campaign\n"
        f"// Reimagined's {target['cr']}, retargeted to OpenShim OSE_* programs.\n"
        f"// Loaded only through the redirected `import * from \"{target['stock']}\"`.\n\n"
    )
    out = header + out

    # Validation: no CR program or pass survived, every program is ours or stock.
    code = strip_comments(out)
    leftovers = sorted(set(re.findall(r"\bCR_\w+", code)))
    if leftovers:
        raise ValueError(f"{target['out']}: CR names survived: {leftovers}")
    stock_programs = set(re.findall(r"_program_ref\s+(\S+)", strip_comments(stock)))
    for ref in sorted(set(re.findall(r"_program_ref\s+(\S+)", code))):
        if ref not in programs and ref not in stock_programs:
            raise ValueError(f"{target['out']}: undeclared program {ref}")
    for ref in sorted(set(re.findall(r"pass\s*:\s*(\w+)", code))):
        if not re.search(r"abstract pass\s+" + ref + r"\b", code):
            raise ValueError(f"{target['out']}: undefined pass {ref}")
    blocks(out)  # balanced
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--stock-dir", required=True, type=Path)
    parser.add_argument("--cr-dir", required=True, type=Path)
    parser.add_argument("--check", action="store_true", help="fail if the checked-in outputs differ")
    args = parser.parse_args()

    programs = declared_programs()
    stale = []
    for target in TARGETS:
        text = generate(target, args.stock_dir, args.cr_dir, programs)
        path = PAYLOAD / target["out"]
        if args.check:
            if not path.exists() or load(path) != text:
                stale.append(path.name)
        else:
            path.write_bytes(text.replace("\n", "\r\n").encode("latin-1"))
            print(f"wrote {path.relative_to(REPO)} ({text.count(chr(10))} lines)")
    if stale:
        print("stale: " + ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
