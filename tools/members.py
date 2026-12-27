"""Writes src/mod/Members.inc: which members make up a player for the game's physics.

usage: python3 tools/members.py <folder with the bindings, geode-sdk/bindings/bindings>

By type, never by size: a member that is copied must not own anything. Pointers to objects of the level are listed
separately, since those objects stay where they are for as long as the level is open.
"""
import re, sys

PLAIN = re.compile(r'^(?:float|double|int|bool|short|uint8_t|unsigned char|unsigned int|cocos2d::CCPoint|cocos2d::CCSize|cocos2d::CCRect|GhostType|ZLayer)$')
OBJECT = re.compile(r'^(?:GameObject|DashRingObject|RingObject)\*$')
# Where an object is stored and what it is does not change with its place.
FIXED = {'m_someOtherIndex', 'm_innerSectionIndex', 'm_outerSectionIndex', 'm_middleSectionIndex', 'm_uniqueID', 'm_objectType', 'm_savedObjectType',
         'm_objectID', 'm_classType', 'm_isObjectRectDirty', 'm_isOrientedBoxDirty', 'm_iconRequestID'}
# Written by what the player does, so every play has its own.
OWN = ['m_lastModeHeight', 'm_unkUint1', 'm_portalY', 'm_unkBool6', 'm_gravityRelated', 'm_unkInt12', 'm_unkInt13', 'm_unkInt14', 'm_unkInt15',
       'm_unkBool7', 'm_isFreeMode', 'm_disableCameraGridSnap', 'm_lastActivatedPortal1', 'm_lastActivatedPortal2', 'm_isDualMode',
       'm_timeModRelated', 'm_timeModRelated2', 'm_unlinkDualGravity', 'm_dualRelated', 'm_unkUint17', 'm_unkInt10', 'm_unkBool1']


def members(text, name):
    body = re.search(r'^class ' + name + r'\b.*?\{(.*?)^\}', text, re.S | re.M).group(1)
    body = re.sub(r'//[^\n]*', '', body)
    body = re.sub(r'^\s+(?:android|ios|imac|m1|mac)[\w, ]*\{.*?\}', '', body, flags=re.S | re.M)
    old = None
    for line in body.split('\n'):
        renamed = re.search(r'renamed_from\(([^)]*)\)', line)
        if renamed: old = renamed.group(1)
        line = re.sub(r'\[\[.*?\]\]', '', line).strip()
        m = re.match(r'^((?:unsigned )?[\w:]+(?:<[^;]*>)?\*?)\s+(\w+)\s*;$', line)
        if m:
            yield m.group(1), m.group(2), (old or '').split(',')
            old = None


out = ['// Written by tools/members.py from the bindings; do not edit.',
       '// PLAYER: of PlayerObject, BASE: of GameObject, LINK: objects of the level that a player remembers,',
       '// WORLD: of GJGameState, OWN: of GJGameState and different for every play.']
for i, version in enumerate(['2.2081', '2.2091']):
    text = open(f'{sys.argv[1]}/{version}/GeometryDash.bro').read()
    out.append('#if GEODE_COMP_GD_VERSION < 22090' if i == 0 else '#else')
    for t, n, _ in members(text, 'PlayerObject'):
        if n in FIXED: continue
        if PLAIN.match(t): out.append(f'PLAYER({n})')
        elif OBJECT.match(t): out.append(f'LINK({n})')
    for t, n, _ in members(text, 'GameObject'):
        if n not in FIXED and PLAIN.match(t): out.append(f'BASE({n})')
    left = set(OWN)
    for t, n, old in members(text, 'GJGameState'):
        own = left & {n, *old}
        if own: left -= own; out.append(f'OWN({n})')
        elif PLAIN.match(t): out.append(f'WORLD({n})')
    if left: print(version, 'without', sorted(left), file=sys.stderr)
out.append('#endif')
open(__file__.rsplit('/', 2)[0] + '/src/mod/Members.inc', 'w').write('\n'.join(out) + '\n')
