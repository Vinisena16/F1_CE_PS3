"""Season pack audio: the game's music and its replacements.

  python -I tools/audio.py info <file.mp3> ...                 format and length of MP3s (frame scan, no decoding)
  python -I tools/audio.py convert <any audio file> <out.mp3>  into the game's format (48 kHz MPEG-1 layer III)
  python -I tools/audio.py fix <MODS/pack>                     what build does: converts the pack's music files that
                                                               are not in the game's format yet

The game's music is loose MP3 files (USRDIR/audio/): a pack replaces one with AUDIO/MUSIC/USRDIR/audio/<file>.mp3
(runtime/mods.cpp serves it in place of the original; only replaced files are in the pack). Tested 2026-12-13 with
the output dumped (F1CE_AUDIO_WAV): any length and bitrate plays and loops as a whole file, but the game's decoder
plays every file at 48 kHz (a 44.1 kHz file is 9 % fast and high), so everything is converted to 48 kHz.
The menus only open the stereo files (*2_0.mp3; the *5_1.mp3 ones are for a 5.1 sound output, never asked for).

Decoding (MP3, WAV, FLAC, OGG Vorbis) and the preview player: miniaudio; encoding: LAME (lameenc). Both are Python
wheels; the Content Manager ships them in cm_tools/_vendor (tools/cm_bundle.py), else they must be installed
(pip install miniaudio lameenc).
"""
import os
import sys
from pathlib import Path

VENDOR = Path(__file__).resolve().parent / '_vendor'
if VENDOR.is_dir() and str(VENDOR) not in sys.path:
    sys.path.insert(0, str(VENDOR))

RATE = 48000
KBPS = 192
MUSIC_DIR = 'AUDIO/MUSIC/USRDIR/audio'     # pack-relative: the marker folder of the game's audio/ folder
SOURCES = ('.wav', '.flac', '.ogg', '.mp3')

# (file under USRDIR/audio, label, where the game plays it)
MUSIC = [
    ('frontend22_0.mp3', 'Menu music 1', 'Start screen and main menu (the first music after the intro).'),
    ('frontend2_0.mp3', 'Menu music 2', 'Deeper menu screens: the menus switch between music 1 and 2.'),
    ('garage2_0.mp3', 'Garage music', 'Not heard in the tests yet (never opened in Quick Race / Time Trial runs).'),
    ('studioliverpool2_0.mp3', 'Studio logo', 'The jingle of the studio logo in the intro.'),
]
# the podium anthems: the game looks them up by the country's name (EBOOT table at 0x72E8E8)
ANTHEMS = [('Australia', 'aus'), ('Britain', 'uk'), ('Canada', 'can'), ('Japan', 'jpn'), ('Austria', 'austria'),
           ('Brazil', 'bra'), ('Colombia', 'col'), ('Netherlands', 'ndl'), ('Germany', 'ger'), ('Finland', 'fin'),
           ('France', 'frn'), ('Italy', 'itr'), ('Portugal', 'por'), ('Spain', 'spn'), ('USA', 'usa'),
           ('Belgium', 'bel'), ('Turkey', 'tur'), ('China', 'chi'), ('Europe', 'eur')]
MUSIC += [(f'music/atm_{code}.mp3', f'Anthem: {country}', 'Played on the podium.') for country, code in ANTHEMS]

_BITRATES = {3: [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320],        # MPEG-1 layer III
             2: [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160]}             # MPEG-2 / 2.5
_RATES = {3: [44100, 48000, 32000], 2: [22050, 24000, 16000], 0: [11025, 12000, 8000]}


