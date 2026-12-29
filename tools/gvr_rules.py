#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 theghostonline
"""The buttons under #rules on Discord. Loaded by compat_server.py; gvr_desk.py checks Discord's signature and hands the
rules: ones on. Whoever presses one is the only one who sees the answer.

  rules:read    the rules in short with three boxes to tick. Ticked: the "Read the rules" role, which opens #vr-requests
  rules:game    a game's name -> what /gvr says about it and what to do next
  rules:where   what it's about -> the channel it goes in

The role is given by a thread of its own, one member after the other: a ping to everyone brings hundreds of presses at
once, and Discord wants an answer within three seconds. Who still waits for it is saved, so a restart loses nobody.
"""
import json
import re
import threading
import time
import unicodedata
from pathlib import Path

from gvr_desk import button, form, link, plain, said, typed

SITE = 'https://theghostonline.dev'
ROLE = 'Read the rules'
SHOWN = 4        # games in one answer
FRESH = 60       # seconds the list of games is used before it's made again
GIVE_UP = 86400  # seconds the role is tried for

READ = '''**1. Look your game up first**
theghostonline.dev/gvr says what works, what's fixed and what still needs a report.

**2. Give the manual a quick read**
Most answers are already in {#manual}.

**3. Post in the right channel**
{#vr-requests} a game you've tried that doesn't work
{#help} a problem or a bug
{#suggestions} ideas, new games and apps
{#private-support} private logs or files

**Always:** be decent, give credit, no piracy, no ads, no ETA questions.'''
TICKS = ("I'll look my game up on /gvr before I ask if it works",
         "I'll search first and post in the right channel",
         "I won't post or ask for games, pkg links or keys")
DONE = "Thanks, you're all set 💜 You can post in {#vr-requests} now. Got a game in mind? Press **Check a game** and I'll look it up for you."
PLACES = (
    ("A game doesn't work in Ghost VR", '🔧', "Check it on /gvr first. If you've tried it on the newest Ghost VR and it still doesn't work, post it in {#vr-requests}. One game per post, with just its name as the title."),
    ('Something else is broken', '🛟', "Search {#help} first, then make a post there with your firmware, the project's version and what happened."),
    ('I have a question', '📖', "The {#manual} has most answers. Not in there? Ask in the project's own channel, or {#general} if it's about anything else."),
    ('An idea, a new game or a new app', '💡', "That goes in {#suggestions}. Search first and 👍 it if it's already there."),
    ('I want to send logs or files privately', '🔒', 'Open a private thread in {#private-support}. Only you and the dev can see it.'),
    ('I made a VR mod', '🚀', '{#make-mods} has how to add it to Ghost VR. Your repo, your releases and your name stay yours.'),
)


def fold(text):
    return re.sub(r'[^a-z0-9]+', '', unicodedata.normalize('NFKD', str(text)).lower())


def picked(components, name):
    """What was ticked or chosen in a form's field, however deep Discord puts it."""
    for one in components or []:
        if one.get('custom_id') == name and 'values' in one:
            return [str(value) for value in one['values']]
        found = picked([*(one.get('components') or []), *([one['component']] if one.get('component') else [])], name)
        if found:
            return found
    return []


def says(game):
    """A game's place on /gvr in words, and what to do next. `game` is one of compat_server.py's standings()."""
    works, state, release = game['works'], game['state'], game['release']
    if state == 'fixed':
        fixed = f'ixed in {release}' if release else 'ixed'
        return (f'✅ Community tested, and f{fixed}.' if works else f'🔁 F{fixed}.') + ' Update Ghost VR and try it again. Still broken? Post it in {#vr-requests}.'
    if state == 'fixing':
        return ('✅ Community tested, with a problem I still have to fix.' if works else '🛠️ Needs fixing. I know about this one.') + ' Really want it? Add it to {#vr-requests}, or 👍 it there.'
    if state == 'waiting':
        return ('✅ Community tested, with a problem I need more info on.' if works else '📋 Waiting for info.') + (
            " Please send a report from the newest Ghost VR, on the game's page in the app. /gvr says if there's something to try first.")
    if state == 'blocked':
        return ("✅ Community tested, with a problem that can't be fixed." if works else "⛔ Can't be fixed.") + ' /gvr says why.'
    if works:
        return "✅ Community tested. It works for other players. Not for you? Update Ghost VR, then ask in {#help}."
    if game['status'] == 'parked':
        return "⏸️ On hold. Ghost VR can't run this one yet" + (f': {game["why"][0].lower() + game["why"][1:]}.' if game['why'] else '.')
    if game['status'] == 'fails':
        return "🛠️ Doesn't work yet. Tried it on the newest Ghost VR too? Post it in {#vr-requests}."
    return '❔ Not tried yet. Be the first: try it, then press It works or send a report from its page in the app.'


