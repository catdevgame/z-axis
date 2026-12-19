#!/usr/bin/env python3
"""Custom Freeplay's levels seen from the same places in their own game and converted: a sheet of pictures a level.

    level_sheets.py shoot --app DIR --home HOME --out OUT [--jobs 2] [--places 8] [--backend gpu] [LEVEL ...]
    level_sheets.py places --home HOME LEVEL          the places a level is looked at from, nothing run

LEVEL is <game>/<folder> (dm2/AIRPORT), every stock level of the three games without one; <player>:<game>/<folder>
(ai:dm2/AIRPORT) takes one player's picture of it only (the level's own game's always comes too). DIR holds the
collection's zx-runner (a dev build: make-app.sh's, or the build's runtime folder); HOME is a home where the three games
are set up (--setup), only read: each job runs under a clone of it in OUT/homes (cp -c), removed at the end.

A level is started as Custom Freeplay starts it (--game PLAYER --map GAME/LEVEL), headless and unpaced; when the
player is placed, photo mode stops the game, hides the HUD and holds the camera at each place in turn (ZX_PHOTO_VIEWS,
engine/overrides/zge_photo.h). A conversion keeps the level's coordinates, so a place is the same in all three games.
The places: behind the PlayerOne spawn, high above it, and the level's other spawn points farthest from each other,
from its DAT (a level with few of them is looked at in more directions from each).

    OUT/shots/<game>-<LEVEL>/<place>-<player>.png     the pictures
    OUT/sheets/<game>-<LEVEL>-<page>.png              a row a place: the level's own game first, then each player's
    OUT/report.tsv    level, place, player, the share of near-black pixels and how much more than in its own game
    OUT/starts.tsv    level, player, where the player stands once placed, against the level's own files: how far across
                      from the PlayerOne spawn, how high above the floor under that spawn (START_*), pass or FAIL

A level a player's list leaves out is not started for that player (the app's log says why). Every run stops after --secs
whatever happened, by its own PID. Needs ImageMagick (magick). Exit 1 when a listed level gave no pictures or its
player does not stand at its start.
"""
import argparse
import concurrent.futures
import math
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))   # (tools/: zpaths.py)
import zpaths  # noqa: E402
zpaths.use('modding')
import zge_level_gltf as Z  # noqa: E402

PLAYERS = ('ai', 'dm2', 'bmx')
NO_LEVEL = {'ai/LOCAL'}      # a folder on AI's disc that Custom Freeplay does not list as a level
SUPPORT = 'Library/Application Support/Z-Axis Collection/games'
LOG = 'Library/Logs/Z-Axis Collection/z-axis-collection.log'
TILE = '512x384!'
ROWS = 4          # places a sheet's page
FOV = 75
# Where a converted level's player may stand. In the levels' own games a rider stands up to 2.5 m from the spawn (it rolls
# on) and 0.01 (AI's skater) to 0.7 m (a bike's middle, on a slope) above the floor under it; a wrong floor is a storey
# off (the nearest seen under a start: 1.8 m).
START_ACROSS = 3.0
START_ABOVE = (-0.5, 1.0)
# The labels' font (a magick with no font of its own, Homebrew's, has no default): the first there.
FONTS = ('/System/Library/Fonts/Helvetica.ttc', '/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf', 'C:/Windows/Fonts/arial.ttf')


def levels_folder(home, game):
    return os.path.join(home, SUPPORT, game, 'disc', 'ASSETS', 'LEVELS')


def stock_levels(home):
    out = []
    for game in PLAYERS:
        root = levels_folder(home, game)
        for level in sorted(os.listdir(root)):
            if os.path.isfile(os.path.join(root, level, level + '.GEO')) and '%s/%s' % (game, level) not in NO_LEVEL:
                out.append('%s/%s' % (game, level))
    return out