def info(path):
    """{'rate', 'mpeg1', 'kbps' (min, max), 'channels', 'secs', 'ok'} of an MP3 from its frame headers,
    or None when it is not one. ok: the game plays it as it is."""
    d = Path(path).read_bytes()
    i = 0
    if d[:3] == b'ID3':
        i = 10 + ((d[6] << 21) | (d[7] << 14) | (d[8] << 7) | d[9])
    frames = samples = 0
    rate = None
    kbps = set()
    mpeg1 = True
    channels = 2
    while i + 4 <= len(d):
        if not (d[i] == 0xFF and d[i + 1] & 0xE0 == 0xE0):
            if frames:
                break       # ID3v1 / APE tail
            i += 1          # junk before the first frame
            continue
        ver, layer = (d[i + 1] >> 3) & 3, (d[i + 1] >> 1) & 3
        bri, sri = d[i + 2] >> 4, (d[i + 2] >> 2) & 3
        if ver == 1 or layer != 1 or bri in (0, 15) or sri == 3:     # (layer I / II: not music of this game)
            if frames:
                break
            i += 1
            continue
        br = _BITRATES[3 if ver == 3 else 2][bri]
        sr = _RATES[ver][sri]
        size = (144 if ver == 3 else 72) * br * 1000 // sr + ((d[i + 2] >> 1) & 1)
        if not frames and not (i + size + 2 <= len(d) and d[i + size] == 0xFF and d[i + size + 1] & 0xE0 == 0xE0):
            i += 1          # a sync pattern in other data, not followed by a second frame
            continue
        rate = rate or sr
        mpeg1 &= ver == 3
        if d[i + 3] >> 6 == 3:
            channels = 1
        kbps.add(br)
        i += size
        frames += 1
        samples += 1152 if ver == 3 else 576
    if frames < 8:          # (a few chained sync patterns in other data: not music)
        return None
    return {'rate': rate, 'mpeg1': mpeg1, 'kbps': [min(kbps), max(kbps)], 'channels': channels,
            'secs': round(samples / rate, 1), 'ok': mpeg1 and rate == RATE}


def _modules():
    try:
        import lameenc
        import miniaudio
    except ImportError as e:
        raise RuntimeError(f'audio conversion needs the Python modules miniaudio and lameenc ({e.name} is missing): '
                           f'pip install miniaudio lameenc') from None
    return miniaudio, lameenc


