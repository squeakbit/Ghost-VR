#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""tools/gvr_rules.py with a fake Discord: the rules popup opens and stays inside Discord's limits, three ticks give the
role and two don't, hundreds at once all get it, a restart or a Discord that's down loses nobody, someone who left is
dropped, a game's answer is what /gvr shows for it (compat_server.py's own standings), and nothing pings anyone."""
import json, re, sys, tempfile, threading, time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.append(str(ROOT / 'tools'))
import compat_server as cs, gvr_desk as gd, gvr_rules as gr

failed = 0
def expect(name, ok, more=''):
    global failed
    failed += not ok
    print(f'{"ok  " if ok else "FAIL"} {name}{"" if ok else f": {str(more)[:900]}"}')


class Refused(Exception):
    def __init__(self, code):
        super().__init__(str(code)); self.code = code


class Discord:
    def __init__(self):
        self.roles, self.shown, self.fail, self.gone, self.no_answer = [], {}, 0, set(), False

    def call(self, method, path, body=None):
        if self.fail:
            self.fail -= 1
            raise Refused(500)
        m = re.fullmatch(r'/guilds/G/members/(\w+)/roles/r-read', path)
        if m and method == 'PUT':
            if m[1] in self.gone:
                raise Refused(404)
            self.roles.append(m[1])
            return None
        m = re.fullmatch(r'/webhooks/app/tok-(\w+)/messages/@original', path)
        if m and method == 'PATCH':
            if self.no_answer:
                raise Refused(404)
            self.shown[m[1]] = body
            return {}
        raise AssertionError(f'{method} {path}')


LINKS = {name: f'c-{name}' for name in ('rules', 'vr-requests', 'help', 'suggestions', 'private-support', 'manual', 'general', 'make-mods')}
CONF = {'guild': 'G', 'roles': {'Read the rules': 'r-read'}, 'links': LINKS}


def game(name, works=False, state='', release='', status='untested', why='', popular=0, kind='PC · SteamVR'):
    return {'name': name, 'kind': kind, 'works': works, 'state': state, 'release': release, 'status': status, 'why': why, 'popular': popular}


GAMES = [game('Titanfall 2', status='parked', why='Uses a community mod Ghost VR doesn’t install'), game('Robinson: The Journey', state='waiting', release='1.5.2'),
         game('Robinson: The Journey', state='fixing', kind='PS4 · PS VR'), game('Resident Evil 2', works=True, state='fixed', release='1.4.17'), game('Until Dawn'),
         game('Until Dawn: Rush of Blood', works=True), game('Pokémon VR'), game('Fix Data', state='fixed'), game('Never', state='blocked'), game('Broken', status='fails'),
         game('*Star* <@1> [x](http://y)'), *(game(f'Zelda {n}', popular=n) for n in range(9))]
folder, discord = tempfile.mkdtemp(prefix='gvr-rules-'), Discord()
rules = gr.Rules(folder, lambda: GAMES, discord, CONF)


def press(do, kind=3, who='10', **field):
    data = {'custom_id': f'rules:{do}', **({'components': [{'type': 18, 'component': {'custom_id': k, **v}} for k, v in field.items()]} if field else {})}
    return rules.pressed(kind, do, data, {'token': f'tok-{who}', 'application_id': 'app'}, {'id': who})


tick = lambda who='10', which=('0', '1', '2'): press('read', 5, who, ticks={'type': 22, 'values': list(which)})
ask = lambda name: press('game', 5, name={'type': 4, 'value': name})['data']['content']

# --- the popups, against Discord's limits (components reference) ----------------------------------------------------------------
popups = {do: press(do) for do in ('read', 'game', 'where')}
expect('each button opens a popup that comes back to itself', all(one['type'] == 9 and one['data']['custom_id'] == f'rules:{do}' for do, one in popups.items()))
parts = [part for one in popups.values() for part in one['data']['components']]
fields = [part['component'] for part in parts if part['type'] == 18]
options = [option for one in fields for option in one.get('options', [])]
expect('titles, labels and texts fit', all(len(one['data']['title']) <= 45 for one in popups.values()) and all(len(part.get('label', '')) <= 45 and len(part.get('description', '')) <= 100 and len(part.get('content', '')) <= 4000 for part in parts), parts)
expect('so do the boxes and the list', all(len(one['label']) <= 100 for one in options) and all(1 <= len(one['options']) <= 10 for one in fields if one['type'] == 22) and all(len(one['options']) <= 25 for one in fields if one['type'] == 3))
expect('every box has to be ticked', fields[0]['type'] == 22 and fields[0]['min_values'] == fields[0]['max_values'] == len(fields[0]['options']) == 3)
everything = json.dumps([popups, gr.READ, gr.DONE, gr.TICKS, gr.PLACES], ensure_ascii=False)
expect('every channel it names is one it can link', '{#' not in json.dumps(popups) and set(re.findall(r'\{#([\w-]+)\}', Path(gr.__file__).read_text())) <= set(LINKS), re.findall(r'\{#([\w-]+)\}', Path(gr.__file__).read_text()))
expect('no dashes', not re.search('[—–]', everything))

# --- the role ---------------------------------------------------------------------------------------------------------------------
expect('two ticks aren’t enough', tick(which=('0', '1'))['type'] == 4 and not rules.waiting)
expect('three are, and Discord is answered at once', tick() == {'type': 5, 'data': {'flags': 64}} and list(rules.waiting) == ['10'])
rules.round()
expect('they get the role and hear it', discord.roles == ['10'] and not rules.waiting and '<#c-vr-requests>' in discord.shown['10']['content'] and discord.shown['10']['components'][0]['components'][0]['custom_id'] == 'rules:game', discord.shown)
tick('11'); discord.fail = 1; rules.round()
expect('Discord down: they wait', '11' in rules.waiting and '11' not in discord.roles)
rules = gr.Rules(folder, lambda: GAMES, discord, CONF)
rules.round()
expect('and get it after a restart', '11' in discord.roles and not rules.waiting)
tick('12'); discord.gone.add('12'); rules.round()
expect('someone who left is dropped', not rules.waiting and '12' not in discord.shown)
tick('13'); discord.no_answer = True; rules.round(); discord.no_answer = False
expect('the role counts, not the thank you', '13' in discord.roles and not rules.waiting)
threading.Thread(target=rules.run, args=(30,), daemon=True).start()
crowd = [threading.Thread(target=tick, args=(str(n),)) for n in range(1000, 1400)]
[one.start() for one in crowd]; [one.join() for one in crowd]
end = time.time() + 20
while rules.waiting and time.time() < end:
    time.sleep(0.02)
expect('400 at once all get it', set(map(str, range(1000, 1400))) <= set(discord.roles) and not rules.waiting and json.loads((Path(folder) / 'rules.json').read_text()) == {}, len(set(discord.roles)))
expect('no role set up: a thank you all the same', gr.Rules(folder, lambda: GAMES, None, {}).ticked(['0', '1', '2'], {}, {'id': '1'})['type'] == 4)

# --- where it goes ------------------------------------------------------------------------------------------------------------------
where = [press('where', 5, place={'type': 3, 'values': [str(n)]})['data'] for n in range(len(gr.PLACES))]
expect('each answer names its channel, for them alone', all('<#c-' in one['content'] and one['flags'] == 64 for one in where) and 'c-vr-requests' in where[0]['content'])
expect('nonsense is no error', press('where', 5, place={'type': 3, 'values': ['99']})['type'] == 4 and press('where', 5)['type'] == 4 and press('nothing') is None)

# --- a game -------------------------------------------------------------------------------------------------------------------------
expect('on hold says why', 'On hold' in ask('titanfall 2') and 'uses a community mod' in ask('Titanfall2'), ask('titanfall 2'))
both = ask('robinson the journey')
expect('each version has its own answer', 'Waiting for info. Please send a report from the newest' in both and 'Needs fixing' in both and 'PS4 · PS VR' in both, both)
expect('works and fixed', ask('resident evil 2').splitlines()[1].startswith('✅ Community tested, and fixed in 1.4.17. Update'), ask('resident evil 2'))
expect('the name asked for comes first', ask('until dawn').startswith('**Until Dawn** (') and 'Rush of Blood' in ask('until dawn'))
expect('the rest of the states', 'Fixed. Update' in ask('fix data') and 'be fixed' in ask('never') and 'Doesn\'t work yet' in ask('broken') and 'Not tried yet' in ask('pokemon'))
expect('a long list is cut', ask('zelda').count('**Zelda') == 4 and '5 more games match' in ask('zelda') and ask('zelda').startswith('**Zelda 8**'), ask('zelda'))
expect('nothing found, too short, and markup', 'can’t find' in ask('qwertyzz') and 'Type a bit more' in ask('!') and '\\<\\@1\\>' in ask('star') and '\\@everyone' in ask('@everyone'), ask('star'))
expect('nobody is pinged', press('game', 5, name={'type': 4, 'value': 'star'})['data']['allowed_mentions'] == {'parse': []})

# --- what /gvr says, by the server's own reading ------------------------------------------------------------------------------------
report = lambda state, fixed='', waiting='': {'state': state, 'fixed_in': fixed, 'waiting': waiting}
expect('open, then waiting, then fixed, then blocked', [cs.standing(one) for one in (
    [report('open'), report('waiting', waiting='1.5.0'), report('fixed', '1.4.0')], [report('waiting', waiting='1.5.0'), report('waiting', waiting='1.10.0'), report('fixed', '1.4.0')],
    [report('fixed', '1.4.9'), report('old'), report('fixed', '1.4.17'), report('blocked')], [report('fix added')], [report('blocked')], [report('confirmed', '1.4.2')], [])]
    == [('fixing', ''), ('waiting', '1.10.0'), ('fixed', '1.4.17'), ('fixed', ''), ('blocked', ''), ('', '1.4.2'), ('', '')])


class Shelf:
    works = lambda self: {'steam:1': 2, 'steam:9': 1}
    presses = lambda self: {}
    names = lambda self: {'steam:1': ('Racer', 'uevr'), 'steam:9': ('Only Here', 'openvr')}
    reports = lambda self, hidden=False: [{'id': 1, 'key': 'steam:2', 'name': 'Flyer', 'type': 'openvr', 'problem': 'start', 'added': 10, 'app': '1.5.0', 'fixed_in': '', 'waiting': '1.5.2'}]


class Art:
    entries = lambda self: {'steam:1': ['Racer', 'uevr', 'untested', 5, ''], 'steam:2': ['Flyer', 'openvr', 'untested', 9, ''], 'steam:3': ['Held', 'other', 'parked', 1, 'mod']}


found = {one['name']: one for one in cs.standings(Shelf(), None, Art())}
expect('every game of the list and of the players, once', set(found) == {'Racer', 'Flyer', 'Held', 'Only Here'} and found['Racer']['works'] and found['Only Here']['works'] and not found['Flyer']['works'], found)
expect('with its state, kind and reason', (found['Flyer']['state'], found['Flyer']['release']) == ('waiting', '1.5.2') and found['Held']['kind'] == 'PC · VR mod' and found['Held']['why'] == cs.WHY['mod'], found)

# --- the way in ----------------------------------------------------------------------------------------------------------------------
desk = gd.Desk.__new__(gd.Desk)
desk.rules = rules
expect('the desk hands them on', desk.pressed({'type': 3, 'data': {'custom_id': 'rules:game'}}, {'id': '1'}, set())['type'] == 9)
desk.rules = None
expect('and a server without them says it doesn’t know', desk.pressed({'type': 3, 'data': {'custom_id': 'rules:game'}}, {'id': '1'}, set()) is None)
print(f'gvr rules: {"all passed" if not failed else f"{failed} FAILED"}')
sys.exit(bool(failed))
