"""Modular Track Manager diff/merge helpers for F1CE Content Manager.

Single Source of Truth rule:
  - No custom track inside a managed Season Pack ships its own offline.wad/entities.bin or update.wad/entities.bin.
  - Track metadata (names, laps, minimap float32 coordinates, etc.) is merged into DATABASE/entities.json (tracks
    section only) and compiled into DATABASE/offline.wad/entities.bin, preserving 100% of drivers, teams, cars,
    countries, and all other track slots.
  - Track assets (.tbf, .sg, .pvs, .bcam, .crowd, .fkt, .gtf) are isolated under TRACKS/<slot_folder>/.
"""
from __future__ import annotations

import copy
import json
import shutil
import struct
import tempfile
import zipfile
from pathlib import Path
from typing import Any

import entities
import wad

TRACKS_SECTION_IDX = entities.SECTION_NAMES.index('tracks')


def _u32_to_f32_exact(w: int) -> float:
    """Decode big-endian IEEE-754 float32 to Python float without 6-decimal rounding."""
    return struct.unpack('>f', struct.pack('>I', w & 0xFFFFFFFF))[0]


def _f32_to_u32(v: float) -> int:
    return struct.unpack('>I', struct.pack('>f', float(v)))[0]


def _covered_word_indices(sec_tracks) -> set[int]:
    covered = {0, 1} | set(sec_tracks.string_fields)
    for idx, spec in entities.TRACK_FIELDS.items():
        if isinstance(spec, tuple):
            cnt = spec[2] if len(spec) > 2 else 1
            for j in range(cnt):
                covered.add(idx + j)
        else:
            covered.add(idx)
    return covered


def _record_strings(sec, rec) -> dict[int, str | None]:
    out = {}
    for i in sec.string_fields:
        w = rec.words[i]
        out[i] = None if w == 0xFFFFFFFF else entities.decode_text(rec.starts[w])
    return out


def find_mod_entities_bin(mod_dir: Path) -> list[Path]:
    """Find any entities.bin inside offline.wad/ or update.wad/ markers of a folder."""
    found = []
    for p in sorted(mod_dir.rglob('entities.bin')):
        if not p.is_file():
            continue
        parts_low = [c.lower() for c in p.relative_to(mod_dir).parts[:-1]]
        if any(c in ('offline.wad', 'update.wad') for c in parts_low):
            found.append(p)
    return found


def find_stray_entities_bins(pack: Path) -> list[str]:
    """Return pack-relative paths of any entities.bin inside a .wad marker OUTSIDE DATABASE/."""
    pack = Path(pack)
    stray = []
    for p in find_mod_entities_bin(pack):
        rel = p.relative_to(pack).as_posix()
        if not rel.lower().startswith('database/'):
            stray.append(rel)
    return stray


def diff_track_entities(stock_bin: bytes, mod_bin: bytes) -> dict[str, dict[str, Any]]:
    """Compare stock entities.bin vs mod entities.bin and extract ONLY changed track records."""
    stock_secs = entities.parse(stock_bin)
    mod_secs = entities.parse(mod_bin)

    s_tracks = stock_secs[TRACKS_SECTION_IDX]
    m_tracks = mod_secs[TRACKS_SECTION_IDX]

    stock_by_id = {r.id: r for r in s_tracks.records}
    hash_maps = {
        'c': entities._id_map(mod_secs, 'countries'),
        'd': entities._id_map(mod_secs, 'drivers'),
        't': entities._id_map(mod_secs, 'teams'),
    }
    covered = _covered_word_indices(m_tracks)

    diffs: dict[str, dict[str, Any]] = {}
    for m_rec in m_tracks.records:
        s_rec = stock_by_id.get(m_rec.id)
        if s_rec is None:
            continue

        patch: dict[str, Any] = {}
        raw_words: dict[str, str] = {}

        s_str = _record_strings(s_tracks, s_rec)
        m_str = _record_strings(m_tracks, m_rec)
        for i in m_tracks.string_fields:
            fname = entities.field_name('tracks', i)
            if fname in ('id', 'key'):
                continue
            if m_str[i] != s_str[i]:
                patch[fname] = m_str[i]

        for i, spec in entities.TRACK_FIELDS.items():
            if not isinstance(spec, tuple):
                continue
            kind, fname = spec[0], spec[1]
            cnt = spec[2] if len(spec) > 2 else 1
            s_slice = s_rec.words[i:i + cnt]
            m_slice = m_rec.words[i:i + cnt]
            if s_slice == m_slice:
                continue
            if kind in hash_maps:
                v = m_slice[0]
                patch[fname] = hash_maps[kind].get(v, f'#{v:08x}')
            elif kind == 'f':
                vals = [_u32_to_f32_exact(w) for w in m_slice]
                patch[fname] = vals[0] if cnt == 1 else vals
            else:
                vals = [w - (1 << 32) if w & 0x80000000 else w for w in m_slice]
                patch[fname] = vals[0] if cnt == 1 else vals

        for idx in range(len(m_rec.words)):
            if idx in covered:
                continue
            if m_rec.words[idx] != s_rec.words[idx]:
                raw_words[str(idx)] = f'0x{m_rec.words[idx]:08x}'

        if patch or raw_words:
            diffs[m_rec.id] = {'entity_patch': patch, 'raw_words': raw_words}

    return diffs