def convert(src, dst, kbps=KBPS, channels=2):
    """Any MP3 / WAV / FLAC / OGG file as a 48 kHz MP3 at dst (stereo; channels=1: mono, the commentary's); returns
    its length in seconds."""
    miniaudio, lameenc = _modules()
    try:
        # (the file's bytes: decode_file passes the path as ANSI bytes on Windows)
        sound = miniaudio.decode(Path(src).read_bytes(), miniaudio.SampleFormat.SIGNED16, channels, RATE)
    except miniaudio.DecodeError:
        raise RuntimeError(f'{Path(src).name}: not an audio file this can read (MP3, WAV, FLAC or OGG Vorbis)') from None
    enc = lameenc.Encoder()
    enc.set_bit_rate(kbps)
    enc.set_in_sample_rate(RATE)
    enc.set_channels(channels)
    enc.set_quality(2)
    data = enc.encode(sound.samples.tobytes()) + enc.flush()
    dst = Path(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp = dst.with_name(dst.name + '.part')
    tmp.write_bytes(data)
    tmp.replace(dst)
    return round(sound.num_frames / RATE, 1)


def music_files(pack):
    """{game file (USRDIR/audio-relative, lower case): the pack's file} of the music the pack replaces, any of
    SOURCES (an .mp3 wins over a file of another kind with the same name)."""
    root = Path(pack) / MUSIC_DIR
    out = {}
    known = {m[0].lower() for m in MUSIC}
    for f in sorted(root.rglob('*')) if root.is_dir() else []:
        if not f.is_file() or f.suffix.lower() not in SOURCES:
            continue
        rel = f.relative_to(root).with_suffix('.mp3').as_posix().lower()
        if rel in known and (rel not in out or f.suffix.lower() == '.mp3'):
            out[rel] = f
    return out


def fix(pack):
    """Converts the pack's music into the game's format: an .mp3 that is not 48 kHz MPEG-1 layer III is converted in
    place, a .wav / .flac / .ogg (dropped into AUDIO/MUSIC by hand) becomes the .mp3 of its name (the source file is
    left there: the game never opens it). Returns the number of files converted."""
    n = 0
    root = Path(pack) / MUSIC_DIR
    for rel, f in music_files(pack).items():
        mp3 = root / rel
        if f.suffix.lower() == '.mp3':
            i = info(f)
            if i and i['ok']:
                continue
            what = 'not an MP3' if not i else f'{i["rate"]} Hz' + ('' if i['mpeg1'] else ' MPEG-2')
        else:
            what = f.suffix.lower()
        secs = convert(f, mp3 if f.suffix.lower() != '.mp3' else f)
        print(f'{MUSIC_DIR}/{rel}: converted to 48 kHz ({what}, {secs:.0f} s)')
        n += 1
    return n


# ---------------------------------------------------------------------- commentary
# USRDIR/audio/com/<lang>06.wad (+ com_ts/ts_<lang>06.*, a smaller set) holds the clips back to back (48 kHz mono
# 96 kbps MP3, 2 KB aligned); .idx: u32 count, then per clip id {i32 offset (-1: none in this language), u32 size};
# .bin: the speech events (decoded 2026-12-13): u32 events (2283), u32 items, u32 ?, then per event u16 4 x count,
# u16 (flags << 14 | first item, 1-based), then the items, 8 bytes each: u16 0, u16 1 (else 0 / 9), u16 clip id, u16 0.
# An event is one line to say; the game picks one of its clips. The events with 22 clips have one per driver (the
# k-th for the k-th driver of the game's sound order, DRIVER_SOUNDS; runtime/lineup.cpp maps a pack's drivers onto it
# by their database id), those with 11 one per team (TEAM_SOUNDS), those with 19 one per track (TRACK_SOUNDS): 191
# lines about each driver, 18 about each team, 62 about each track (the weekend's introduction: "... Albert Park ...
# Australian Grand Prix", the corners in accident lines: "... casino" at Monaco; a track without its own recording
# shares a generic clip). The rest (2005 events) are the race, session and general lines. Clips can be shared by
# several events (CLIP uses). Missing clips (-1) are skipped: the Italian set has 93 of the drivers' lines missing.
# A pack's AUDIO/COMMENTARY/<file stem>/<clip id>.mp3 replaces a clip, a 0-byte one silences it (runtime/mods.cpp
# serves the .idx and the .wad with them).
COMMENTARY_DIR = 'AUDIO/COMMENTARY'
LANGUAGES = [('gbr06', 'English'), ('ita06', 'Italian'), ('fre06', 'French'), ('ger06', 'German'),
             ('esp06', 'Spanish'), ('por06', 'Portuguese'), ('fin06', 'Finnish')]
DRIVER_SOUNDS = ['falonso', 'gfisichella', 'kraikkonen', 'jmontoya', 'mschumacher', 'fmassa', 'jtrulli', 'rschumacher',
                 'mwebber', 'nrosberg', 'jbutton', 'rbarrichello', 'dcoulthard', 'cklien', 'nheidfeld', 'jvilleneuve',
                 'calbers', 'tmonteiro', 'vliuzzi', 'sspeed', 'tsato', 'yide']
TEAM_SOUNDS = ['Renault', 'McLaren', 'Ferrari', 'Toyota', 'Williams', 'Honda', 'RedBull', 'BMW', 'Midland',
               'ToroRosso', 'SuperAguri']
# the tracks' order in the commentary (entities.bin tracks ids), found 2026-12-13 by listening (Windows' recognizer):
# the database order but Shanghai at 16 ("welcome to the Chinese Grand Prix"); 15 has no recording of its own
# (Suzuka: the generic clips)
TRACK_SOUNDS = ['Bahrain', 'Sepang', 'Melbourne', 'Imola', 'Nurburgring', 'Barcelona', 'MonteCarlo', 'Silverstone',
                'Montreal', 'Indy', 'Magnycours', 'Hockenheim', 'Hungaroring', 'Istanbul', 'Monza', 'Suzuka', 'Shanghai',
                'Interlagos', 'Jerez']
KIND_SIZES = {'driver': 22, 'team': 11, 'track': 19}
CLIP_KBPS = 96


class Commentary:
    """One commentary set of the game (stem gbr06, ts_gbr06, ...)."""

    def __init__(self, usrdir, stem):
        import struct
        self.base = Path(usrdir) / 'audio' / ('com_ts' if stem.startswith('ts_') else 'com') / stem
        idx = self.base.with_suffix('.idx').read_bytes()
        self.clips = [struct.unpack_from('>iI', idx, 4 + 8 * c) for c in range(struct.unpack_from('>I', idx, 0)[0])]
        b = self.base.with_suffix('.bin').read_bytes()
        nev = struct.unpack_from('>I', b, 0)[0]
        items = 12 + 4 * nev
        self.events = []
        for e in range(nev):
            hi, lo = struct.unpack_from('>HH', b, 12 + 4 * e)
            first = (lo & 0x3FFF) - 1
            self.events.append([struct.unpack_from('>H', b, items + 8 * (first + k) + 4)[0] for k in range(hi // 4)])
        self.uses = {}
        for ev in self.events:
            for c in ev:
                self.uses[c] = self.uses.get(c, 0) + 1

    def clip(self, n):
        """The MP3 bytes of a clip id, or None (none in this language)."""
        if not 0 <= n < len(self.clips) or self.clips[n][0] < 0:
            return None
        with open(self.base.with_suffix('.wad'), 'rb') as f:
            f.seek(self.clips[n][0])
            return f.read(self.clips[n][1])

    def lines(self, kind, k):
        """The clip ids of the k-th driver ('driver', DRIVER_SOUNDS), team ('team', TEAM_SOUNDS) or track ('track',
        TRACK_SOUNDS), in event order."""
        count = KIND_SIZES[kind]
        return [ev[k] for ev in self.events if len(ev) == count]

    def other_events(self):
        """The events of no driver, team or track: [(event, clip ids)]."""
        return [(e, ev) for e, ev in enumerate(self.events) if ev and len(ev) not in KIND_SIZES.values()]


def commentary_files(pack, stem):
    """{clip id: the pack's file} of a commentary set (0 bytes: silenced)."""
    root = Path(pack) / COMMENTARY_DIR / stem
    out = {}
    for f in sorted(root.iterdir()) if root.is_dir() else []:
        if f.is_file() and f.stem.isdigit() and f.suffix.lower() in SOURCES:
            if int(f.stem) not in out or f.suffix.lower() == '.mp3':
                out[int(f.stem)] = f
    return out


def set_clip(pack, stem, clip, src):
    """Clip <clip> of a set replaced by the audio file src, silenced (src 'mute') or back to the game's ('revert')."""
    root = Path(pack) / COMMENTARY_DIR / stem
    for f in root.glob(f'{clip}.*') if root.is_dir() else []:
        f.unlink()
    if src == 'mute':
        root.mkdir(parents=True, exist_ok=True)
        (root / f'{clip}.mp3').write_bytes(b'')
    elif src != 'revert':
        convert(src, root / f'{clip}.mp3', CLIP_KBPS, 1)


def fix_commentary(pack):
    """The commentary clips of the pack not in the game's format (48 kHz mono MP3) converted; returns how many."""
    n = 0
    root = Path(pack) / COMMENTARY_DIR
    for d in sorted(root.iterdir()) if root.is_dir() else []:
        for clip, f in commentary_files(pack, d.name).items():
            if f.stat().st_size == 0:
                continue
            if f.suffix.lower() == '.mp3':
                i = info(f)
                if i and i['ok'] and i['channels'] == 1:
                    continue
            mp3 = f.with_suffix('.mp3')
            convert(f, mp3, CLIP_KBPS, 1)
            if f != mp3:
                f.unlink()      # (a source dropped there by hand, now the clip)
            print(f'{COMMENTARY_DIR}/{d.name}/{clip}.mp3: converted to 48 kHz mono')
            n += 1
    return n


# ---------------------------------------------------------------------- engines
# USRDIR/audio/grainengine/<set>/<name>_ps3.wad + .bin: a set of engine recordings and its table (format and export:
# tools/engine_sound.py). The game picks a car's two sets by its car id (ENGINE_CARS, from the table 0x5B674 fills).
# DATABASE/engines.json = {team: {"onboard": set, "outside": set}} (packs from before 2026-12-27: {team: a car}, which
# never changed the engine: the game does not use the engine number they were built into); build writes
# DATABASE/engines.txt ("<team> <onboard set> <outside set>"), read by runtime/lineup.cpp.
ENGINE_CARS = {   # car id: (onboard set, outside set)
    'Renault2006': ('renault_onboard', 'renault_external'), 'McLaren2006': ('mclaren_onboard', 'mclaren_external'),
    'Ferrari2006': ('ferrari_onboard', 'ferrari_external'), 'Toyota2006': ('toyota_onboard', 'toyota_external'),
    'Williams2006': ('williams_onboard', 'williams_external'), 'Honda2006': ('honda_onboard', 'honda_external'),
    'RedBull2006': ('ferrari_onboard', 'ferrari_external'), 'BMW2006': ('renault_onboard', 'renault_external'),
    'Midland2006': ('toyota_onboard', 'toyota_external'), 'ToroRosso2006': ('torrorosso_onboard', 'williams_external'),
    'SuperAguri2006': ('honda_onboard', 'honda_external'),
    'Lotus49c': ('t51_onboard',) * 2, 'Lotus72e': ('fw06_onboard',) * 2, 'CooperClimax': ('t51_onboard',) * 2,
    'Alfa158': ('alfa158_onboard',) * 2, 'RenaultRS01': ('rs01_onboard',) * 2, 'HondaRA272': ('ra272_onboard',) * 2,
    'WilliamsFW06': ('fw06_onboard',) * 2, 'WilliamsFW18': ('fw18_onboard',) * 2}
ENGINE_SETS = {s for pair in ENGINE_CARS.values() for s in pair}
ENGINES_JSON = 'DATABASE/engines.json'


def engine_sets(car):
    """{'onboard', 'outside'}: the game's sets of a car (its id, or a 2006 team's), None when not known."""
    pair = ENGINE_CARS.get(f'{car}2006') or ENGINE_CARS.get(car)
    return dict(zip(('onboard', 'outside'), pair)) if pair else None


def engine_choices(data):
    """engines.json as {team: {'onboard', 'outside'}}: only 2006 teams whose sets are not the game's own."""
    out = {}
    for team, v in (data or {}).items():
        own = engine_sets(team) if team in TEAM_SOUNDS else None
        if isinstance(v, str):
            v = engine_sets(v)
        if not own or not isinstance(v, dict):
            continue
        new = {k: v[k] if v.get(k) in ENGINE_SETS else own[k] for k in own}
        if new != own:
            out[team] = new
    return out


# The pack's own versions of the sets (the Content Manager's engine editor, launcher/cm/engine_set.cpp): what the editor
# opens again (AUDIO/ENGINES/<set>/engine.json + recordings/) and the files the game reads, under this USRDIR folder.
PACK_ENGINES = 'AUDIO/ENGINES/USRDIR'


def engine_wav(usrdir, folder, out, pack=None):
    """A set's whole recording (an onboard or external folder; the pack's version when it has one) as a 48 kHz mono
    WAV, for listening to it."""
    import wave
    for root in ([Path(pack) / PACK_ENGINES] if pack else []) + [Path(usrdir)]:
        src = next((root / 'audio' / 'grainengine' / folder).glob('*.wad'), None)
        if src:
            break
    else:
        raise ValueError(f'no engine recordings {folder} in the game folder')
    pcm = bytearray(src.read_bytes())
    pcm[0::2], pcm[1::2] = pcm[1::2], pcm[0::2]       # big-endian -> little-endian
    with wave.open(str(out), 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(bytes(pcm))
    return round(len(pcm) / 2 / RATE, 1)


def decode_mono(src, out):
    """Any MP3 / WAV / FLAC / OGG file as a 48 kHz mono 16-bit WAV; returns its length in samples. A WAV that is one
    already keeps every sample."""
    import wave
    miniaudio, _ = _modules()
    try:
        sound = miniaudio.decode(Path(src).read_bytes(), miniaudio.SampleFormat.SIGNED16, 1, RATE)
    except miniaudio.DecodeError:
        raise RuntimeError(f'{Path(src).name}: not an audio file this can read (MP3, WAV, FLAC or OGG Vorbis)') from None
    with wave.open(str(out), 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(sound.samples.tobytes())
    return sound.num_frames


class Player:
    """One preview at a time on the default sound output (the Content Manager's Play buttons); silent with
    SDL_AUDIO_DRIVER=dummy, as the game (tests)."""

    def __init__(self):
        self.device = None
        self.path = None

    def play(self, path, start=0.0):
        miniaudio, _ = _modules()
        self.stop()
        stream = miniaudio.stream_file(str(path), miniaudio.SampleFormat.SIGNED16, 2, RATE,
                                       seek_frame=int(start * RATE))
        next(stream)
        silent = os.environ.get('SDL_AUDIO_DRIVER') == 'dummy'
        self.device = miniaudio.PlaybackDevice(miniaudio.SampleFormat.SIGNED16, 2, RATE, app_name='F1CE Content Manager',
                                               backends=[miniaudio.Backend.NULL] if silent else None)
        self.device.start(stream)
        self.path = str(path)
        return {'path': self.path, 'secs': (info(path) or {}).get('secs', 0) if str(path).lower().endswith('.mp3') else 0}

    def stop(self):
        if self.device:
            self.device.close()
        self.device = self.path = None

    def playing(self):
        return self.path if self.device and self.device.running else None


def main(argv):
    if len(argv) >= 2 and argv[0] == 'info':
        for p in argv[1:]:
            print(p, info(p))
    elif len(argv) == 3 and argv[0] == 'convert':
        print(f'{argv[2]}: {convert(argv[1], argv[2])} s')
    elif len(argv) == 2 and argv[0] == 'fix':
        print(f'{fix(argv[1])} files converted')
    else:
        print(__doc__)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