class Rules:
    def __init__(self, folder, standings, discord=None, conf=None):
        """`standings` gives every game on /gvr: [{name, kind, works, state, release, status, why, popular}]."""
        self.path = Path(folder) / 'rules.json'
        self.standings, self.discord, self.conf = standings, discord, conf or {}
        self.role = (self.conf.get('roles') or {}).get(ROLE)
        self.lock, self.wake = threading.Lock(), threading.Event()
        self.games, self.made = [], 0
        try:
            self.waiting = json.loads(self.path.read_text())   # member -> {since, token, app}
        except (OSError, ValueError):
            self.waiting = {}

    def save(self):
        tmp = self.path.with_suffix('.tmp')
        tmp.write_text(json.dumps(self.waiting, separators=(',', ':')))
        tmp.replace(self.path)

    def fill(self, text):
        """{#help} as a link to that channel."""
        links = self.conf.get('links') or {}
        return re.sub(r'\{#([\w-]+)\}', lambda m: f'<#{links[m[1]]}>' if m[1] in links else f'#{m[1]}', text)

    # --- what people press ---------------------------------------------------------------------------------------------------

    def pressed(self, kind, do, data, event, user):
        """The answer to a press (kind 3) or a sent form (kind 5); None for one it doesn't know."""
        if do == 'read':
            return self.read() if kind == 3 else self.ticked(picked(data.get('components'), 'ticks'), event, user)
        if do == 'game':
            if kind == 3:
                return form('rules:game', 'Check a game', 'name', 'Which game?', 'I’ll look it up on theghostonline.dev/gvr', 'Titanfall 2', most=80)
            return self.answer(self.look_up(typed(data.get('components'), 'name')), link('Open /gvr', f'{SITE}/gvr'))
        if do == 'where':
            if kind == 3:
                return self.where()
            n = next(iter(picked(data.get('components'), 'place')), '')
            return self.answer(PLACES[int(n)][2] if n.isdigit() and int(n) < len(PLACES) else 'Pick one of the list and I’ll tell you where it goes.')
        return None

    def answer(self, text, *more):
        return said(self.fill(text), components=[{'type': 1, 'components': [button('Check a game', 'rules:game'), *more]}])

    def read(self):
        print('rules: opened', flush=True)
        return {'type': 9, 'data': {'custom_id': 'rules:read', 'title': 'Before you post', 'components': [
            {'type': 10, 'content': self.fill(READ)},
            {'type': 18, 'label': 'Tick all three and you’re done', 'component': {
                'type': 22, 'custom_id': 'ticks', 'min_values': len(TICKS), 'max_values': len(TICKS), 'required': True,
                'options': [{'value': str(n), 'label': tick} for n, tick in enumerate(TICKS)]}}]}}

    def where(self):
        return {'type': 9, 'data': {'custom_id': 'rules:where', 'title': 'Where do I post?', 'components': [
            {'type': 18, 'label': 'What’s it about?', 'component': {
                'type': 3, 'custom_id': 'place', 'placeholder': 'Pick one', 'required': True,
                'options': [{'value': str(n), 'label': about, 'emoji': {'name': emoji}} for n, (about, emoji, _) in enumerate(PLACES)]}}]}}

    def ticked(self, ticks, event, user):
        if set(ticks) != {str(n) for n in range(len(TICKS))}:
            return said('Tick all three and send it again.')
        print('rules: ticked', flush=True)
        if not self.role or not self.discord:
            return self.answer(DONE)
        with self.lock:
            self.waiting[str(user['id'])] = {'since': time.time(), 'token': event['token'], 'app': event['application_id']}
            self.save()
        self.wake.set()
        return {'type': 5, 'data': {'flags': 64}}   # "thinking", until the role is there

    # --- the role ----------------------------------------------------------------------------------------------------------------

    def let_in(self, member, one):
        try:
            self.discord.call('PUT', f'/guilds/{self.conf["guild"]}/members/{member}/roles/{self.role}')
        except Exception as error:
            if getattr(error, 'code', 0) != 404 and time.time() - one['since'] < GIVE_UP:
                print(f'rules: the role waits: {error!r}', flush=True)
                return   # tried again on the next pass
            print(f'rules: no role given: {error!r}', flush=True)   # they left, or it never works
        else:
            if time.time() - one['since'] < 840:   # Discord takes changes to an answer for 15 minutes
                try:
                    body = self.answer(DONE)['data']
                    self.discord.call('PATCH', f'/webhooks/{one["app"]}/{one["token"]}/messages/@original', {name: body[name] for name in ('content', 'components', 'allowed_mentions')})
                except Exception as error:   # they have the role, only the thank you is missing
                    print(f'rules: no answer shown: {error!r}', flush=True)
        with self.lock:
            if self.waiting.get(member) is one:   # not one they sent again in the meantime
                del self.waiting[member]
            self.save()

    def round(self):
        for member, one in list(self.waiting.items()):
            self.let_in(member, one)

    def run(self, every=30):
        while True:
            self.wake.clear()
            try:
                self.round()
            except Exception as error:
                print(f'rules: {error!r}', flush=True)
            self.wake.wait(every)

    # --- a game ------------------------------------------------------------------------------------------------------------------

    def listed(self):
        """Every game with its name folded, made again once a minute."""
        with self.lock:
            if not self.games or time.time() - self.made > FRESH:
                self.games, self.made = [(fold(game['name']), game) for game in self.standings()], time.time()
            return self.games

    def look_up(self, asked):
        want = fold(asked)
        if len(want) < 2:
            return 'Type a bit more of the game’s name.'
        found = [(name, game) for name, game in self.listed() if want in name]
        if not found:
            return f'I can’t find **{plain(asked, 80)}** on /gvr. Check the spelling, or try a shorter part of the name. Not in Ghost VR at all? Ask for it in {{#suggestions}}.'
        found.sort(key=lambda one: (one[0] != want, not one[0].startswith(want), not one[1]['works'] and not one[1]['state'], -one[1]['popular'], one[0]))
        lines = [f'**{plain(game["name"], 100)}** ({game["kind"]})\n{says(game)}' for _, game in found[:SHOWN]]
        if len(found) > SHOWN:
            lines.append(f'{len(found) - SHOWN:,} more {"game matches" if len(found) == SHOWN + 1 else "games match"}. Type more of the name to narrow it down.')
        return '\n\n'.join(lines)