def _slot_folder_from_row(row: dict[str, Any], slot_id: str) -> str:
    raw = (row.get('folder') or slot_id).replace('\\', '/').strip('/')
    return raw.split('/')[-1].lower()


def extract_legacy_track_manifest(
    mod_dir: Path,
    stock_bin: bytes,
    *,
    mod_id: str | None = None,
    name: str | None = None,
    version: str = 'legacy',
    author: str = '',
) -> dict[str, Any]:
    """Generate a v1 track.json manifest from a legacy track mod folder."""
    ent_files = find_mod_entities_bin(mod_dir)
    offline_ent = next(
        (p for p in ent_files if 'offline.wad' in [c.lower() for c in p.parts]),
        ent_files[0] if ent_files else None,
    )
    if offline_ent is None:
        raise ValueError(f'no track.json and no offline.wad/entities.bin found in {mod_dir.name}')

    diffs = diff_track_entities(stock_bin, offline_ent.read_bytes())
    if len(diffs) != 1:
        raise ValueError(f'expected 1 modified track slot in {mod_dir.name}, found {list(diffs.keys())}')

    slot_id, diff = next(iter(diffs.items()))
    stock_tracks = entities.export(entities.parse(stock_bin))['tracks']
    stock_row = next(r for r in stock_tracks if r['id'] == slot_id)
    slot_folder = _slot_folder_from_row(stock_row, slot_id)

    return {
        'format_version': 1,
        'id': mod_id or mod_dir.name,
        'name': name or diff['entity_patch'].get('circuit_name') or mod_dir.name,
        'version': version,
        'author': author,
        'slot': slot_id,
        'slot_folder': slot_folder,
        'entity_patch': diff['entity_patch'],
        'raw_words': diff['raw_words'],
    }


def apply_track_patch_to_json(
    entities_json: dict[str, Any],
    slot_id: str,
    entity_patch: dict[str, Any],
) -> tuple[dict[str, Any], dict[str, Any]]:
    """Merge entity_patch into entities_json['tracks'] for slot_id ONLY.

    Returns (updated_entities_json, previous_track_row_snapshot).
    """
    updated = copy.deepcopy(entities_json)
    tracks = updated.get('tracks', [])
    for idx, row in enumerate(tracks):
        if row.get('id') == slot_id:
            snapshot = copy.deepcopy(row)
            merged_row = dict(row)
            for k, v in entity_patch.items():
                if k in ('id', 'key'):
                    continue
                merged_row[k] = copy.deepcopy(v)
            tracks[idx] = merged_row
            return updated, snapshot
    raise KeyError(f"track slot '{slot_id}' not found in DATABASE/entities.json")


