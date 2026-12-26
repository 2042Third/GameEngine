#!/usr/bin/env python3
"""Makes the reference pictures: a path tracer's light beside the engine's global illumination, a sheet per scene.

    python Tools/ReferencePictures.py --output pictures                       # every scene, from the build folder
    python Tools/ReferencePictures.py --output pictures --scenes Ruin Yard
    python Tools/ReferencePictures.py --output pictures --scenes Yard --size 1920x1080 --paths 1024      # a Release build's work
    python Tools/ReferencePictures.py --output pictures --level Low                                     # GI at another level
    python Tools/ReferencePictures.py --output pictures --tests build/linux/bin/Debug/StrataTests

Each sheet (<scene>.png; its pictures alone are in <scene>/) shows the reference (StrataTests' TriangleTracer, every bounce),
the engine's gi debug view at High (or --level), its light without GI, and maps of how far the two are from the reference
(Docs/DeveloperGuide.md, "Global illumination": Measures and references). The scenes are the test cases of StrataTests' suite
ReferencePictures, which no CTest runs: tracing takes minutes a scene in a Debug build, in proportion to the pixels and the
paths, on up to 16 threads, at a priority below the desktop's. Without --tests it takes the build folder's StrataTests that has
the suite, an optimized one first, and says which and how old it is. It needs a Vulkan device.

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
c_Levels = ['Low', 'High', 'Ultra', 'LowTraced', 'HighTraced', 'UltraTraced']
c_Configurations = ['Release', 'Dist', 'Debug']
c_RepositoryDirectory = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def get_candidates():
    """The commands of the platform's build folder's StrataTests, optimized ones first."""
    preset, name = ('windows', 'StrataTests.exe') if os.name == 'nt' else ('macos' if sys.platform == 'darwin' else 'linux', 'StrataTests')
    folder = os.path.join(c_RepositoryDirectory, 'build', preset, 'bin')
    paths = [os.path.join(folder, configuration, name) for configuration in c_Configurations]
    return [[path] for path in paths if os.path.isfile(path)]


def has_suite(command):
    """Whether the program has the pictures' suite: one built before it runs nothing and still ends well."""
    try:
        result = subprocess.run(command + ['--list-test-suites', '--no-intro=true'], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return c_Suite in [line.strip() for line in result.stdout.decode('utf-8', 'replace').splitlines()]


def describe_program(path):
    """A program's path and when it was built."""
    return '%s, built %s' % (path, time.strftime('%Y-%m-%d %H:%M', time.localtime(os.stat(path).st_mtime)))


def choose_tests(candidates):
    """The first candidate with the suite, or None, and what to tell about the others (the program is a command's last path)."""
    notes = []
    chosen = None
    for command in candidates:
        if not has_suite(command):
            notes.append('passed over, without the suite %s (built before it?): %s' % (c_Suite, describe_program(command[-1])))
        elif chosen is None:
            chosen = command
        elif os.stat(command[-1]).st_mtime > os.stat(chosen[-1]).st_mtime:
            notes.append('newer, for the engine as it is now: --tests %s' % describe_program(command[-1]))
    return chosen, notes


def get_debug_minutes(path, size, paths):
    """How long a Debug build traces a scene at a size and paths asked for: (least, most) minutes, or None when that is no more
    than the scenes' own take or the program is an optimized one."""
    if os.path.basename(os.path.dirname(path)).lower() != 'debug':
        return None
    width, height = (int(side) for side in (size or '480x270').split('x'))
    work = width * height * (paths or 256)
    if work <= 480 * 270 * 512:
        return None
    # 25,000 to 100,000 paths a second by the scene, on the reference machine.
    return round(work / 100000 / 60), round(work / 25000 / 60)


def run_scene(command, scene, output, size, paths, level=None):
    """Runs a scene's case; None when its sheet was made, else what went wrong."""
    environment = dict(os.environ)
    environment['STRATA_REFERENCE_PICTURES_DIR'] = output
    environment['STRATA_REFERENCE_PICTURES_SIZE'] = size or ''
    environment['STRATA_REFERENCE_PICTURES_PATHS'] = str(paths) if paths else ''
    environment['STRATA_REFERENCE_PICTURES_LEVEL'] = level or ''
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
        return 'StrataTests made no sheet (built without this scene? --tests names another)'
    return None


def make_pictures(command, scenes, output, size, paths, level=None):
    """The scenes that failed."""
    output = os.path.abspath(output)
    os.makedirs(output, exist_ok=True)
    failed = []
    for index, scene in enumerate(scenes):
        start = time.monotonic()
        print('%s (%d of %d): rendering, then tracing for minutes...' % (scene, index + 1, len(scenes)), flush=True)
        problem = run_scene(command, scene, output, size, paths, level)
        sheet = os.path.join(output, scene + '.png')
        print('%s: %s (%.0f s)' % (scene, 'FAILED, ' + problem if problem else sheet, time.monotonic() - start), flush=True)
        if problem:
            failed.append(scene)
    return failed


def fake_tests(arguments):
    """The self-test's stand-in for StrataTests: writes what it was asked for as the sheet; Yard fails and Ruin makes none."""
    if '--list-test-suites' in arguments:
        print('[doctest] listing all test suites')
        print('Renderer.ReferencePicture')
        # The last argument stands for the program's path: a file that says whether the program has the suite.
        with open(arguments[0], encoding='utf-8') as file:
            print(file.read())
        return 0
    scene = next(argument.split('=', 1)[1] for argument in arguments if argument.startswith('--test-case='))
    if scene == 'Yard':
        return 3
    if scene != 'Ruin':
        with open(os.path.join(os.environ['STRATA_REFERENCE_PICTURES_DIR'], scene + '.png'), 'w', encoding='utf-8') as file:
            settings = [os.environ['STRATA_REFERENCE_PICTURES_' + name] for name in ('SIZE', 'PATHS', 'LEVEL')]
            file.write('|'.join(arguments + settings))
    return 0


def selftest():
    failures = []

    def check(condition, message):
        if not condition:
            failures.append(message)

    command = [sys.executable, '-I', os.path.abspath(__file__), '--fake-tests']
    with tempfile.TemporaryDirectory(prefix='StrataReferencePictures') as directory:
        output = os.path.join(directory, 'pictures')
        failed = make_pictures(command, c_Scenes, output, '32x18', 64, 'Low')
        check(failed == ['Yard', 'Ruin'], 'a failed run and a missing sheet are not the failures reported: %s' % failed)
        with open(os.path.join(output, 'SunRoom.png'), encoding='utf-8') as file:
            text = file.read()
        check(text == '--test-suite=ReferencePictures|--test-case=SunRoom|--no-intro=true|32x18|64|Low', 'the run asked for %s' % text)
        # A sheet left by an earlier run does not stand for one this run did not make.
        with open(os.path.join(output, 'Ruin.png'), 'w', encoding='utf-8') as file:
            file.write('old')
        check(make_pictures(command, ['Ruin'], output, None, None) == ['Ruin'], 'an old sheet passes for a new one')
        check(make_pictures([os.path.join(directory, 'missing')], ['Ruin'], output, None, None) == ['Ruin'], 'a missing program passes')
        # Of the build folder's programs, the first that has the suite is run, and the others are told about.
        programs = {}
        for configuration, suites, age in (('Release', 'Core.Log', 300), ('Dist', c_Suite, 200), ('Debug', c_Suite, 100)):
            path = os.path.join(directory, configuration, 'StrataTests')
            os.makedirs(os.path.dirname(path))
            with open(path, 'w', encoding='utf-8') as file:
                file.write(suites)
            os.utime(path, (1700000000 - age, 1700000000 - age))
            programs[configuration] = command + [path]
        chosen, notes = choose_tests([programs[configuration] for configuration in c_Configurations])
        check(chosen == programs['Dist'], 'the program chosen is %s' % chosen)
        check(len(notes) == 2 and 'without the suite' in notes[0] and programs['Release'][-1] in notes[0], 'nothing tells of the old one: %s' % notes)
        check(len(notes) == 2 and 'newer' in notes[1] and programs['Debug'][-1] in notes[1], 'nothing tells of the newer one: %s' % notes)
        check(choose_tests([programs['Debug'], programs['Dist']]) == (programs['Debug'], []), 'an older program is told about')
        check(choose_tests([programs['Release']])[0] is None, 'a program without the suite is chosen')
        check(not has_suite([os.path.join(directory, 'missing')]), 'a missing program has the suite')
        check(get_debug_minutes(programs['Debug'][-1], '960x540', 2048) == (177, 708), 'a slow run is not told about')
        check(get_debug_minutes(programs['Debug'][-1], '480x270', 256) is None, 'a quick run is told about')
        check(get_debug_minutes(programs['Dist'][-1], '960x540', 2048) is None, 'an optimized run is told about')
    # The scenes are the suite's cases, and the settings the ones the suite reads.
    cases = []
    for source in ('Renderer/ReferencePictureRuns.cpp', 'Editor/ReferencePictureAuditRuns.cpp'):
        with open(os.path.join(c_RepositoryDirectory, 'StrataTests', 'src', source), encoding='utf-8') as file:
            cases += re.findall(r'TEST_CASE\("([^"]+)"\)', file.read())
    check(cases == c_Scenes, 'the scenes are %s, the suite has the cases %s' % (c_Scenes, cases))
    with open(os.path.join(c_RepositoryDirectory, 'StrataTests', 'src', 'Renderer', 'ReferencePicture.cpp'), encoding='utf-8') as file:
        read = set(re.findall(r'GetEnvVar\("(STRATA_REFERENCE_PICTURES_\w+)"\)', file.read()))
    with open(os.path.abspath(__file__), encoding='utf-8') as file:
        written = set(re.findall(r"environment\['(STRATA_REFERENCE_PICTURES_\w+)'\] =", file.read()))
    check(read == written and len(read) == 4, 'StrataTests reads the settings %s, the tool writes %s' % (sorted(read), sorted(written)))
    for failure in failures:
        print('FAILED: ' + failure)
    print('ReferencePictures self-test: ' + ('failed' if failures else 'passed'))
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--output', help='The folder the sheets go to (made when missing)')
    parser.add_argument('--scenes', nargs='+', choices=c_Scenes, default=c_Scenes, metavar='SCENE', help='Of %s; all by default' % ', '.join(c_Scenes))
    parser.add_argument('--size', help="A picture's size, <width>x<height> (each scene's own by default)")
    parser.add_argument('--paths', type=int, help="Paths a pixel (each scene's own by default)")
    parser.add_argument('--level', choices=c_Levels, help="The engine's Global illumination level (High by default)")
    parser.add_argument('--tests', help="The StrataTests to run (by default this repository's build folder's, the first of Release, Dist and Debug that has the pictures)")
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
    if arguments.tests and not os.path.isfile(arguments.tests):
        parser.error('--tests: there is no ' + arguments.tests)
    command, notes = choose_tests([[os.path.abspath(arguments.tests)]] if arguments.tests else get_candidates())
    for note in notes:
        print('ReferencePictures: ' + note, flush=True)
    if not command:
        print('ReferencePictures: no StrataTests with the suite %s: build it, or name one with --tests' % c_Suite, file=sys.stderr)
        return c_ExitUsage
    print('ReferencePictures: running ' + describe_program(command[-1]), flush=True)
    minutes = get_debug_minutes(command[-1], arguments.size, arguments.paths)
    if minutes:
        print('ReferencePictures: a Debug build traces this for %d to %d minutes a scene: an optimized one is much faster' % minutes, flush=True)
    return 1 if make_pictures(command, arguments.scenes, arguments.output, arguments.size, arguments.paths, arguments.level) else 0


if __name__ == '__main__':
    if sys.argv[1:2] == ['--fake-tests']:
        sys.exit(fake_tests(sys.argv[2:]))
    sys.exit(main())
