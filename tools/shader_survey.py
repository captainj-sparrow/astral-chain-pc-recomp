"""Capture shader and Vulkan pipeline records from Astral Chain's File Select checkpoints.

Use a completed 1.0.1 profile whose first save slot loads beside the PC at Neuron HQ.
See docs/building.md for an example and details about the output.
"""
import argparse
import json
import math
import re
import struct
import subprocess
import sys
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path

import run_game

TOOLS = Path(__file__).resolve().parent
CHAPTERS = (2, 3, 5, 6, 7, 9, 4, 5, 5, 4, 3)   # File Select, Files 01 through 11
LAST_FILE = len(CHAPTERS)
COMPLETE = re.compile(r'shader survey: completed ([\d.]+) s of gameplay at world ([\d.]+) s')
QUEST_OPEN = re.compile(r'\brom Contents:/quest/quest\.pkz$', re.MULTILINE)
CONFIRM = re.compile(r'input: script frame \d+ at ([\d.]+) ms: A$')
STATE_FILES = {'shader_variants': ('shader-answers.bin', b'ACSANS\0\0'),
               'pipeline_keys': ('pipeline-keys.bin', b'ACPCACHE')}


@dataclass(frozen=True)
class Visit:
    name: str
    profile: Path
    file: int = 0
    chapter: int = 0


def story_target(value):
    if value == '12.hq':
        return LAST_FILE + 1, 0
    match = re.fullmatch(r'(\d{1,2})\.(\d{1,2})', value)
    if match:
        file, chapter = map(int, match.groups())
        if 1 <= file <= LAST_FILE and 1 <= chapter <= CHAPTERS[file - 1]:
            return file, chapter
    raise argparse.ArgumentTypeError(f'{value!r}: expected a File.Chapter from --list')


def checkpoint_target(value):
    name, sep, path = value.partition('=')
    if not sep or not path or not re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_-]{0,47}', name):
        raise argparse.ArgumentTypeError('expected a checkpoint NAME=PROFILE_DIRECTORY')
    return Visit(f'checkpoint-{name}', Path(path).resolve())


def positive_seconds(value):
    seconds = float(value)
    if not math.isfinite(seconds) or not 0.1 <= seconds <= 600:
        raise argparse.ArgumentTypeError('expected 0.1 to 600 seconds')
    return round(seconds * 1000)


def input_script(visit, duration):
    lines = (TOOLS / 'input' / 'load_save.txt').read_text(encoding='utf-8').splitlines()
    confirm = 28000
    if visit.chapter:
        # The completed save starts at the HQ PC. File Select opens on File 11 and its first chapter.
        lines.extend(('@40000 A 220', '@42500 A 220'))
        at = 47000
        forward = visit.file % LAST_FILE
        backward = LAST_FILE - visit.file
        button, pages = ('R', forward) if forward < backward else ('L', backward)
        for _ in range(pages):
            lines.append(f'@{at} {button} 180')
            at += 480
        for _ in range(visit.chapter - 1):
            lines.append(f'@{at} LSTICK 0 -29000 120')
            at += 400
        at = max(49000, at + 550)
        confirm = at + 7500
        lines.extend((f'@{at} A 200', f'@{at + 4000} A 200', f'@{at + 6200} LEFT 150', f'@{confirm} A 200'))
    arm = confirm + 500
    if (visit.file, visit.chapter) == (1, 1):
        # Rush starts with the opening movie and character setup, even when replayed from a completed save.
        # Reuse the verified new-game menu presses after the movie. Keep skipping enabled during the movie.
        lines.append('# File 01 Rush character setup after the opening movie.')
        new_game = (TOOLS / 'input' / 'new_game.txt').read_text(encoding='utf-8').splitlines()
        offset = confirm - 14500
        for line in new_game:
            if line.startswith('@'):
                time, action = line[1:].split(' ', 1)
                if int(time) >= 27000:
                    confirm = offset + int(time)
                    lines.append(f'@{confirm} {action}')
    forecast = (visit.file, visit.chapter) == (1, 2)
    if forecast:
        # Forecast opens a mandatory autosave tutorial. Its Close button is Plus.
        lines.extend(f'@{confirm + delay} PLUS 140' for delay in (9000, 10500, 12000))

    # '+' is time in playable frames only. Alternating turns cover nearby geometry while the player evades,
    # summons or redirects the Legion, steers it, and attacks. Early chapters without a Legion ignore ZL.
    lines.append('# Movement and combat, timed from the start of the gameplay interval.')
    for offset in range(0, duration, 6000):
        side = 1 if offset // 6000 % 2 == 0 else -1
        actions = [(0, f'LSTICK {side * 10000} 27500 1200'), (100, f'RSTICK {side * 19500} 0 440')]
        if forecast:
            actions.append((850, 'PLUS 140'))  # follow-up combat tutorials on this chapter
        actions.extend(((1150, 'ZL 140'), (1580, 'ZR 140'), (1920, 'ZR 140'), (2260, 'ZR 140'),
                        (2600, 'ZL 140'), (3100, f'LSTICK {-side * 25000} 14000 900'), (3270, 'B 120'),
                        (4240, 'ZL 700'), (4290, f'RSTICK {side * 17000} 12000 480'),
                        (5000, 'ZR 140'), (5340, 'ZR 140'), (5680, 'ZR 140')))
        lines.extend(f'+{offset + delay} {command}' for delay, command in actions if offset + delay < duration)
    return '\n'.join(lines) + '\n', arm, confirm