def apply_track_patch_to_bin(
    base_bin: bytes,
    slot_id: str,
    entity_patch: dict[str, Any],
    raw_words: dict[str, str] | None = None,
) -> bytes:
    """Apply a track-only patch directly to an entities.bin (bit-exact IEEE-754 float32).

    Preserves 100% of drivers, teams, cars, countries, and all other tracks byte-for-byte.
    """
    sections = entities.parse(base_bin)
    sec = sections[TRACKS_SECTION_IDX]
    rec = next((r for r in sec.records if r.id == slot_id), None)
    if rec is None:
        raise KeyError(f"track slot '{slot_id}' not found in entities.bin")

    hash_maps = {
        'c': ('country', entities._id_map(sections, 'countries')),
        'd': ('driver', entities._id_map(sections, 'drivers')),
        't': ('team', entities._id_map(sections, 'teams')),
    }

    cur_strings = {i: (None if rec.words[i] == 0xFFFFFFFF else rec.starts[rec.words[i]]) for i in sec.string_fields}
    new_strings = dict(cur_strings)
    for i in sec.string_fields:
        fname = entities.field_name('tracks', i)
        if fname in entity_patch and fname not in ('id', 'key'):
            v = entity_patch[fname]
            new_strings[i] = None if v is None else entities.encode_text(v)

    if new_strings != cur_strings:
        pool = bytearray(rec.starts[0] + b'\0')
        starts = {0: rec.starts[0]}
        nstr = 1
        for i in sec.string_fields:
            v = new_strings[i]
            if v is None:
                rec.words[i] = 0xFFFFFFFF
            else:
                rec.words[i] = len(pool)
                starts[len(pool)] = v
                pool += v + b'\0'
                nstr += 1
        rec.pool, rec.nstrings, rec.starts = bytes(pool), nstr, starts

    for i, spec in entities.TRACK_FIELDS.items():
        if not isinstance(spec, tuple):
            continue
        kind, fname = spec[0], spec[1]
        cnt = spec[2] if len(spec) > 2 else 1
        if fname not in entity_patch or entity_patch[fname] is None:
            continue
        v = entity_patch[fname]
        if kind in hash_maps:
            label, hmap = hash_maps[kind]
            nw = entities.name_hash(v)
            if nw not in hmap and not str(v).startswith('#'):
                raise ValueError(f"{rec.id}: {fname} '{v}' is not a valid {label}")
            rec.words[i] = nw
        elif kind == 'f':
            vals = [v] if cnt == 1 else list(v)[:cnt]
            for j, fv in enumerate(vals):
                rec.words[i + j] = _f32_to_u32(float(fv))
        else:
            vals = [v] if cnt == 1 else list(v)[:cnt]
            for j, iv in enumerate(vals):
                rec.words[i + j] = int(iv) & 0xFFFFFFFF

    for idx_str, hex_val in (raw_words or {}).items():
        rec.words[int(idx_str)] = int(hex_val, 16) & 0xFFFFFFFF

    return entities.build(sections)


def _unwrap_mod_root(root: Path) -> Path:
    """If an extracted ZIP has a single top-level folder (and no root files), step into it."""
    entries = [p for p in root.iterdir() if p.name != '__MACOSX']
    if len(entries) == 1 and entries[0].is_dir():
        return entries[0]
    return root


def _track_dir(pack: Path, slot_folder: str) -> Path:
    """pack/TRACKS/<slot_folder>. The name comes from a downloaded track.json or a shared pack's TRACKS/tracks.json and
    the folder is deleted on import and revert: only one plain folder name is accepted."""
    name = str(slot_folder or '')
    if not name or name in ('.', '..') or any(c in name for c in '/\\:') or Path(name).name != name:
        raise ValueError(f"invalid track slot folder '{slot_folder}'")
    return pack / 'TRACKS' / name


def _copy_track_assets(mod_root: Path, pack: Path, slot_folder: str) -> tuple[list[str], list[str]]:
    """Copy non-entities.bin track assets into pack/TRACKS/<slot_folder>/."""
    dst_base = _track_dir(pack, slot_folder)
    if dst_base.exists():
        shutil.rmtree(dst_base)
    installed: list[str] = []
    stripped: list[str] = []
    for p in sorted(mod_root.rglob('*')):
        if not p.is_file():
            continue
        rel = p.relative_to(mod_root).as_posix()
        parts = rel.split('/')
        parts_low = [c.lower() for c in parts]
        if parts_low[-1] == 'entities.bin' and any(c in ('offline.wad', 'update.wad') for c in parts_low[:-1]):
            stripped.append(rel)
            continue
        marker_idx = next((i for i, c in enumerate(parts_low[:-1]) if c.endswith('.wad') or c == 'usrdir'), None)
        if marker_idx is None:
            continue
        sub_rel = '/'.join(parts[marker_idx:])
        dst = dst_base / sub_rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(p, dst)
        installed.append(dst.relative_to(pack).as_posix())
    return installed, stripped


TRACKS_META_REL = Path('TRACKS') / 'tracks.json'