def start_and_floor(home, level, stands):
    """(the PlayerOne spawn, the height of the floor under it) from the level's own files: the nearest solid face
    straight below (from 0.1 m above, as AI's own probe), None with none within 40 m. Of several PlayerOnes (a spawn a
    challenge) the one by which the player `stands` in the level's own game, else the first."""
    game, folder = level.split('/')
    _, files = Z.level_files(os.path.join(levels_folder(home, game), folder))
    records = Z.GAMES[game].records
    starts = [p.position[:3] for p in records.SceneData.read(files['DAT']).points if p.kind == Z.W.SPAWN and p.name == Z.W.PLAYER_ONE]
    x, y, z = min(starts, key=lambda p: math.dist(p, stands)) if stands else starts[0]
    objects = {o.header.id: o for o in records.Geometry.read(files['GEO']).objects}
    instances = records.Instances.read(files['INS']).instances
    by_id = {i.instance_id: i for i in instances}
    best = None
    for inst in instances:
        obj = objects.get(inst.geometry_id)
        part = obj.collision_part() if obj is not None and obj.parts and inst.flags & Z.W.Instance.COLLIDES else None
        if part is None or inst.flags & Z.C.INSTANCE_FLAG_SKY:
            continue
        points = [tuple(p) for p in part.positions]
        at = inst
        for _ in range(17):     # (its own place, then each parent's)
            if at.flags & Z.MIRRORED:
                points = [Z.mirror(p) for p in points]
            turn = Z.mirror_turn(at.rotation) if at.flags & Z.MIRRORED else tuple(at.rotation)
            points = [tuple(a + b for a, b in zip(Z.L.quat_rotate(turn, p), at.position)) for p in points]
            at = by_id.get(at.parent) if at.parent else None
            if at is None:
                break
        for face in part.faces:
            if not face.flags & Z.W.Face.COLLIDES or max(face.vertices) >= len(points):
                continue
            a, b, c = (points[v] for v in face.vertices)
            area = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2])
            if abs(area) < 1e-9:
                continue
            u = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / area
            v = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / area
            if min(u, v, 1 - u - v) < -1e-6:
                continue
            height = u * a[1] + v * b[1] + (1 - u - v) * c[1]
            if y - 0.1 <= height <= y + 40 and (best is None or height < best):     # (y grows down)
                best = height
    return (x, y, z), best


def start_line(level, player, stands, spawn, floor):
    """A line of starts.tsv. The level's own game is what the others are held against, not judged."""
    if stands is None or floor is None:
        return '\t'.join((level, player, '', '', 'FAIL', 'no position read' if stands is None else 'no floor under the spawn'))
    across = math.hypot(stands[0] - spawn[0], stands[2] - spawn[2])
    above = floor - stands[1]     # (y grows down)
    good = across <= START_ACROSS and START_ABOVE[0] <= above <= START_ABOVE[1]
    return '\t'.join((level, player, '%.3f' % across, '%.3f' % above, 'own game' if player == level.split('/')[0] else 'pass' if good else 'FAIL', ''))


def heading(q):
    """The yaw (0 along +z, + to the right, as zx::photo::FreeCamera) a scene point's turn faces."""
    x, _, z = Z.L.quat_rotate(tuple(q), (0.0, 0.0, 1.0))
    return math.degrees(math.atan2(x, z))


def places(home, level, count):
    """[(x, y, z, yaw, pitch, fov)]: the games' axes, y down."""
    game, folder = level.split('/')
    _, files = Z.level_files(os.path.join(levels_folder(home, game), folder))
    dat = Z.GAMES[game].records.SceneData.read(files['DAT'])
    spawns = [p for p in dat.points if p.kind == Z.W.SPAWN]
    start = next((p for p in spawns if p.name == Z.W.PLAYER_ONE), spawns[0])
    x, y, z = start.position[:3]
    yaw = heading(start.orientation)
    back = math.radians(yaw)
    out = [(x - 5 * math.sin(back), y - 2, z - 5 * math.cos(back), yaw, -6, FOV),
           (x, y - 25, z, yaw + 180, -25, FOV)]
    chosen = [start]
    while len(chosen) < min(len(spawns), count - 1):
        far = max(spawns, key=lambda p: min(math.dist(p.position[:3], c.position[:3]) for c in chosen))
        if min(math.dist(far.position[:3], c.position[:3]) for c in chosen) < 4:
            break
        chosen.append(far)
    for turn in (0, 180, 90, 270):
        for p in chosen[1:] or chosen:
            if len(out) < count:
                out.append((p.position[0], p.position[1] - 2, p.position[2], heading(p.orientation) + turn, -6, FOV))
    return out


