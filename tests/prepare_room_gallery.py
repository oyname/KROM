"""Prepare an isolated Room 2 reference for the WebGallery frame path."""
import argparse
import json
import math
from pathlib import Path
import shutil
import uuid


def prepare(source, target):
    target.mkdir(parents=True, exist_ok=False)
    shutil.copytree(source / 'Assets', target / 'Assets', ignore=shutil.ignore_patterns('Scenes', 'Scripts'))
    (target / 'Assets/Scenes').mkdir()
    project = json.loads((source / 'krom-project.json').read_text(encoding='utf-8-sig'))
    project.update(name='RoomGallery', runtimeTarget='RoomGallery', editorScene='Assets/Scenes/Room 2.json',
                   sceneOrder=['Room 2'], buildExclude=[])
    project['settings']['rendering'].update(msaaSamples=1, postAA='off', gtaoEnabled=False, bloomEnabled=False,
        contactShadowsEnabled=False, ssrEnabled=True, ssrRayTraced=False, giEnabled=True, giGather='cascades')
    (target / 'krom-project.json').write_text(json.dumps(project, indent=2), encoding='utf-8')
    data = json.loads((source / 'Assets/Scenes/Room 2.json').read_text(encoding='utf-8-sig'))
    data['environment'].update(exposureEv=.5, exposureMode='fixed')
    editor = data['editorCamera']
    p, y = [math.radians(editor[key])/2 for key in ('pitchDeg', 'yawDeg')]
    rotation = [math.sin(p)*math.cos(y), math.cos(p)*math.sin(y),
                -math.sin(p)*math.sin(y), math.cos(p)*math.cos(y)]
    entities = data['entities']
    found = set()
    for obj in list(entities):
        items = obj['components']
        items[:] = [c for c in items if c['type'] != 'ScriptList']
        comps = {c['type']: c for c in items}
        name = comps.get('NameComponent', {}).get('name')
        if name not in ('Kamera', 'Cube'):
            continue
        found.add(name)
        transform = comps['TransformComponent']
        camera = name == 'Kamera'
        if camera:
            comps['NameComponent']['name'] = 'Camera'
            comps['CameraComponent'].update(fovYDeg=60, nearPlane=.05, farPlane=3000)
            transform['localRotation'] = rotation
        start = editor['position'] if camera else transform['localPosition']
        local = [0, 2.4, 6] if camera else [-.75, .55, .8]
        transform['localPosition'] = local
        offset = [v-w for v, w in zip(start, local)]
        index = max(e['entityIndex'] for e in entities)+1
        parent = index*256+1
        items[:] = [c for c in items if c['type'] not in ('ParentComponent', 'PrefabSourceComponent')]
        items.append(dict(type='ParentComponent', parentId=parent))
        entities.append(dict(entityId=parent, entityIndex=index, entityGeneration=1, components=[
            dict(type='NameComponent', name=name+' Offset'),
            dict(type='GuidComponent', guid=str(uuid.uuid5(uuid.NAMESPACE_URL, 'room/path/'+name))),
            dict(type='ActiveComponent', active=True),
            dict(type='TransformComponent', localPosition=offset, localRotation=[0, 0, 0, 1],
                 localScale=[1, 1, 1], inheritParentScale=True)]))
    assert found == {'Kamera', 'Cube'}
    data['entityCount'] = len(entities)
    (target / 'Assets/Scenes/Room 2.json').write_text(json.dumps(data, indent=2), encoding='utf-8')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('target', type=Path)
    args = parser.parse_args()
    prepare(args.source, args.target)