def load_tracks_state(pack: Path) -> dict[str, Any]:
    """Load TRACKS/tracks.json (falls back to legacy template.json['tracks'] if present)."""
    pack = Path(pack)
    p = pack / TRACKS_META_REL
    if p.exists():
        return json.loads(p.read_text(encoding='utf-8'))
    tmpl = pack / 'template.json'
    if tmpl.exists():
        m = json.loads(tmpl.read_text(encoding='utf-8'))
        if m.get('tracks'):
            return {'tracks': m['tracks']}
    return {'tracks': {}}


def save_tracks_state(pack: Path, state: dict[str, Any]) -> None:
    pack = Path(pack)
    p = pack / TRACKS_META_REL
    if not state.get('tracks'):
        if p.exists():
            p.unlink()
        if p.parent.exists() and not any(p.parent.iterdir()):
            p.parent.rmdir()
        return
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps(state, ensure_ascii=False, indent=1), encoding='utf-8', newline='\n')


def import_track(pack: Path, src: Path, stock_usrdir: Path) -> dict[str, Any]:
    """Import a custom track (folder or .zip; native track.json or legacy mod) into a season pack.

    Updates:
      - TRACKS/<slot_folder>/ (track assets only, no entities.bin)
      - TRACKS/tracks.json (metadata + stock snapshot for Revert to Stock)
      - DATABASE/entities.json (tracks[slot] only)
      - DATABASE/offline.wad/entities.bin (bit-exact track merge preserving all other sections)
    """
    pack, src, stock_usrdir = Path(pack), Path(src), Path(stock_usrdir)
    if not src.exists():
        raise FileNotFoundError(f'track source not found: {src}')
    stock_bin = wad.Wad(stock_usrdir / 'offline.wad').get('entities.bin')

    tmp_ctx = tempfile.TemporaryDirectory(prefix='f1ce_track_import_') if src.is_file() else None
    try:
        if tmp_ctx is not None:
            if not zipfile.is_zipfile(src):
                raise ValueError(f'{src.name}: expected a track folder or .zip archive')
            with zipfile.ZipFile(src) as z:
                z.extractall(tmp_ctx.name)
            mod_root = _unwrap_mod_root(Path(tmp_ctx.name))
            default_id = src.stem
        else:
            mod_root = src
            default_id = src.name

        track_json_path = mod_root / 'track.json'
        if track_json_path.exists():
            tmeta = json.loads(track_json_path.read_text(encoding='utf-8'))
            slot_id = tmeta['slot']
            stock_tracks = entities.export(entities.parse(stock_bin))['tracks']
            stock_row = next((r for r in stock_tracks if r['id'] == slot_id), None)
            if stock_row is None:
                raise ValueError(f"unknown track slot '{slot_id}' in track.json")
            slot_folder = (tmeta.get('slot_folder') or _slot_folder_from_row(stock_row, slot_id)).lower()
            entity_patch = tmeta.get('entity_patch') or {}
            raw_words = tmeta.get('raw_words') or {}
            source_kind = 'track.json'
        else:
            tmeta = extract_legacy_track_manifest(mod_root, stock_bin, mod_id=default_id)
            slot_id = tmeta['slot']
            slot_folder = tmeta['slot_folder']
            entity_patch = tmeta['entity_patch']
            raw_words = tmeta.get('raw_words') or {}
            source_kind = 'legacy'

        installed, stripped = _copy_track_assets(mod_root, pack, slot_folder)
        if not installed:
            raise ValueError(f'{src.name}: no track files (.wad or USRDIR) found to import')

        state = load_tracks_state(pack)
        tracks_meta = state.setdefault('tracks', {})

        db_json_path = pack / 'DATABASE' / 'entities.json'
        db_bin_path = pack / 'DATABASE' / 'offline.wad' / 'entities.bin'
        had_db_before = db_json_path.exists() or db_bin_path.exists()
        if not had_db_before and 'bootstrapped_db' not in state:
            state['bootstrapped_db'] = True

        base_bin = db_bin_path.read_bytes() if db_bin_path.exists() else stock_bin
        if db_json_path.exists():
            cur_json = json.loads(db_json_path.read_text(encoding='utf-8'))
        else:
            cur_json = entities.export(entities.parse(base_bin))

        # Preserve original stock snapshot if replacing an already-custom slot
        existing_entry = tracks_meta.get(slot_id)
        updated_json, prev_snapshot = apply_track_patch_to_json(cur_json, slot_id, entity_patch)
        stock_snapshot = (existing_entry or {}).get('stock_entity') or prev_snapshot

        merged_bin = apply_track_patch_to_bin(base_bin, slot_id, entity_patch, raw_words)

        db_json_path.parent.mkdir(parents=True, exist_ok=True)
        db_json_path.write_text(json.dumps(updated_json, ensure_ascii=False, indent=1), encoding='utf-8', newline='\n')
        db_bin_path.parent.mkdir(parents=True, exist_ok=True)
        db_bin_path.write_bytes(merged_bin)

        tracks_meta[slot_id] = {
            'id': tmeta.get('id') or default_id,
            'name': tmeta.get('name') or entity_patch.get('circuit_name') or default_id,
            'version': str(tmeta.get('version') or ''),
            'author': str(tmeta.get('author') or ''),
            'slot_folder': slot_folder,
            'files': installed,
            'raw_words': raw_words,
            'stock_entity': stock_snapshot,
        }
        save_tracks_state(pack, state)

        return {
            'slot': slot_id,
            'slot_folder': slot_folder,
            'name': tracks_meta[slot_id]['name'],
            'source': source_kind,
            'installed_count': len(installed),
            'stripped': stripped,
            'tracks_meta': tracks_meta,
            'stray_entities': find_stray_entities_bins(pack),
        }
    finally:
        if tmp_ctx is not None:
            tmp_ctx.cleanup()


