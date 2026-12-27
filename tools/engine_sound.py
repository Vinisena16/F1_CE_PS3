"""The game's engine recordings (USRDIR/audio/grainengine/<set>/<name>_ps3.wad + .bin): their format, and an export
to listen to and look at them outside the game.

  python tools/engine_sound.py export <USRDIR> <set> <out folder>

writes index.html (an offline page: every recording drawn and playable, and the way the game mixes them), recordings/
(one WAV each), whole_set.wav with label files for Audacity (File > Import > Labels), recordings.csv, settings.csv and
the original files.

Format (all big-endian; read from the game's code: loader 0x593E8, voices 0x5C274 / 0x5E91C, mixer 0x5CF28 / 0x5DD00;
checked on all 19 sets):
  .wad   48 kHz mono 16-bit PCM, the pieces back to back
  .bin   u32 5, 2, 0x4C; 19 floats (SETTINGS); u32 recordings in each of 5 layers (LAYERS)
         the recordings, 24 bytes each, by layer and rising revs: float place on the rev range (1 = the car's last up-shift,
         0x4C6280: car + 0x990, not its limiter: 18,300 of 18,698 rpm for the 2006 cars), u32
         blocks, u32 samples per block, float pitch, u32 first sample, u32 gears (bit 0 reverse, 1 neutral, 2 first, ..)
         2 groups of one-shot sounds (up-shift, down-shift), 100 bytes each: u32 count, 8 x {u32 samples - 1, float
         volume, u32 first sample}
A recording is a steady engine speed cut into blocks of the same whole number of turns. It never just loops: the voice
runs forwards to the end of a random block and backwards to the start of another, crossfading at each turn, so nothing
repeats regularly. Its speed is revs / native revs, pitch = 4096 / native revs (both as parts of that range). Between
two recordings of a layer the volume moves linearly with the revs. blocks x samples per block must stay below 0x80000.
"""
import base64
import csv
import json
import shutil
import struct
import sys
import wave
from pathlib import Path

RATE = 48000
LAYERS = [('on', 'On throttle', 'Volume follows the throttle.'),
          ('off', 'Off throttle', 'Lifting: takes over as the throttle closes.'),
          ('tc', 'Traction control', 'Mixed in while the driving aid cuts the power.'),
          ('near', 'Passing: coming closer', 'Outside sets only: very close to the camera at high revs, approaching.'),
          ('away', 'Passing: going away', 'Outside sets only: the same, after it has passed.')]
SHOTS = [('up', 'Up-shift', 'One picked at random at each gear up.'),
         ('down', 'Down-shift', 'One picked at random at each gear down.')]
SETTINGS = [('on_volume', 'Volume on throttle', ''), ('off_volume', 'Volume off throttle', ''),
            ('tc_volume', 'Traction control layer', 'how much of it replaces the other two'),
            ('unused_1', 'Not seen used', '0 in every set'), ('unused_2', 'Not seen used', '0 in every set'),
            ('up_volume', 'Up-shift volume', ''), ('down_volume', 'Down-shift volume', ''),
            ('volume_rise', 'Volume rise time', 's'), ('volume_fall', 'Volume fall time', 's'),
            ('throttle_open', 'Off to on throttle time', 's'), ('throttle_close', 'On to off throttle time', 's'),
            ('pass_time', 'Passing layers fade time', 's'), ('up_time', 'Up-shift time', 's'),
            ('down_time', 'Down-shift time', 's'), ('blip_rise', 'Down-shift: rev rise time', 's'),
            ('shift_fall', 'Shifts: rev fall time', 's'), ('wobble_depth', 'Rev wobble after an up-shift: depth', ''),
            ('wobble_step', 'Rev wobble: speed', ''), ('wobble_time', 'Rev wobble: time', 's')]
# Engine turns in most blocks of a set (some hold half or twice that): 16, the older classics 8. Measured 2026-12-27
# from the tones of the Ferrari, FW18 and Alfa sets; with it the recordings' revs at the end of the range are a round number in
# every onboard set (2006: 19300, Toro Rosso and FW18 16300, RS01 11000, RA272 10500, FW06 10000, Alfa 7000, T51 6500).
TURNS = {'alfa158_onboard': 8, 't51_onboard': 8, 'fw06_onboard': 8, 'rs01_onboard': 8, 'ra272_onboard': 8}


def files(usrdir, name):
    d = Path(usrdir) / 'audio' / 'grainengine' / name
    b = next(d.glob('*.bin'), None) if d.is_dir() else None
    if not b or not b.with_suffix('.wad').is_file():
        raise ValueError(f'no engine set {name} in {d.parent}')
    return b, b.with_suffix('.wad')