class Run:
    """One level played by one game, its pictures taken."""

    def __init__(self, args, home, player, level):
        self.args, self.home, self.player, self.level = args, home, player, level
        self.map = level      # --map's word: a stock level, or a folder's name in the home's Maps folder
        self.tag = '%s-%s' % (player, level.replace('/', '-'))
        self.control = os.path.join(args.out, 'control', self.tag)
        self.sent = 0
        self.stands = None    # where the player stood when photo mode started

    def log(self):
        try:
            with open(os.path.join(self.home, LOG), encoding='utf-8', errors='replace') as f:
                return f.read()
        except OSError:
            return ''

    def send(self, command):
        """The command's reply, None when the game has gone or the run's time is over."""
        self.sent += 1
        with open(os.path.join(self.control, 'cmd'), 'a') as f:
            f.write(command + '\n')
        while self.process.poll() is None and time.time() < self.end:
            with open(os.path.join(self.control, 'out')) as f:
                for line in f:
                    number, _, reply = line.rstrip('\n').partition(' ')
                    if number == str(self.sent):
                        return reply
            time.sleep(0.02)
        return None

    def take(self, views):
        shots = os.path.join(self.args.out, 'shots', self.level.replace('/', '-'))
        os.makedirs(shots, exist_ok=True)
        shutil.rmtree(self.control, ignore_errors=True)
        os.makedirs(self.control)
        for name in ('cmd', 'out'):
            open(os.path.join(self.control, name), 'w').close()
        with open(os.path.join(self.control, 'views.txt'), 'w') as f:
            f.writelines(' '.join('%.3f' % v for v in view) + '\n' for view in views)
        if os.path.exists(os.path.join(self.home, LOG)):
            os.remove(os.path.join(self.home, LOG))
        env = {'HOME': self.home, 'TMPDIR': self.control, 'PATH': '/usr/bin:/bin:/usr/sbin:/sbin', 'ZX_AUDIO': 'off',
               'SDL_AUDIO_DRIVER': 'dummy', 'ZX_DEBUG_UI': '0', 'ZX_HEADLESS': '1', 'ZX_UNPACED': '1',
               'ZX_GS_BACKEND': self.args.backend, 'ZX_CONTROL': self.control,
               'ZX_PHOTO_VIEWS': os.path.join(self.control, 'views.txt')}
        if self.args.backend == 'gpu':
            env['ZX_GS_SCALE'] = '2'
        env.update(word.split('=', 1) for word in self.args.env)
        self.end = time.time() + self.args.secs
        done = []
        why = ''
        with open(os.path.join(self.args.out, 'logs', self.tag + '.out'), 'w') as out:
            self.process = subprocess.Popen([os.path.join(os.path.abspath(self.args.app), 'zx-runner'), '--game', self.player,
                                             '--map', self.map], cwd=self.args.app, env=env, stdout=out,
                                            stderr=subprocess.STDOUT)
            try:
                while 'placed in level' not in self.log():
                    refused = re.search(r'\[app\] --map .*(no such map|not a map).*|.*did not convert.*', self.log())
                    if refused or self.process.poll() is not None or time.time() > self.end:
                        why = refused[0] if refused else 'not placed in the level'
                        break
                    time.sleep(0.2)
                if not why:
                    self.send('wait 90')
                    self.send('set photo.mode 1')
                    for _ in range(40):
                        self.send('wait 10')
                        if self.send('get photo.mode') == 'ok 1':
                            break
                    else:
                        why = 'photo mode did not start'
                for n in range(0 if why else len(views)):
                    path = os.path.join(shots, '%d-%s.png' % (n + 1, self.player))
                    if os.path.exists(path):
                        os.remove(path)
                    if self.send('set photo.view %d' % (n + 1)) is None:
                        why = 'the game stopped at place %d' % (n + 1)
                        break
                    self.send('wait 45')    # (AI's motion blur shows the place before for half a second)
                    if self.send('shot ' + path) == 'ok':
                        done.append(path)
            finally:
                if self.process.poll() is None:
                    self.process.kill()
                self.process.wait()
        with open(os.path.join(self.args.out, 'logs', self.tag + '.log'), 'w') as f:
            f.write(self.log())
        stands = re.search(r'\[photo\] player one at (\S+) (\S+) (\S+)', self.log())
        self.stands = tuple(float(v) for v in stands.groups()) if stands else None
        shutil.rmtree(self.control, ignore_errors=True)
        return done, why