def cache_counts(directory):
    counts = {}
    for label, (basename, expected) in STATE_FILES.items():
        path = directory / basename
        counts[label] = 0
        if path.exists():
            with path.open('rb') as stream:
                header = stream.read(16)
            if len(header) == 16:
                magic, _, size = struct.unpack('<8sII', header)
                if magic == expected and size:
                    # An interrupted write can leave a partial record. The next boot repairs the cache.
                    counts[label] = (path.stat().st_size - 16) // size
    return counts


def read_visit_log(path, confirm):
    armed = confirmed = loaded = False
    completed = None
    cutscenes = 0
    with path.open(encoding='utf-8', errors='replace') as source:
        for line in source:
            event = CONFIRM.search(line)
            if event and confirm <= float(event[1]) < confirm + 500:
                confirmed = True
            # File 01 Rush loads the HQ save before its new-game character setup, so the quest archive
            # is opened well before the later confirmation press. Keep this independent of `confirmed`.
            if QUEST_OPEN.search(line):
                loaded = True
            if 'shader survey: armed at ' in line:
                armed = True
            if 'shader survey: skipping cutscene at ' in line:
                cutscenes += 1
            if match := COMPLETE.search(line):
                completed = {'gameplay_seconds': float(match[1]), 'world_seconds': float(match[2])}
    return {'armed': armed, 'confirmed': confirmed, 'loaded_quest': loaded, 'cutscenes_seen': cutscenes,
            **(completed or {})}


