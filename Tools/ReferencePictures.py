#!/usr/bin/env python3
"""Makes the reference pictures: a path tracer's light beside the engine's global illumination, a sheet per scene.

    python Tools/ReferencePictures.py --output pictures                       # every scene, from build/windows (Release)
    python Tools/ReferencePictures.py --output pictures --scenes Ruin Yard
    python Tools/ReferencePictures.py --output pictures --size 960x540 --paths 2048
    python Tools/ReferencePictures.py --output pictures --tests build/linux/bin/Debug/StrataTests

Each sheet (<scene>.png; its pictures alone are in <scene>/) shows the reference (StrataTests' TriangleTracer, every bounce),
the engine's gi debug view at High, its light without GI, and maps of how far the two are from the reference
(Docs/DeveloperGuide.md, "Global illumination": Measures and references). The scenes are the test cases of StrataTests' suite
ReferencePictures, which no CTest runs: tracing takes minutes a scene in a Debug build (use a Release one where there is one),
on up to 16 threads, at a priority below the desktop's. It needs a Vulkan device.

Exit code: 0 when every sheet was made, 1 otherwise, 2 for usage errors. Only the standard library is used.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile
import time

c_ExitUsage = 2
c_Suite = 'ReferencePictures'
c_Scenes = ['CornellBox', 'SunRoom', 'Yard', 'Ruin', 'PuzzleRoom']
c_RepositoryDirectory = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_tests():
    """StrataTests in the platform's build folder, an optimized one first, or None."""
    preset, name = ('windows', 'StrataTests.exe') if os.name == 'nt' else ('macos' if sys.platform == 'darwin' else 'linux', 'StrataTests')
    folder = os.path.join(c_RepositoryDirectory, 'build', preset, 'bin')
    found = [os.path.join(folder, configuration, name) for configuration in ('Release', 'Dist', 'Debug')]
    found = [path for path in found if os.path.isfile(path)]
    return found[0] if found else None


def run_scene(command, scene, output, size, paths):
    """Runs a scene's case; None when its sheet was made, else what went wrong."""
    environment = dict(os.environ)
    environment['STRATA_REFERENCE_PICTURES_DIR'] = output
    environment['STRATA_REFERENCE_PICTURES_SIZE'] = size or ''
    environment['STRATA_REFERENCE_PICTURES_PATHS'] = str(paths) if paths else ''
    sheet = os.path.join(output, scene + '.png')
    before = os.stat(sheet).st_mtime_ns if os.path.isfile(sheet) else None
    options = {'creationflags': subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == 'nt' else {'preexec_fn': lambda: os.nice(5)}
    arguments = command + ['--test-suite=' + c_Suite, '--test-case=' + scene, '--no-intro=true']
    try:
        code = subprocess.call(arguments, env=environment, **options)
    except OSError as error:
        return 'cannot start %s: %s' % (command[0], error)
    if code != 0:
        return 'StrataTests ended with %d' % code
    if not os.path.isfile(sheet) or os.stat(sheet).st_mtime_ns == before:
        return 'StrataTests made no sheet (built without this scene?)'
    return None


def make_pictures(command, scenes, output, size, paths):
    """The scenes that failed."""
    output = os.path.abspath(output)
    os.makedirs(output, exist_ok=True)
    failed = []
    for scene in scenes:
        start = time.monotonic()
        problem = run_scene(command, scene, output, size, paths)
        sheet = os.path.join(output, scene + '.png')
        print('%s: %s (%.0f s)' % (scene, 'FAILED, ' + problem if problem else sheet, time.monotonic() - start), flush=True)
        if problem:
            failed.append(scene)
    return failed


def fake_tests(arguments):
    """The self-test's stand-in for StrataTests: writes what it was asked for as the sheet; Yard fails and Ruin makes none."""
    scene = next(argument.split('=', 1)[1] for argument in arguments if argument.startswith('--test-case='))
    if scene == 'Yard':
        return 3
    if scene != 'Ruin':
        with open(os.path.join(os.environ['STRATA_REFERENCE_PICTURES_DIR'], scene + '.png'), 'w', encoding='utf-8') as file:
            file.write('|'.join(arguments + [os.environ['STRATA_REFERENCE_PICTURES_SIZE'], os.environ['STRATA_REFERENCE_PICTURES_PATHS']]))
    return 0


def selftest():
    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)

    command = [sys.executable, '-I', os.path.abspath(__file__), '--fake-tests']
    with tempfile.TemporaryDirectory(prefix='StrataReferencePictures') as directory:
        output = os.path.join(directory, 'pictures')
        failed = make_pictures(command, c_Scenes, output, '32x18', 64)
        check(failed == ['Yard', 'Ruin'], 'a failed run and a missing sheet are not the failures reported: %s' % failed)
        with open(os.path.join(output, 'SunRoom.png'), encoding='utf-8') as file:
            text = file.read()
        check(text == '--test-suite=ReferencePictures|--test-case=SunRoom|--no-intro=true|32x18|64', 'the run asked for %s' % text)
        # A sheet left by an earlier run does not stand for one this run did not make.
        with open(os.path.join(output, 'Ruin.png'), 'w', encoding='utf-8') as file:
            file.write('old')
        check(make_pictures(command, ['Ruin'], output, None, None) == ['Ruin'], 'an old sheet passes for a new one')
        check(make_pictures([os.path.join(directory, 'missing')], ['Ruin'], output, None, None) == ['Ruin'], 'a missing program passes')
    # The scenes are the suite's cases.
    cases = []
    for source in ('Renderer/ReferencePictureRuns.cpp', 'Editor/ReferencePictureAuditRuns.cpp'):
        with open(os.path.join(c_RepositoryDirectory, 'StrataTests', 'src', source), encoding='utf-8') as file:
            cases += re.findall(r'TEST_CASE\("([^"]+)"\)', file.read())
    check(cases == c_Scenes, 'the scenes are %s, the suite has the cases %s' % (c_Scenes, cases))
    for failure in failures:
        print('FAILED: ' + failure)
    print('ReferencePictures self-test: ' + ('failed' if failures else 'passed'))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--output', help='The folder the sheets go to (made when missing)')
    parser.add_argument('--scenes', nargs='+', choices=c_Scenes, default=c_Scenes, metavar='SCENE', help='Of %s; all by default' % ', '.join(c_Scenes))
    parser.add_argument('--size', help="A picture's size, <width>x<height> (480x270)")
    parser.add_argument('--paths', type=int, help="Paths a pixel (each scene's own by default)")
    parser.add_argument('--tests', help="The StrataTests to run (by default the one in this repository's build folder, Release first)")
    parser.add_argument('--selftest', action='store_true', help='Check the tool against a stand-in for StrataTests')
    arguments = parser.parse_args()
    if arguments.selftest:
        return selftest()
    if not arguments.output:
        parser.error('--output is required')
    if arguments.size and not re.fullmatch(r'[1-9]\d{0,3}x[1-9]\d{0,3}', arguments.size):
        parser.error('--size is <width>x<height>, not ' + arguments.size)
    if arguments.paths is not None and arguments.paths < 1:
        parser.error('--paths must be positive')
    tests = arguments.tests or find_tests()
    if not tests:
        print('ReferencePictures: no StrataTests in the build folder: build it, or name one with --tests', file=sys.stderr)
        return c_ExitUsage
    return 1 if make_pictures([os.path.abspath(tests)], arguments.scenes, arguments.output, arguments.size, arguments.paths) else 0


if __name__ == '__main__':
    if sys.argv[1:2] == ['--fake-tests']:
        sys.exit(fake_tests(sys.argv[2:]))
    sys.exit(main())