def revert_track(pack: Path, slot_id: str, stock_usrdir: Path) -> dict[str, Any]:
    """Revert a custom track slot back to stock, preserving drivers, teams, cars, and other tracks."""
    pack, stock_usrdir = Path(pack), Path(stock_usrdir)
    stock_bin = wad.Wad(stock_usrdir / 'offline.wad').get('entities.bin')
    stock_tracks = {r['id']: r for r in entities.export(entities.parse(stock_bin))['tracks']}
    if slot_id not in stock_tracks:
        raise ValueError(f"unknown track slot '{slot_id}'")

    state = load_tracks_state(pack)
    tracks_meta = state.setdefault('tracks', {})
    entry = tracks_meta.pop(slot_id, None)

    slot_folder = (entry or {}).get('slot_folder') or _slot_folder_from_row(stock_tracks[slot_id], slot_id)
    slot_dir = _track_dir(pack, slot_folder)
    if slot_dir.exists():
        shutil.rmtree(slot_dir)

    restore_row = (entry or {}).get('stock_entity') or stock_tracks[slot_id]

    db_json_path = pack / 'DATABASE' / 'entities.json'
    db_bin_path = pack / 'DATABASE' / 'offline.wad' / 'entities.bin'

    updated_json = None
    if db_json_path.exists():
        cur_json = json.loads(db_json_path.read_text(encoding='utf-8'))
        updated_json, _ = apply_track_patch_to_json(cur_json, slot_id, restore_row)
        db_json_path.write_text(
            json.dumps(updated_json, ensure_ascii=False, indent=1), encoding='utf-8', newline='\n'
        )
    if db_bin_path.exists():
        cur_secs = entities.parse(db_bin_path.read_bytes())
        stk_secs = entities.parse(stock_bin)
        stk_rec = next(r for r in stk_secs[TRACKS_SECTION_IDX].records if r.id == slot_id)
        for idx, r in enumerate(cur_secs[TRACKS_SECTION_IDX].records):
            if r.id == slot_id:
                cur_secs[TRACKS_SECTION_IDX].records[idx] = stk_rec
                break
        db_bin_path.write_bytes(entities.build(cur_secs))

    if state.get('bootstrapped_db') and not tracks_meta:
        # Asset-only pack that had no DATABASE/ before Track Manager imported a track: remove the two files the
        # import created, only while they hold nothing but stock data (anything edited since stays), and nothing else
        if updated_json is None or updated_json == entities.export(entities.parse(stock_bin)):
            for p in (db_json_path, db_bin_path):
                if p.exists():
                    p.unlink()
            for d in (db_bin_path.parent, db_json_path.parent):
                if d.exists() and not any(d.iterdir()):
                    d.rmdir()
        state.pop('bootstrapped_db', None)

    save_tracks_state(pack, state)

    return {
        'slot': slot_id,
        'slot_folder': slot_folder,
        'tracks_meta': tracks_meta,
        'stray_entities': find_stray_entities_bins(pack),
    }