def run_visit(args, visit, plan, cache, overrides):
    tag = visit.name
    script, arm, confirm = plan
    duration = args.seconds
    script_path = args.out / 'input' / f'{tag}.txt'
    script_path.write_text(script, encoding='utf-8')
    log = args.out / 'logs' / f'{tag}.log'
    start = max(arm, confirm + args.settle)
    limit = (start + duration) / 1000 + 90     # allow cutscenes, then continue to the next visit on a failure
    env = dict(AC_WINDOW_SIZE='1600x900', AC_OUTPUT_RES='1600x900', AC_FULLSCREEN='0',
               AC_UPSCALING='off', AC_FRAME_GENERATION='off')
    env.update(overrides)
    trace = set(filter(None, env.get('AC_TRACE', '').split(',')))
    env.update(AC_FPS='60', AC_TRACE=','.join(sorted(trace | {'fs'})), AC_INPUT='none',
               AC_SHADER_SURVEY=f'{arm}:{start}:{duration}', AC_SHADER_CACHE=str(cache / 'shader-cache'),
               AC_PIPELINE_CACHE=str(cache / 'pipeline-cache.bin'))
    if args.snapshots:
        shots = args.out / 'screenshots' / tag
        for old_shot in shots.glob('f*.png'):
            if re.fullmatch(r'f\d+\.png', old_shot.name):
                old_shot.unlink()
        env.update(AC_SHOTS=f'w{(confirm - 600) / 1000:g}-{limit:g}:10',
                   AC_SHOTS_DIR=str(shots))
    inputs = [sys.executable, str(TOOLS / 'run_game.py'), str(args.build), '--quiet',
              '--tag', f'survey-{tag}', '--profile', str(visit.profile), '--script', str(script_path),
              '--seconds', str(limit), '--wall-timeout', str(limit + 60), '--log', str(log)]
    for key, value in env.items():
        inputs.extend(('--env', f'{key}={value}'))
    if args.show:
        inputs.append('--show')
    before = cache_counts(cache)
    rc = subprocess.run(inputs).returncode
    after = cache_counts(cache)
    result = read_visit_log(log, confirm) if log.exists() else {}
    ok = (rc == 0 and result.get('armed') and result.get('gameplay_seconds', 0) >= duration / 1000
          and result.get('loaded_quest'))
    return {'status': 'complete' if ok else 'incomplete', 'returncode': rc, **result,
            'new_records': {name: after[name] - before[name] for name in after}, 'log': str(log)}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('build', nargs='?', type=Path, help='build directory containing the game executable')
    parser.add_argument('--profile', type=Path, help='completed-story profile for File Select and File 12 HQ')
    parser.add_argument('--out', type=Path, help='survey output directory')
    parser.add_argument('--target', type=story_target, action='append', help='File.Chapter or 12.hq (repeatable)')
    parser.add_argument('--checkpoint', type=checkpoint_target, action='append', default=[],
                        help='also load slot A of NAME=PROFILE_DIRECTORY directly (repeatable)')
    parser.add_argument('--seconds', type=positive_seconds, default=30000, help='gameplay seconds per visit (default 30)')
    parser.add_argument('--settle', type=positive_seconds, default=14000, help='allow this many seconds for the load')
    parser.add_argument('--env', action='append', default=[], metavar='KEY=VALUE', help='extra game settings (repeatable)')
    parser.add_argument('--resume', action='store_true', help='skip completed visits in this output directory')
    parser.add_argument('--show', action='store_true', help='show the window in front')
    parser.add_argument('--snapshots', action='store_true', help='save small screenshots to help audit navigation')
    parser.add_argument('--list', action='store_true', help='list the built-in File Select and HQ targets')
    args = parser.parse_args()
    story = [(file, chapter) for file, count in enumerate(CHAPTERS, 1) for chapter in range(1, count + 1)]
    story.append((12, 0))
    if args.list:
        print('\n'.join(f'{file:02}.{chapter:02}' if chapter else '12.hq' for file, chapter in story))
        return 0
    if not args.build or not (args.build / run_game.EXE).is_file() or not args.out:
        parser.error('provide a game build directory and --out')
    if args.target and not args.profile:
        parser.error('--target requires --profile')
    targets = args.target or (story if args.profile else [])
    visits = [Visit(f'file-{file:02}-chapter-{chapter:02}' if chapter else 'file-12-hq',
                    args.profile.resolve(), file, chapter) for file, chapter in targets] + args.checkpoint
    if not visits:
        parser.error('provide --profile or --checkpoint')
    if len({v.name.casefold() for v in visits}) != len(visits):
        parser.error('each target or checkpoint name must be unique')
    for visit in visits:
        if not (visit.profile / 'account.uid').is_file() or not any(
                (visit.profile / 'save').glob('*/SlotData_0.dat')):
            parser.error(f'{visit.profile}: expected a profile with an account.uid and a save in slot A')
    overrides = {}
    for setting in args.env:
        key, sep, value = setting.partition('=')
        if not key or not sep:
            parser.error(f'{setting!r}: expected KEY=VALUE')
        overrides[key] = value
    args.out = args.out.resolve()
    args.build = args.build.resolve()
    cache = args.out / 'cache'
    for directory in (args.out / 'input', args.out / 'logs', cache):
        directory.mkdir(parents=True, exist_ok=True)
    summary = args.out / 'results.json'
    binary = (args.build / run_game.EXE).stat()
    with (args.out / '.survey.lock').open('a+b') as lock:
        if not run_game.try_lock(lock):
            parser.error(f'a survey is already writing to {args.out}')
        results = json.loads(summary.read_text(encoding='utf-8'))['visits'] if args.resume and summary.exists() else {}
        for visit in visits:
            plan = input_script(visit, args.seconds)
            signature = sha256(json.dumps([str(args.build), binary.st_mtime_ns, str(visit.profile), plan,
                                           args.settle, args.seconds, overrides], sort_keys=True).encode()).hexdigest()
            if args.resume and results.get(visit.name, {}).get('status') == 'complete' and (
                    results[visit.name].get('signature') == signature):
                print(f'{visit.name}: already complete', flush=True)
                continue
            print(f'{visit.name}: capturing {args.seconds / 1000:g}s of gameplay', flush=True)
            results[visit.name] = run_visit(args, visit, plan, cache, overrides)
            results[visit.name]['signature'] = signature
            print(f"{visit.name}: {results[visit.name]['status']} ({results[visit.name]['new_records']})", flush=True)
            temp = summary.with_suffix('.tmp')
            temp.write_text(json.dumps({'visits': results, 'cache_records': cache_counts(cache)}, indent=2) + '\n',
                            encoding='utf-8')
            temp.replace(summary)
            if results[visit.name]['returncode'] == 0 and not results[visit.name].get('armed'):
                print('shader survey: the game did not report survey mode; rebuild the runtime before retrying',
                      file=sys.stderr)
                return 1
    return int(any(results[visit.name]['status'] != 'complete' for visit in visits))


if __name__ == '__main__':
    sys.exit(main())
