"""Run local A/B pairs or summarize recorded receiver output. No TV control."""
import argparse
import csv
import hashlib
from pathlib import Path
import statistics as stats
import subprocess

PAIRS = 6
FRAMES = 180
WARMUP = 30
# SHA-256 of the ordered buffers copied by the direct-submit callback.
FIXTURES = {
    '55da3288b818f8ae2b245266d87d807c45810cdbeb0020b2c01b1fdbf089b398':
        '16a7924f692f003896f94ab24e2e6973cd23a443fcf306119be2d75355ed4415',
    'fa9b86a7881bc1ed7bc5d5a677072d19e14cf31325967a54fb58f9d9bd9a7980':
        'a612bc6ca661900472244d363d557ef72ea43c7d056179d9c01be4125668972c',
}


def execute(path, side, mode):
    lines = subprocess.check_output([path.resolve(), str(mode)], timeout=12, text=True).splitlines()
    lost = 279 if mode == 3 else 0
    if lines[-1].split()[:4] != ['OK', '180', '49287', str(lost)]:
        raise ValueError((side, mode, lines[-1]))
    return lines[:-1]


def run(out, paths):
    if paths['A'].read_bytes() == paths['B'].read_bytes():
        raise ValueError('A and B are identical')
    digest = hashlib.sha256(Path('packets.bin').read_bytes()).hexdigest()
    expected = FIXTURES[digest]
    for side, path in paths.items():
        for mode in (2, 3):
            if execute(path, side, mode) != [expected]:
                raise ValueError(f'{side} failed control {mode}')
    with out.open('x', newline='') as stream:
        writer = csv.writer(stream, lineterminator='\n')
        writer.writerow(['pair', 'side', 'frame', 'cpu_ns', 'send_to_copy_ns', 'send_offset_ns'])
        for pair in range(1, PAIRS + 1):
            for side in ('AB' if pair % 2 else 'BA'):
                rows = execute(paths[side], side, 0)
                if len(rows) != FRAMES:
                    raise ValueError('Incomplete run')
                for row in rows:
                    tag, *fields = row.split()
                    if tag != 'R':
                        raise ValueError(row)
                    writer.writerow([pair, side, *map(int, fields)])
                stream.flush()


def report(path):
    with path.open(newline='') as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != PAIRS * 2 * FRAMES:
        raise ValueError('Incomplete data')
    for key in ('cpu_ns', 'send_to_copy_ns'):
        for p in (50, 99):
            pairs = []
            for pair in range(1, PAIRS + 1):
                values = []
                for side in 'AB':
                    leg = [row for row in rows if int(row['pair']) == pair and row['side'] == side]
                    if [int(row['frame']) for row in leg] != list(range(1, FRAMES + 1)):
                        raise ValueError((pair, side))
                    times = sorted(int(row[key]) / 1000 for row in leg[WARMUP:])
                    if times[0] <= 0:
                        raise ValueError('Invalid time')
                    values.append(times[(len(times) * p + 99) // 100 - 1])
                pairs.append(values)
            print(key[:-3], 'p' + str(p), 'in microseconds')
            for name, col in zip('AB', zip(*pairs)):
                print(f'  {name} {stats.median(col):.2f} [{min(col):.2f}, {max(col):.2f}]')
            d = [b - a for a, b in pairs]
            rel = [100 * (b / a - 1) for a, b in pairs]
            print(f'  paired B-A {stats.median(d):+.2f} us, {stats.median(rel):+.2f}%, '
                  f'B lower in {sum(t < 0 for t in d)}/{PAIRS}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('csv', type=Path)
    parser.add_argument('--run', nargs=2, type=Path, metavar=('BASE', 'POOL'))
    args = parser.parse_args()
    if args.run:
        run(args.csv, dict(zip('AB', args.run)))
    report(args.csv)