def parse(table):
    """{'settings': {name: value}, 'layers': [[recording]] x 5, 'shots': [[shot]] x 2} of a .bin's bytes."""
    if len(table) < 0x6C or struct.unpack_from('>3I', table) != (5, 2, 0x4C):
        raise ValueError('not an engine sound table')
    out = {'settings': dict(zip((s[0] for s in SETTINGS), struct.unpack_from('>19f', table, 12))), 'layers': [], 'shots': []}
    at = 0x6C
    for count in struct.unpack_from('>5I', table, 0x58):
        layer = []
        for _ in range(count):
            place, blocks, samples, pitch, start, gears = struct.unpack_from('>fIIfII', table, at)
            layer.append({'place': place, 'blocks': blocks, 'samples': samples, 'pitch': pitch, 'start': start,
                          'gears': gears, 'native': 4096 / pitch, 'length': blocks * samples})
            at += 24
        out['layers'].append(layer)
    for _ in range(2):
        shots = []
        for i in range(struct.unpack_from('>I', table, at)[0]):
            last, volume, start = struct.unpack_from('>IfI', table, at + 4 + 12 * i)
            shots.append({'start': start, 'length': last + 1, 'volume': volume})
        out['shots'].append(shots)
        at += 100
    if at != len(table):
        raise ValueError(f'engine sound table: {len(table)} bytes, {at} expected')
    return out


def top_rpm(name, data):
    """The revs of the recordings at the end of the rev range (the car's last up-shift)."""
    ratios = sorted(r['pitch'] / r['samples'] for layer in data['layers'] for r in layer)
    return TURNS.get(name, 16) * RATE * 60 / 4096 * ratios[len(ratios) // 2]


def write_wav(path, pcm):
    """pcm: 16-bit little-endian bytes."""
    with wave.open(str(path), 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(pcm)


def export(usrdir, name, out):
    bin_file, wad_file = files(usrdir, name)
    data = parse(bin_file.read_bytes())
    pcm = bytearray(wad_file.read_bytes())
    pcm[0::2], pcm[1::2] = pcm[1::2], pcm[0::2]
    pcm = bytes(pcm)
    rpm = top_rpm(name, data)
    out = Path(out)
    (out / 'recordings').mkdir(parents=True, exist_ok=True)
    (out / 'original').mkdir(exist_ok=True)
    rows, labels, blocks = [], [], []
    for (key, title, _), layer in zip(LAYERS, data['layers']):
        for i, r in enumerate(layer, 1):
            r['rpm'] = round(r['native'] * rpm)
            r['turns'] = round(r['rpm'] * r['samples'] / RATE / 60)
            r['file'] = f'{key}{"_throttle" if key in ("on", "off") else ""}_{i}_{r["rpm"]}rpm.wav'
            r['name'] = f'{title} {i}'
            rows.append([r['file'], title, r['rpm'], round(100 * r['native'], 1), round(100 * r['place'], 1),
                         r['blocks'], r['samples'], r['turns'], round(r['length'] / RATE, 3), r['start']])
            for b in range(r['blocks']):
                blocks.append((r['start'] + b * r['samples'], r['samples'], f'{b + 1}'))
            labels.append((r['start'], r['length'], r['file'][:-4]))
    for (key, title, _), shots in zip(SHOTS, data['shots']):
        for i, r in enumerate(shots, 1):
            r['file'], r['name'] = f'{key}shift_{i}.wav', f'{title} {i}'
            rows.append([r['file'], title, '', '', '', '', '', '', round(r['length'] / RATE, 3), r['start']])
            labels.append((r['start'], r['length'], r['file'][:-4]))
    for r in [r for group in data['layers'] + data['shots'] for r in group]:
        write_wav(out / 'recordings' / r['file'], pcm[2 * r['start']:2 * (r['start'] + r['length'])])
    write_wav(out / 'whole_set.wav', pcm)
    for fname, marks in (('audacity_labels_recordings.txt', labels), ('audacity_labels_blocks.txt', blocks)):
        text = ''.join(f'{s / RATE:.6f}\t{(s + n) / RATE:.6f}\t{t}\n' for s, n, t in sorted(marks))
        (out / fname).write_text(text, encoding='utf-8')
    with open(out / 'recordings.csv', 'w', newline='', encoding='utf-8') as f:
        csv.writer(f).writerows([['file', 'layer', 'recorded rpm', 'recorded % of range', 'loudest at % of range',
                                  'blocks', 'samples per block', 'turns per block', 'seconds', 'first sample']] + rows)
    with open(out / 'settings.csv', 'w', newline='', encoding='utf-8') as f:
        csv.writer(f).writerows([['setting', 'value', 'unit / note']] +
                                [[t, round(data['settings'][k], 4), u] for k, t, u in SETTINGS])
    for f in (bin_file, wad_file):
        shutil.copyfile(f, out / 'original' / f.name)
    page = Path(__file__).with_name('engine_sound.html').read_text(encoding='utf-8')
    info = {'set': name, 'file': bin_file.stem, 'rpm': round(rpm), 'layers': data['layers'],
            'shots': data['shots'], 'layer_names': LAYERS, 'shot_names': SHOTS,
            'settings': [[t, round(data['settings'][k], 4), u] for k, t, u in SETTINGS],
            'mix': data['settings']}
    page = page.replace('/*DATA*/null', json.dumps(info)).replace('/*PCM*/', base64.b64encode(pcm).decode('ascii'))
    (out / 'index.html').write_text(page, encoding='utf-8')
    return len(labels)


def main(argv):
    if len(argv) != 4 or argv[0] != 'export':
        print(__doc__)
        return 1
    print(f'{argv[2]}: {export(*argv[1:])} sounds -> {argv[3]}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