def black_share(path):
    """The share of a picture's pixels that are near black (all channels under 8 of 255)."""
    text = subprocess.run(['magick', path, '-alpha', 'off', '-colorspace', 'gray', '-threshold', '3%', '-format', '%[fx:1-mean]',
                           'info:'], capture_output=True, text=True).stdout
    return float(text or 'nan')


def make_sheets(args, level, players, count):
    """The level's pages, and its report lines."""
    game = level.split('/')[0]
    order = [game] + [p for p in players if p != game]
    shots = os.path.join(args.out, 'shots', level.replace('/', '-'))
    lines = []
    for page in range((count + ROWS - 1) // ROWS):
        tiles = []
        for n in range(page * ROWS + 1, min(count, (page + 1) * ROWS) + 1):
            own = None
            for player in order:
                path = os.path.join(shots, '%d-%s.png' % (n, player))
                label = '%d  %s in %s%s' % (n, level, player, ' (its own game)' if player == game else '')
                if os.path.exists(path):
                    black = black_share(path)
                    own = black if player == game else own
                    lines.append('%s\t%d\t%s\t%.3f\t%s' % (level, n, player, black, '' if own is None else '%+.3f' % (black - own)))
                    tiles += ['(', path, '-resize', TILE, '-set', 'label', label, ')']
                else:
                    tiles += ['(', '-size', TILE.rstrip('!'), 'xc:gray30', '-set', 'label', label + ': no picture', ')']
        sheet = os.path.join(args.out, 'sheets', '%s-%d.png' % (level.replace('/', '-'), page + 1))
        font = next((['-font', f] for f in FONTS if os.path.exists(f)), [])
        subprocess.run(['magick', 'montage'] + font + ['-pointsize', '15'] + tiles +
                       ['-tile', '%dx' % len(order), '-geometry', '+3+3', '-background', 'gray80', sheet], check=True)
    return lines


def listed(args, home, players):
    """{player: the levels its list leaves out}, from the app's own log of the list."""
    out = {}
    for player, right in (('ai', 1), ('dm2', 0), ('bmx', 2)):
        if player not in players:
            continue
        run = Run(args, home, player, 'list')
        steps = ['Right'] * 3 + ['Enter'] + ['Right'] * right + ['Enter', 'wait', 'wait']
        env = {'HOME': home, 'TMPDIR': args.out, 'PATH': '/usr/bin:/bin:/usr/sbin:/sbin', 'ZX_AUDIO': 'off', 'ZX_DEBUG_UI': '0',
               'SDL_AUDIO_DRIVER': 'dummy', 'ZX_HEADLESS': '1', 'ZX_UNPACED': '1', 'ZX_GS_BACKEND': 'null',
               'ZX_MENU_SCRIPT': ','.join(steps)}
        if os.path.exists(os.path.join(home, LOG)):
            os.remove(os.path.join(home, LOG))
        process = subprocess.Popen([os.path.join(os.path.abspath(args.app), 'zx-runner')], cwd=args.app, env=env,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        end = time.time() + 60
        mark = 'listed for %s:' % player
        while mark not in run.log() and process.poll() is None and time.time() < end:
            time.sleep(0.2)
        time.sleep(0.5)     # (the lines of the levels left out follow it)
        if process.poll() is None:
            process.kill()
        process.wait()
        text = run.log()
        if mark not in text:
            sys.exit('level_sheets: the list for %s did not come up' % player)
        out[player] = {}
        for line in text.splitlines():
            if 'left out for %s: ' % player in line:
                level, _, why = line.split('left out for %s: ' % player, 1)[1].partition(' ')
                out[player][level] = why
    return out


def cmd_places(args):
    for view in places(args.home, args.level, args.places):
        print(' '.join('%.1f' % v for v in view))


def cmd_shoot(args):
    args.out, args.app, args.home = (os.path.abspath(p) for p in (args.out, args.app, args.home))
    for name in ('shots', 'sheets', 'logs', 'control', 'homes'):
        os.makedirs(os.path.join(args.out, name), exist_ok=True)
    wanted = {}
    for word in args.level or stock_levels(args.home):
        player, _, level = word.rpartition(':')
        wanted.setdefault(level, set()).update([player] if player else PLAYERS)
        wanted[level].add(level.split('/')[0])
    homes = []
    failed = []
    try:
        for n in range(args.jobs):
            home = os.path.join(args.out, 'homes', str(n))
            shutil.rmtree(home, ignore_errors=True)
            subprocess.run(['cp', '-cR', args.home, home], check=True)
            homes.append(home)
        left = listed(args, homes[0], PLAYERS)
        work = []
        for level, players in wanted.items():
            game = level.split('/')[0]
            taken = [p for p in PLAYERS if p in players and level not in left[p]]
            if taken == [game] or not taken:
                print('%s: in no other player\'s list' % level)
                continue
            wanted[level] = taken
            views = places(args.home, level, args.places)
            work += [(level, p, views) for p in taken]
        free = list(homes)
        stood = {}      # (level, player): where the player stands

        def one(item):
            level, player, views = item
            home = free.pop()
            try:
                t0 = time.time()
                run = Run(args, home, player, level)
                done, why = run.take(views)
                return level, player, len(done), len(views), why, time.time() - t0, run.stands
            finally:
                free.append(home)
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            for level, player, done, count, why, secs, stands in pool.map(one, work):
                print('%s in %s: %d of %d pictures, %.0f s%s' % (level, player, done, count, secs, ': ' + why if why else ''), flush=True)
                if done < count:
                    failed.append((level, player))
                stood[level, player] = stands
        floors = {level: start_and_floor(args.home, level, stood.get((level, level.split('/')[0]))) for level, _ in stood}
        starts = [start_line(level, player, stands, *floors[level]) for (level, player), stands in sorted(stood.items())]
        with open(os.path.join(args.out, 'starts.tsv'), 'w') as f:
            f.write('\n'.join(starts) + '\n')
        wrong = [line for line in starts if '\tFAIL\t' in line]
        for line in wrong:
            print('start: ' + line)
        print('starts: %d of %d converted levels\' players stand at their start' % (
            sum('\tpass\t' in line for line in starts), sum('\town game\t' not in line for line in starts)))
        report = os.path.join(args.out, 'report.tsv')
        shot = list(dict.fromkeys(level for level, _, _ in work))
        kept = [line for line in (open(report).read().splitlines() if os.path.exists(report) else []) if line.split('\t')[0] not in shot]
        for level in shot:
            kept += make_sheets(args, level, wanted[level], len(places(args.home, level, args.places)))
        with open(report, 'w') as f:
            f.write('\n'.join(sorted(kept)) + '\n')
    finally:
        for home in homes:
            shutil.rmtree(home, ignore_errors=True)
    return 1 if failed or wrong else 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='command', required=True)
    s = sub.add_parser('shoot')
    s.add_argument('--app', required=True)
    s.add_argument('--home', required=True)
    s.add_argument('--out', required=True)
    s.add_argument('--jobs', type=int, default=2)
    s.add_argument('--places', type=int, default=8)
    s.add_argument('--secs', type=int, default=240)
    s.add_argument('--backend', default='gpu')
    s.add_argument('--env', action='append', default=[], metavar='NAME=VALUE', help='a runtime switch for every run (docs/DEVTOOLS.md)')
    s.add_argument('level', nargs='*')
    s.set_defaults(run=cmd_shoot)
    p = sub.add_parser('places')
    p.add_argument('--home', required=True)
    p.add_argument('--places', type=int, default=8)
    p.add_argument('level')
    p.set_defaults(run=cmd_places)
    args = ap.parse_args(argv)
    return args.run(args) or 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
